# Android Plan (Phase 2 – implementation sources)

This is the design and implementation map for the Kotlin Android app. It speaks the
same protocol as the C++ PC app and C++ phone simulator. The sources are written under
`android/`; Android SDK installation and Android builds are intentionally not performed
in this environment.

Read `docs/PROTOCOL.md` first; it is normative. This document maps it to Android APIs.

---

## 1. App shape

Implemented modules under `android/app/src/main/java/com/linkdrop/app`:

```
com.linkdrop.app
├── LinkDropApp.kt                 Application shell
├── identity/
│   ├── IdentityStore.kt           UUID + Ed25519 keypair + persistent TLS identity
│   ├── KeystoreCrypto.kt          Android Keystore AES-GCM wrapping for private keys
│   ├── Models.kt                  Serialized identity/peer permissions
│   └── PeerStore.kt               peers.json, permissions, endpoints, last seen
├── net/
│   ├── LinkDropService.kt         Foreground service and session/message router
│   ├── TcpLink.kt                 TLS server/client sockets
│   ├── Transport.kt               LinkTransport abstraction and TLS framing adapter
│   ├── Framing.kt                 Length-prefixed JSON + payload framing
│   ├── Handshake.kt               hello / hello_ack / auth, Ed25519 signatures
│   ├── LinkSession.kt             Frame channel, heartbeat, trusted session lifecycle
│   ├── Discovery.kt               NsdManager + UDP multicast/broadcast beacons
│   ├── Crypto.kt                  Pair code, auth transcript, pair confirm messages
│   └── FileTransferManager.kt     Resumable chunked transfer + MediaStore publishing
├── features/
│   ├── NotificationRelay.kt       NotificationListenerService + RemoteInput replies
│   ├── SmsRelay.kt                SMS receiver + SmsManager sender
│   ├── RingController.kt          Alarm playback, vibration, stop notification
│   ├── RingActionReceiver.kt      Stop-ring broadcast action
│   ├── DeviceAdminReceiver.kt     Device admin for remote lock
│   └── BootReceiver.kt            Optional start on boot
├── util/
│   ├── AppState.kt                In-memory UI state and events
│   ├── EventBus.kt                RAM-only notification/SMS relay events
│   ├── Json.kt                    JSON configuration + header helper
│   └── Protocol.kt                Constants, base64, SHA-256, endpoints
└── ui/
    ├── MainActivity.kt            Compose entry point + share-sheet/file picker
    ├── MainScreen.kt              Devices, Messages, Files, Settings tabs
    ├── SettingsActivity.kt        Permission and service actions
    ├── SettingsScreen.kt          Settings toggles and admin/notification access
    └── Theme.kt                   Compose Material 3 theme
```

Tech choices: Kotlin, Jetpack Compose, coroutines/Flow, `SSLSocket`, and
`kotlinx.serialization` for JSON. Ed25519 and TLS certificate generation use
BouncyCastle. Private keys are encrypted with an Android Keystore-held AES-GCM key.
Identity, peers, and settings live in app-private storage; cloud backup is disabled.

---

## 2. Identity persistence (must never regenerate)

* Generate UUIDv4 once, on first launch.
* Generate Ed25519 identity key once. Store the private key:
  * Encrypted file key protected by Android Keystore (AES-GCM wrapping), or
  * Keystore-backed key if Ed25519 is supported, else BouncyCastle key encrypted with a
    Keystore-held AES key.
* Generate a persistent self-signed ECDSA P-256 certificate for TLS (store key + cert in
  app-private storage / EncryptedSharedPreferences).
* `identity.json`, `peers.json`, `identity_ed25519.enc`, and `identity_tls.enc` in
  app-private files; settings use `SharedPreferences`. Back up only if the user opts in;
  default no cloud backup (`android:allowBackup="false"`).
* Only a Settings → "Reset identity" action (with a typed confirmation) regenerates.
  It also wipes peers (they would reject the new keys). Never regenerate on app update,
  restart, permission change, or certificate error.
* Key/cert mismatch for a stored peer = security warning + reject connection. Never
  auto-unpair.

---

## 3. Foreground service

* `LinkDropService` is a **foreground service** with a persistent, low-priority
  notification ("LinkDrop connected / searching").
* Manifest:
  * `FOREGROUND_SERVICE`
  * `FOREGROUND_SERVICE_CONNECTED_DEVICE` (the service declares `connectedDevice`)
  * `POST_NOTIFICATIONS` (runtime, Android 13+)
  * `INTERNET`, `ACCESS_NETWORK_STATE`, `ACCESS_WIFI_STATE`, `CHANGE_WIFI_MULTICAST_STATE`
  * `RECEIVE_SMS`, `SEND_SMS`, `VIBRATE`, `WAKE_LOCK`, `RECEIVE_BOOT_COMPLETED`
  * Bluetooth permissions are intentionally not declared until RFCOMM is implemented.
* On boot: `BOOT_COMPLETED` receiver starts the foreground service if the user enabled
  "start on boot".
* Acquire `WifiManager.MulticastLock` for mDNS/UDP multicast while the service is
  running. Release when stopped.
* Battery: explain Doze/battery optimization; offer "ignore battery optimizations" only
  after the user opts in. A persistent foreground notification is required.
* Network callback (`ConnectivityManager.registerDefaultNetworkCallback`) triggers
  immediate rediscovery on Wi-Fi/hotspot changes.

---

## 4. TLS + authentication

* `SSLContext` with the app's persistent ECDSA cert/key. Client and server sockets use
  `verify_mode` equivalent to "no CA validation"; we do manual pinning:
  * compute SHA-256 of the peer's DER cert (`SSLSession.peerCertificates[0].encoded`),
  * compare to pinned `tls_fingerprint` for paired peers,
  * perform the Ed25519 transcript signature exactly as in PROTOCOL §3/§6.
* Use `SSLSocket` for TCP and wrap `BluetoothSocket`'s streams with `SSLSocketFactory`?
  On Android, `SSLSocketFactory.createSocket(socket, host, port, autoClose)` can wrap an
  existing socket — use it over the RFCOMM socket. If a device/OEM rejects wrapping a
  Bluetooth socket, run TLS over a `Socket` adapter using `SSLEngine` with the RFCOMM
  streams (same framing). Implement a small `TlsStream` abstraction.
* `CertificatePinner`-style verification is manual, not OkHttp-specific.
* Enforce timeouts: TLS 10 s, pairing 30 s, ping 20 s / dead after 60 s.

---

## 5. Discovery

* **NsdManager**:
  * `registerService` for `_linkdrop._tcp.` with TXT records (`uuid`, `pub`, `fp`, `v`,
    `port`).
  * `discoverServices`; offload all work from callbacks to coroutines (NSD callbacks are
    fragile). Resolve one at a time / use `registerServiceInfoCallback` on Android 14+.
  * Acquire multicast lock before discovery.
* **UDP**: `DatagramSocket(47392)` with broadcast enabled; send beacons to
  `255.255.255.255`, multicast `239.255.42.99`, gateway, hotspot IPs, last-known peers.
* **Gateway/hotspot probes**: derive the default gateway via `ConnectivityManager`/
  `LinkProperties.routes` (or `WifiManager.dhcpInfo.gateway`), plus the fixed hotspot
  list. TCP-probe port 47391 and unicast a beacon.
* **Last-known endpoints**: persist per peer, try them each cycle.
* **Bluetooth RFCOMM**:
  * `BluetoothAdapter.getRemoteDevice(mac).createRfcommSocketToServiceRecord(SPP_UUID)`
    to connect; `listenUsingRfcommWithServiceRecord(name, SPP_UUID)` to accept.
  * OS-level Bluetooth pairing is separate; LinkDrop pairing is our key pinning. Store the
    peer's Bluetooth MAC in `peers.json` (learned in the LinkDrop pairing handshake).
  * Always listen when Bluetooth is enabled; connect to paired peers' MACs as a fallback.
* Run all discovery methods in parallel; connect attempts are deduplicated per UUID.

---

## 6. Pairing UX

* Show discovered devices with name/type and a "Pair" button.
* Either side can start pairing. Both show the 6-digit code derived per PROTOCOL §7.
  User compares and taps "Codes match".
* Only after both signed confirmations are received: persist UUID + Ed25519 pubkey + TLS
  fingerprint + Bluetooth MAC.
* 30 s timeout; clear pending state on reject/timeout/backgrounding.
* Never auto-pair. Optionally allow "remember this device" after first successful pair.

---

## 7. Permissions and feature implementation

| Feature | Android APIs / permissions | Notes |
|---|---|---|
| Notifications | `NotificationListenerService` + notification access | Filter package list; relay title/text only; drop after dismiss/reply. |
| Inline reply | `RemoteInput`, `Notification.Action.actionIntent` | Find action with `SEMANTIC_ACTION_REPLY`; `RemoteInput.addResultsToIntent`; `setResultsSource(SOURCE_FREE_FORM_INPUT)`. No reply action → report `unsupported`. Grouped notifications may have no actions. |
| SMS receive | `RECEIVE_SMS` | `SMS_RECEIVED` receiver; avoid duplicate notifications. Default-SMS role or restricted-settings on sideload. |
| SMS send | `SEND_SMS` | `SmsManager.getDefault().sendTextMessage(...)`; multi-SIM subscription id. |
| Clipboard | `ClipboardManager` (API 29+ listener only while focused; use polling/manual sync if needed) | Android 10+ restricts background clipboard reads. Realistic: sync on app foreground + explicit "send clipboard"; relay incoming clipboard via notification action/clipboard set when allowed. Document this limit. |
| Lock phone | DeviceAdmin + `DevicePolicyManager.lockNow()` | User enables admin in Settings. No accessibility service. |
| Ring phone | `MediaPlayer`/`RingtoneManager` on `STREAM_ALARM`, `Vibrator`, foreground service, wake lock | Loop the alarm ringtone/vibration; stop via notification or PC command. Volume policy access is not required by the current implementation. |
| Files | Storage Access Framework / MediaStore / `DownloadManager`-like | Share-sheet receiver; save to Downloads via MediaStore; chunked + resume as per protocol; use WorkManager for long transfers. |
| Boot | `BOOT_COMPLETED` | Start foreground service if enabled. |

SMS/notification privacy: message content must never be logged or written to disk. On
Android, keep relay content in memory only; do not use Room for it.

---

## 8. Gradle / build

```
android/
├── settings.gradle.kts
├── build.gradle.kts               // AGP, Kotlin, compose
├── gradle.properties
├── gradle/wrapper/...
├── app/
│   ├── build.gradle.kts
│   └── src/main/...
└── .github/workflows/android.yml
```

* `compileSdk`/`targetSdk` = current stable (e.g. 35/36 at build time), `minSdk` = 26
  (Android 8) so Ed25519/foreground service APIs are available.
* Dependencies: Compose BOM, `androidx.core`, `androidx.lifecycle`, `androidx.security`,
  `kotlinx-coroutines-android`, `kotlinx-serialization-json`, BouncyCastle (if needed).
* Signing: debug APK for local installs; release uses a keystore passed via GitHub
  Actions secrets (`KEYSTORE_BASE64`, `KEYSTORE_PASSWORD`, `KEY_ALIAS`, `KEY_PASSWORD`).
* GitHub Actions can run `./gradlew assembleDebug` (and `assembleRelease` with secrets).
  The Android build has not been executed in this environment because the Android SDK is
  intentionally unavailable here.
* Distribution for personal use: sideload. SMS/notification access require manual grants;
  Android 15+ may require "Allow restricted settings" for SMS permissions.

---

## 9. Testing plan for Phase 2

1. **Identity persistence**: kill/relaunch app, reboot device → same UUID/keys; verify
   against the PC peer record. Reset identity → explicit confirmation + peers cleared.
2. **Pairing code**: MITM/proxy test with a second key → codes differ; reject works.
3. **Network change**: Wi-Fi A → hotspot B; PC stays connected/reconnects without
   pairing. Phone hotspot → PC connects to gateway; PC hotspot → phone connects to
   gateway.
4. **Reconnect**: airplane mode toggle, Wi-Fi off/on, Bluetooth off/on; no re-pair.
5. **Notifications**: app with reply action → inline reply from PC; grouped notification
   without actions → clear "not replyable" error.
6. **SMS**: receive + reply via PC; permission-denied path; default-handler role flow.
7. **Clipboard**: bidirectional, loop prevention, password-hint drop, 100 KB limit.
8. **Ring/lock**: ring at max volume while silent/DND (with policy access); stop from PC;
   lock via DeviceAdmin; unauthorized command rejected.
9. **Files**: small/large transfer both directions, >5 MB prompt, switch BT→Wi-Fi,
   disconnect/resume, hash verification, partial file cleanup.
10. **Privacy**: logcat and app storage contain no notification/SMS/clipboard content;
    in-memory store cleared on dismiss/reply/shutdown.

Reuse the C++ phone simulator as a protocol conformance peer for Android testing.

---

## 10. Non-goals / known Android limits

* Silent background clipboard reads are blocked on modern Android; clipboard sync will be
  best-effort (foreground/manual/notification-assisted), clearly documented.
* Inline reply cannot be fabricated for apps that do not expose a `RemoteInput`.
* SMS permissions are restricted; Play Store distribution needs a policy exception
  and default-SMS-role handling.
* Bluetooth RFCOMM transport is not implemented in the Android sources yet; the C++
  Bluetooth path remains a status-only fallback. Wi-Fi TCP discovery/transfer is the
  implemented path.
* Locking the phone requires Device Admin being enabled; no accessibility hack.
* Always-on operation needs a foreground service and battery-optimization education.
* BLE GATT is not a supported alternative; RFCOMM is the specified Bluetooth transport,
  but neither endpoint implements it in this build.
