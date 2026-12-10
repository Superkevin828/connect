# LinkDrop – Research Notes (Phase 1)

Date: 2026-12-10
Scope: Linux PC app + C++ phone simulator, with the Kotlin Android app described in `docs/ANDROID_PLAN.md`.

This document records the research behind the design choices. It intentionally favours
"boring, reliable and easy to debug" over clever/fancy.

---

## 1. KDE Connect protocol v7: what it does and where it hurts

### What it does

* Devices advertise with a JSON **identity packet** (`kdeconnect.identity`) containing a
  UUID `deviceId`, name, type, protocol version, capabilities and a TCP port (default
  **1716**). The same port is used for **UDP broadcast** (discovery) and **TCP** (data).
* A discovered device connects to the announced IP/port, sends another identity packet,
  then upgrades to **TLS** with self-signed certificates. Unpaired peers accept any
  certificate (trust-on-first-use).
* Pairing sends `kdeconnect.pair {pair: true}`. A short authentication string derived
  from both TLS public keys may be shown; on the PC an Accept dialog is shown. After
  pairing the peer certificate is pinned and checked on every connection.
* All traffic is JSON packets, plugins add capabilities such as notifications,
  clipboard, ping, file transfer, lock, etc.

Sources:
* KDE protocol schema: <https://github.com/KDE/kdeconnect-meta/blob/work/protocol-schemas/protocol.md>
* Protocol walkthrough: <https://github.com/timschneeb/kdeconnect-nx/blob/master/protocol.md>
* Security analysis / CVE-2020-26164: <https://openwall.com/lists/oss-security/2020/10/13/4>
* 2025 security disclosure: <https://cezarlungu.com/kde-connect-security-disclosure/>

### Why identity/pairing breaks in practice

1. **IP-based discovery, not identity-based.** The UDP beacon only tells you "the device
   at this IP is KDE Connect". Handshakes/connection attempts are driven by the source
   IP. If the IP changes (DHCP lease, Wi-Fi to phone hotspot, hotspot to home Wi-Fi),
   the old endpoint is dead until a new broadcast happens on the new subnet.
2. **Broadcast domain limits.** UDP broadcast/multicast stays on the local L2 segment.
   Guest Wi-Fi with client isolation, VLANs, and firewalls blocking UDP 1716 break
   discovery. Moving from home Wi-Fi to a phone hotspot is exactly this case.
3. **No hotspot/gateway fallback.** KDE Connect does not treat the default gateway as
   "the other device". When the phone is the hotspot, the PC's gateway *is* the phone;
   when the PC is the hotspot, the phone's gateway *is* the PC. This is a missed,
   extremely reliable discovery path.
4. **Certificate re-trust / re-pairing.** The pinned TLS certificate is tied to app
   installation. Reinstalling the app, clearing data, changing the certificate, or
   reusing an old UUID with a new certificate makes the peer reject or *unpair* the
   device. Some implementations unpair unconditionally when a peer with a known UUID
   presents a mismatching certificate, so an attacker who learns the UUID (it is
   broadcast in cleartext) can force a pairing DoS.
5. **Discovery data is unauthenticated and sometimes trusted too much.** A spoofed UDP
   identity packet can change displayed metadata, disrupt existing connections, and in
   the reported issues override information from the authenticated TLS channel. UDP
   source addresses can be spoofed.
6. **Pairing is weak/interactive-only.** The protocol accepts trust with a single
   `pair: true` packet and an optional human comparison. Many implementations do not
   show a code, so a network attacker can be paired by accident.

### What LinkDrop changes

* Identity is a **permanent UUID + Ed25519 keypair**, stored before any network use.
  Pairing stores UUID + public key + TLS certificate fingerprint permanently. All
  reconnects authenticate with those keys, never with the IP.
* Discovery is **parallel and redundant** (mDNS, UDP broadcast/multicast, last-known
  IPs, default-gateway/hotspot candidates, Bluetooth). The first working path wins and
  all paths keep retrying. Network changes trigger an immediate re-discovery.
* Unknown/TLS-mismatched peers are *rejected and logged as a security event*, but a
  stored pairing is **not silently deleted**. Only an explicit "Forget device" /
  "Reset identity" removes it.
* Pairing requires a **6-digit code comparison on both sides** and a signed
  confirmation over the session transcript. Confirmation is persisted only after both
  sides confirm.
* Discovery metadata is treated as a hint only. The authoritative UUID/name/public key
  comes from the authenticated handshake.

---

## 2. Bluetooth on Linux and Android

### Linux / BlueZ

* BlueZ 5 exposes adapters/devices/profiles over **D-Bus**. For a custom serial-style
  profile the supported path is `org.bluez.Profile1` + `ProfileManager1`; BlueZ does
  SDP registration and connection setup, then passes a connected file descriptor to the
  app (`NewConnection(path, fd, properties)`).
* **RFCOMM / Serial Port Profile (SPP)** is a stream socket, ideal for framed JSON
  traffic. It is available from Python's standard `socket` module:
  `socket.socket(AF_BLUETOOTH, SOCK_STREAM, BTPROTO_RFCOMM)`.
  A server binds `BDADDR_ANY` to an RFCOMM channel; a client connects to the peer MAC +
  channel. Devices must be Bluetooth-paired at the OS level first.
* **BLE GATT** requires D-Bus (`GattManager1`, `GattCharacteristic1`, ...) and is
  considerably more code. It is also packet/MTU-oriented, not a stream: you must
  implement fragmentation, and throughput is lower. Good for low-power sensors, not for
  our "small messages + occasional bigger payloads" use case.
* `pybluez` is effectively unmaintained and its SDP path predates BlueZ 5. Prefer the
  kernel socket API (Python stdlib) or a small D-Bus Profile1 implementation.

Sources:
* <https://ukbaz.github.io/howto/bluetooth_overview.html>
* BlueZ profile API overview (Linux Foundation slides):
  <http://events17.linuxfoundation.org/sites/events/files/slides/Bluetooth%20on%20Modern%20Linux_0.pdf>
* BlueZ 5 DBus/SDP issues: <https://github.com/pybluez/pybluez/issues/404>
* D-Bus ConnectProfile example: <https://stackoverflow.com/questions/69843537/how-to-connect-to-a-bluetooth-profile-using-dbus-apis>

### Android

* Classic Bluetooth **RFCOMM** via `BluetoothDevice.createRfcommSocketToServiceRecord(UUID)`
  and `BluetoothSocket.connect()` is the standard, well-supported path for a serial
  stream between an Android phone and a Linux PC.
* BLE GATT on Android is possible (`BluetoothGatt`, `BluetoothGattServer`) but requires
  service/characteristic definitions, MTU negotiation, and reconnection handling.
* RFCOMM sockets are stream sockets, so the **same TLS + framing layer used on TCP can
  run over RFCOMM** on both platforms. This lets LinkDrop use one protocol everywhere.

### Decision

**Use RFCOMM (SPP) for Bluetooth**, with the same TLS/framing protocol as TCP. On Linux
we use the kernel `AF_BLUETOOTH` socket API (stdlib) and add a small BlueZ D-Bus
Profile1 helper for SDP registration/auto-connect when available. BLE GATT is
explicitly out of scope for Phase 1/2; it can be added later behind the same link
interface if low-power background sync becomes important.

Why: simplest cross-platform API, stream semantics match our protocol, mature, no GATT
fragmentation code, and Android's `BluetoothSocket` is the documented route.

---

## 3. Android feature limits that shape the protocol

### Notifications and inline reply

* `NotificationListenerService` receives posted/removed notifications when the user
  grants "Notification access". It can read title/text/actions and `RemoteInput`s.
* Inline reply is possible when the notification exposes a `RemoteInput`: the listener
  builds an `Intent` with the reply text (`RemoteInput.addResultsToIntent`), sets the
  result source to `SOURCE_FREE_FORM_INPUT`, and sends the action's `PendingIntent`.
* Not all apps expose reply actions. **Bundled/grouped notifications** (e.g. WhatsApp
  with multiple chats) sometimes have `notification.actions == null`; in that case
  inline reply is impossible and the UI must say so. LinkDrop will send a normal
  notification to the PC with a reply box only when a reply action exists; otherwise
  the reply is refused with a clear reason.
* Notification content is privacy-sensitive. LinkDrop keeps it in RAM only on the PC,
  never writes it to disk/logs, and drops it after reply/dismiss.

Sources:
* <https://developer.android.com/reference/android/service/notification/NotificationListenerService>
* <https://developer.android.com/reference/android/app/RemoteInput>
* Grouped-notification limitation:
  <https://stackoverflow.com/questions/40369508/how-to-utilize-android-nougats-direct-reply-feature-with-a-notificationlistener>

### SMS permissions

* `SEND_SMS`, `READ_SMS`, `RECEIVE_SMS` are runtime permissions in a restricted group.
  On Google Play, an app generally must be the **default SMS handler** (or qualify for
  an exception) to declare/use them. From Android 15, sideloaded apps can also require
  "Allow restricted settings" for these high-risk permissions.
* `RECEIVE_SMS` gets `SMS_RECEIVED` broadcasts (after the default SMS app gets
  `SMS_DELIVER`). Sending is straightforward with `SmsManager` once permission is held.
* For a personal sideloaded APK the practical route is: request default-SMS-handler
  role or enable restricted settings, then request runtime permissions. Play Store
  distribution would require a policy declaration/exception.

Sources:
* <https://support.google.com/googleplay/android-developer/answer/10208820>
* <https://developer.android.com/guide/topics/permissions/default-handlers>
* Sideload/restricted-settings analysis:
  <https://sioul.aurelienpierre.com/dev/research/sms.html>

### Locking the phone / Device Admin / accessibility

* A normal app cannot lock the screen silently. Options:
  * `DevicePolicyManager.lockNow()` as a **Device Administrator** (requires the user to
    enable the app as device admin) – clean, no accessibility abuse.
  * Accessibility service performing a global lock action – much broader, invasive
    permission; only if the user explicitly wants it.
* Decision: use **DeviceAdmin `lockNow()`** and clearly ask for it in settings. No
  accessibility service. If admin is not enabled, the PC command returns an error that
  the phone UI displays.
* SMS sending does **not** require device admin. Locking the phone **does**. LinkDrop
  keeps those permissions as separate, opt-in feature toggles.

### Ring at max volume while silent

* `AudioManager.setStreamVolume(STREAM_RING, max, 0)` raises ring volume. Changing
  ringer mode/volume in a way that toggles Do Not Disturb requires **Notification Policy
  Access** (`ACCESS_NOTIFICATION_POLICY`, granted via
  `Settings.ACTION_NOTIFICATION_POLICY_ACCESS_SETTINGS`). Otherwise a `SecurityException`
  can be thrown.
* Simplest robust "find my phone": start an alarm-style playback (MediaPlayer /
  RingtoneManager with `STREAM_ALARM`), set alarm/ring volume to max (request policy
  access), use a foreground service, and loop until a stop command arrives. Also acquire
  a wake lock. This works even if the ringer is silent because alarm/media streams are
  separate; DND policy access makes volume raising reliable.
* Decision: prompt for Notification Policy Access; play a looping alarm on the alarm
  stream with a foreground service, restore the previous volumes/mode when stopped.
  Provide a visible "Stop ringing" notification as a safety valve.

Sources:
* <https://developer.android.com/reference/android/media/AudioManager>
* <https://stackoverflow.com/questions/50010586/why-the-audiomanager-crash-at-ringer-mode-change>
* <https://stackoverflow.com/questions/30432758/how-to-increase-the-ringer-notification-volume-programmatically-in-android>

### Background execution

* A long-lived connection needs a **foreground service** with a persistent notification
  (`FOREGROUND_SERVICE`, `FOREGROUND_SERVICE_CONNECTED_DEVICE`/data-sync types on modern
  Android, `POST_NOTIFICATIONS`). Doze/battery optimizations must be explained to the
  user; request exemption only if needed.
* Wi-Fi multicast for mDNS needs `WifiManager.MulticastLock` on many devices (system
  manages it for foreground apps from Android 13/T extensions 7, but a lock is safest
  for a background service).

---

## 4. Discovery: mDNS/DNS-SD vs UDP broadcast vs gateway probes

* **mDNS / DNS-SD** works well on normal LANs, is self-describing (service type, TXT
  records with UUID/keys), and is available everywhere we need it: Python `zeroconf`,
  Android `NsdManager` (with a multicast lock).
* Reality check: Android's `NsdManager` has well-documented reliability problems
  (discovery/resolution races, TXT/A record mix-ups, one resolve at a time). The
  replacement API is Android 14+. Some projects replace it with a raw mDNS library.
* **UDP broadcast/multicast** is trivial and works even where mDNS is flaky, but stays
  on the local segment and may be blocked. It is still useful as a parallel path and
  for "who is there" beacons.
* **Last-known IPs** handle reconnects after DHCP changes when the peer is still on the
  same subnet.
* **Default gateway** is the killer feature for hotspot mode: the hotspot device is the
  other side's gateway. Common hotspot ranges (`192.168.43.1`, `192.168.137.1`,
  `10.42.0.1`, `172.20.10.1`) and the actual default gateway are always probed.
* **Bluetooth RFCOMM** is the always-available fallback when Wi-Fi is off/unreachable.

### Decision

Run **all discovery methods in parallel** and deduplicate by UUID, not IP:
1. mDNS via `zeroconf` (optional dependency; gracefully disabled if unavailable).
2. UDP broadcast + multicast beacon on a dedicated port, including UUID + TCP port + TLS
   fingerprint + Ed25519 public key (hints only).
3. Last-known endpoint list per paired peer.
4. Default gateway + known hotspot gateway IPs on the app port (and unicast beacons to
   them).
5. Bluetooth RFCOMM to the peer's stored MAC/channel when available.

Android Phase 2 will use `NsdManager` **plus** the same UDP/gateway/last-known logic
because NSD alone is not reliable enough (and a raw mDNS implementation can be swapped
in later behind the same interface).

Sources:
* python-zeroconf: <https://python-zeroconf.readthedocs.io/en/stable/api.html>
* Android NSD guide: <https://developer.android.com/develop/connectivity/wifi/use-nsd>
* NSD flakiness: <https://stackoverflow.com/questions/35488850/android-nsd-dns-sd-nsdmanager-unreliable-discovery-and-ip-resolution>
* TXT/A mismatch write-up: <https://github.com/lynxal/lantern_android>

---

## 5. Transport and crypto choice

* **Identity**: random UUIDv4 + Ed25519 keypair. Ed25519 gives small keys/signatures and
  is well supported by Python `cryptography` and Android (via BouncyCastle/Conscrypt or
  libsodium). Stored in a persistent config; never regenerated implicitly.
* **TLS**: a persistent self-signed ECDSA P-256 certificate is used for the TLS
  handshake. We deliberately accept any TLS certificate at the TLS layer
  (`verify_mode=CERT_NONE`), then **pin the peer's certificate fingerprint** and
  **authenticate with an Ed25519 signature over the TLS session transcript**. This is
  the same "pinned self-signed cert" idea as KDE Connect, but the signature binds the
  identity key to the TLS channel and the pairing code, so a MITM cannot simply relay
  the handshake.
* Why ECDSA for TLS and Ed25519 for identity? Android TLS stacks have historically been
  more conservative about Ed25519 certificates; ECDSA P-256 is universally supported.
  Keeping the long-term identity key Ed25519 gives a clean, stable key to pin and to use
  for pairing signatures on both platforms.
* **All traffic** (TCP and RFCOMM) runs the same TLS + length-prefixed JSON framing
  protocol. No cloud, no accounts, no telemetry.
* **Pairing**: 6-digit code derived from both UUIDs + public keys + certificate
  fingerprints; both sides display it, user confirms, both send an Ed25519-signed
  confirmation over the session transcript. Peer is stored only after both confirm.
* **Reconnect**: pinned UUID + Ed25519 public key + TLS fingerprint. IP changes are
  irrelevant. A mismatching key/cert is rejected (and kept stored, not auto-unpaired).

---

## 6. Large files: Bluetooth vs Wi-Fi

* Bluetooth RFCOMM realistic throughput is roughly 100–250 KB/s depending on hardware;
  Wi-Fi is orders of magnitude faster. A 5 MB threshold is a sensible prompt point.
* Design: if only Bluetooth is up and the file is >5 MB, the PC asks the user to enable
  Wi-Fi/hotspot or send slowly. While waiting, discovery keeps running; as soon as a
  Wi-Fi/hotspot link appears the transfer switches to it. Bluetooth is the fallback if
  Wi-Fi drops.
* Resume: chunked transfer with receiver-side offset. The receiver keeps a `.part` file
  keyed by `sha256(name|size)` and reports its current offset when the same transfer is
  retried. Final SHA-256 is verified before the file is published.

---

## 7. Final stack decision (Phase 1)

| Area | Choice | Why |
|---|---|---|
| Language | Python 3.11+ | Fast to build, excellent asyncio/network libs, simulator shares code, easy install.sh |
| PC UI | PySide6 (Qt 6) + tray | Native tray on KDE/GNOME, stable, one dependency, good for a small window |
| Core | asyncio | Handles many links/discovery tasks cleanly; headless daemon for tests |
| Crypto | `cryptography` | Ed25519, X.509, TLS; well-maintained |
| LAN discovery | `zeroconf` + custom UDP + gateway/last-known | Redundant; mDNS alone is not reliable on Android, UDP alone is not enough across network changes |
| Bluetooth | Linux `AF_BLUETOOTH` RFCOMM + BlueZ D-Bus Profile1 later | Stdlib socket, same stream/TLS layer, Android `BluetoothSocket` compatible |
| Android (Phase 2) | Kotlin + foreground service + NsdManager + BluetoothSocket | Standard, no NDK needed |

**Prefer easy-to-use over fancy**: no custom crypto protocol, no BLE GATT complexity, no
cloud rendezvous, no dependence on a single discovery mechanism.
