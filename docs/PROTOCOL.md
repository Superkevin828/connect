# LinkDrop Protocol v1

Status: v1, implemented by the C++ Linux PC app, C++ phone simulator, and Kotlin Android app.

Design goals: permanent identity, no re-pairing on network change, authenticated transport,
no cloud, simple to implement in C++ and Kotlin.

---

## 1. Constants

| Name | Value |
|---|---|
| Protocol version | `1` |
| App port (TCP + UDP discovery) | `47391` TCP, `47392` UDP (configurable) |
| mDNS service type | `_linkdrop._tcp.local.` |
| UDP multicast group | `239.255.42.99:47392` |
| Bluetooth RFCOMM channel | `3` |
| Bluetooth SPP UUID | `6b9c7f52-6f4f-4b3a-9d9f-6c6f6f6c64726f70` |
| Large-file prompt threshold | `5 * 1024 * 1024` bytes |
| Frame max header | `1 MiB` |
| File chunk size | `256 KiB` |
| Pair code | 6 decimal digits, zero-padded |

Ports/classes are hints during discovery. The authoritative endpoint is negotiated by the
actual connection and the authenticated `hello`/`hello_ack` exchange.

---

## 2. Identity

Each installation has a permanent identity, generated on first run and **never regenerated
implicitly**:

```json
{
  "protocol_version": 1,
  "uuid": "8a3f...uuid-v4...",
  "name": "my-desktop",
  "created_at": 1765400000,
  "ed25519_public": "base64(raw 32-byte ed25519 public key)",
  "tls_fingerprint": "sha256-hex-of-DER-certificate",
  "bt_mac": "AA:BB:CC:DD:EE:FF or null"
}
```

Files (PC: `~/.config/linkdrop/` or `$LINKDROP_CONFIG_DIR`):

* `identity.json` – the public metadata above.
* `identity_ed25519.pem` – PKCS#8 Ed25519 private key (mode 0600).
* `identity_tls.pem` – PEM private key + self-signed ECDSA P-256 certificate.
* `peers.json` – trusted peers (see §8).
* `settings.json` – user settings / per-peer permissions.

Rules:

* If `identity.json` exists but a key file is missing/corrupt, **fail closed** and tell the
  user to run an explicit reset. Never silently create a new identity.
* `Reset identity` is the only operation that creates a new UUID/keys. It also clears
  `peers.json` (because peers would otherwise reject the new keys).
* Phone (Phase 2) stores these in app-private storage; the Ed25519 key in the Android
  Keystore-wrapped file where possible.

---

## 3. TLS layer

* One persistent self-signed **ECDSA P-256** certificate per identity, used only for TLS.
* TLS 1.2+ is required. Both sides use `verify_mode = CERT_NONE` at the TLS library level.
  Trust is established at the application layer:
  1. the peer's actual TLS certificate is fingerprinted
     (`sha256(DER)`), and
  2. the peer signs the **session transcript** with its long-term Ed25519 key, and
  3. for known peers, that UUID + Ed25519 public key + TLS fingerprint must exactly match
     the pinned values.
* The same TLS layer runs over TCP and Bluetooth RFCOMM (both are stream sockets).

### Session transcript

Let `sep = "|"` and `H = SHA-256`. Both endpoints compute, in this exact order:

```
transcript = H(
  "linkdrop-auth-v1" sep
  client.uuid sep server.uuid sep
  base64(client.nonce) sep base64(server.nonce) sep
  client.tls_fp sep server.tls_fp
)   # raw 32 bytes
```

* `nonce` is 32 random bytes, fresh for every connection.
* `client` = the side that opened the TCP/RFCOMM connection.
* `tls_fp` is the lowercase hex SHA-256 of the DER certificate **observed on this
  connection**, not a value copied from discovery.
* Signature bytes are `Ed25519.sign("linkdrop-auth-v1|" + hex(transcript))` and are sent
  base64-encoded.

---

## 4. Framing

After TLS is up, every message is:

```
+----------------+----------------+-------------------+
| 4-byte BE len  | JSON header    | binary payload    |
| of JSON header | (UTF-8, len N) | (header.payload)  |
+----------------+----------------+-------------------+
```

* `header` is a JSON object; `header.payload` (optional, default `0`) is the number of
  payload bytes that follow. Payload is used for file chunks only.
* Receivers must enforce `N <= 1 MiB` and `payload <= 8 MiB` (chunks are 256 KiB).
* Unknown `type` values are ignored (forward compatibility), unless marked `critical`.
* Every message has:
  * `type` (string, required)
  * `v` (int, protocol version, required)
  * `id` (string, optional correlation id)
  * `ts` (int, unix ms, optional)

Example header:

```json
{"type":"clipboard","v":1,"id":"c-17","ts":1765400000123,"hash":"sha256-hex","text":"hello","payload":0}
```

Binary payload bytes follow immediately after the header if `payload > 0`.

---

## 5. Discovery

Discovery is **parallel and redundant**. Any source that yields a UUID + endpoint starts
an authenticated connection attempt. All methods retry forever.

### 5.1 UDP beacon

Sent every 5 seconds and on network changes to:

* `255.255.255.255:47392` (broadcast),
* `239.255.42.99:47392` (multicast, if join succeeds),
* default gateway IP and common hotspot IPs on `47392` (unicast),
* last-known peer IPs on `47392` (unicast).

Payload (JSON, cleartext; **hints only**):

```json
{
  "type": "linkdrop.beacon",
  "v": 1,
  "uuid": "...",
  "name": "my-desktop",
  "port": 47391,
  "ed25519_public": "base64",
  "tls_fingerprint": "hex",
  "bt_mac": "AA:BB:... or null"
}
```

Receivers:

* Ignore their own UUID.
* If UUID is a known paired peer → add/update last-known endpoint and try to connect now.
* If UUID is unknown → report it to the UI as "discovered" (do not trust the metadata) and
  allow the user to initiate pairing.
* UDP data is **never** used to modify a paired peer's public key or fingerprint. If a
  beacon's key differs from the stored peer, flag a possible impersonation and do not
  connect with the beacon data; the authenticated handshake will still reject it.

### 5.2 mDNS / DNS-SD

* Register `_linkdrop._tcp.local.` instance `LinkDrop-<uuid first 8>` with TXT:
  `uuid`, `name`, `pub` (Ed25519 base64), `fp` (TLS fingerprint), `v=1`, `port`.
* Browse for the same type and resolve to IPv4/IPv6 addresses + port.
* Optional: if `zeroconf` is unavailable, log once and rely on other methods.
* Android Phase 2: `NsdManager` + multicast lock, plus a raw mDNS fallback if needed.

### 5.3 Last-known endpoints

Whenever an authenticated session succeeds (or a beacon is seen from a known peer), append
`ip:port` to the peer's endpoint list (max 8, most recent first). This survives restarts
and is tried every reconnect cycle.

### 5.4 Gateway / hotspot candidates

Always try the current default gateway and these IPs on the app's TCP port, and unicast a
beacon to them:

```
192.168.43.1   192.168.137.1   10.42.0.1   172.20.10.1
```

When the phone is the hotspot, the PC's gateway is the phone. When the PC is the hotspot,
the phone's gateway is the PC. This makes hotspot reconnection work without any user
action and without prior knowledge of the hotspot subnet.

### 5.5 Bluetooth

If the peer record has `bt_mac`, connect RFCOMM channel 3 to it and run the normal TLS +
handshake. Listen on RFCOMM channel 3 for incoming connections. Linux may also use
`org.bluez.Profile1` to register the SPP UUID for SDP/auto-connect. Bluetooth is the
always-on fallback; it is only used for large transfers with user consent (§10.3).

### 5.6 Network changes

Monitor local IPs and the default gateway (PC: `/proc/net/route` + `ip addr`; Android:
`ConnectivityManager.NetworkCallback`). On change: update candidates, bump a
`network_epoch`, and run discovery immediately. Reconnect attempts are deduplicated per
peer.

---

## 6. Connection handshake

After TLS is established:

```
C -> S  hello
S -> C  hello_ack      (includes nonce_s and sig_s over transcript)
C       verify hello_ack sig (if paired) + nonce/fp binding
C -> S  auth           (sig_c over transcript)
S       verify sig_c (if paired)
        both now know the authenticated peer identity
```

### 6.1 `hello` (client → server)

```json
{
  "type": "hello", "v": 1,
  "uuid": "<client uuid>", "name": "my-phone",
  "pub": "<base64 ed25519 public>",
  "tls_fp": "<sha256 hex of client cert>",
  "nonce": "<base64 32 bytes>",
  "bt_mac": "AA:BB:CC:DD:EE:FF or null",
  "target": "<server uuid, optional but recommended>"
}
```

Server checks: TLS peer certificate fingerprint equals `tls_fp`; if `target` is present it
must equal the server UUID; version compatible.

### 6.2 `hello_ack` (server → client)

```json
{
  "type": "hello_ack", "v": 1,
  "uuid": "<server uuid>", "name": "my-desktop",
  "pub": "<base64 ed25519 public>",
  "tls_fp": "<sha256 hex of server cert>",
  "nonce": "<base64 32 bytes>",
  "bt_mac": "... or null",
  "sig": "<base64 ed25519 signature over transcript>",
  "paired": true
}
```

Client checks: TLS fingerprint equals `tls_fp`; if UUID is a known peer, `pub`, `tls_fp`
and the signature must match the pinned record. `paired` is only a hint; the client's
local store is authoritative.

### 6.3 `auth` (client → server)

```json
{"type": "auth", "v": 1, "sig": "<base64 ed25519 signature over transcript>"}
```

Server checks the signature with the `pub` announced in `hello`. If the UUID is known,
`pub`/`tls_fp` must equal the pinned record. If unknown, the session is
`untrusted` and only pairing messages are allowed.

### 6.4 Failure behaviour

* Any mismatch for a **known** peer closes the connection with a security event. The peer
  record is **not** modified/removed.
* Unknown peers: the connection is kept only for pairing and discovery UI. Feature
  messages are rejected.
* Both sides send a small `error` message before closing when practical:

```json
{"type":"error","v":1,"code":"identity_mismatch","message":"pinned key mismatch for uuid ..."}
```

Codes: `bad_version`, `bad_magic`, `identity_mismatch`, `not_paired`, `permission_denied`,
`bad_request`, `unsupported`, `file_error`, `internal`.

---

## 7. Pairing

Pairing is required before any feature message. It can be initiated from either side.

### 7.1 Pair code

Both sides derive the same 6-digit code from the **authenticated** hello values:

```
material = lexicographically sorted [
  uuid_a + ":" + base64(pub_a) + ":" + tls_fp_a,
  uuid_b + ":" + base64(pub_b) + ":" + tls_fp_b
]
code = int.from_bytes(SHA-256("linkdrop-pair-v1|" + material)[0:8], "big") % 1_000_000
display = f"{code:06d}"
```

Use unsigned 64-bit arithmetic for the first eight hash bytes. Signed overflow or signed
remainder produces a different, potentially negative code.

### 7.2 Flow

1. User starts pairing on A (`pair_request`). The same code is shown on A.
2. B receives `pair_request`, computes the same code, shows it, and asks the user to
   compare/accept.
3. On accept, B sends `pair_confirm` with the code + signature.
4. A verifies B's code and signature, then (if its own user accepted) sends its
   `pair_confirm`.
5. B verifies A's confirm. Both sides now persist the peer **only if** both local and
   remote confirmations succeeded.

```json
{"type":"pair_request","v":1,"uuid":"<sender>","name":"...","bt_mac":null}
{"type":"pair_confirm","v":1,"code":"123456","sig":"<base64 sign('linkdrop-pair-confirm-v1|'+hex(transcript)+'|'+code)>"}
{"type":"pair_reject","v":1,"reason":"user_rejected"}
```

* Rejecting or timing out (30 s) clears the pending pair; nothing is stored.
* `pair_confirm` signature must verify against the peer's key from the **current**
  authenticated session, and the code must equal the locally derived code.
* After success both sides may replace the untrusted session with a trusted one (or simply
  mark it trusted). No reconnect is required, but either side may reconnect at any time.

### 7.3 Unpair / forget

An explicit `unpair` message is sent to the peer when possible:

```json
{"type":"unpair","v":1}
```

Then the local peer record is deleted. Peers can also be forgotten locally without the
peer being online. Never auto-unpair on a key mismatch.

---

## 8. Peer storage

`peers.json`:

```json
{
  "peers": {
    "<uuid>": {
      "uuid": "...",
      "name": "my-phone",
      "ed25519_public": "base64",
      "tls_fingerprint": "hex",
      "bt_mac": "AA:BB:CC:DD:EE:FF or null",
      "paired_at": 1765400000,
      "last_seen": 1765400100,
      "endpoints": ["192.168.1.42:47391"],
      "permissions": {
        "notifications": true,
        "sms": true,
        "clipboard": true,
        "files": true,
        "ring": true,
        "lock": true,
        "mirror": false
      }
    }
  }
}
```

Permissions are per peer and enforced on the **receiver** for every feature message. They
can be toggled in PC settings and (Phase 2) phone settings. Defaults are all `true` for
newly paired personal devices except `mirror`. `mirror: false` means "ask on every
offer"; the PC consent dialog also offers an always-allow checkbox that stores `true`.
Users can disable any feature.

---

## 9. Feature messages

All feature messages require a **trusted** session and pass the receiver's permission
check. `msg_id` values are opaque strings chosen by the sender.

### 9.1 Notifications (phone → PC)

```json
{
  "type": "notification", "v": 1, "msg_id": "n-42",
  "app": "com.whatsapp", "app_name": "WhatsApp",
  "title": "Alice", "text": "Are we still on?",
  "posted_at": 1765400000000,
  "replyable": true,
  "kind": "notification"
}
```

PC → phone:

```json
{"type":"reply","v":1,"msg_id":"n-42","text":"Yes, see you at 8","kind":"notification"}
{"type":"dismiss","v":1,"msg_id":"n-42"}
```

Phone must only send notification content to paired peers with `notifications`
permission. LinkDrop holds content in RAM only on the PC and deletes it after
reply/dismiss. If `notify_desktop` is enabled (default), the PC passes a copy to the
desktop notification service over D-Bus; that service's retention policy is outside
LinkDrop. The notification offers Reply when the source is replyable and Dismiss
otherwise; `notify_sound` (default on) controls the local alert sound.

### 9.2 SMS (phone → PC)

```json
{
  "type": "sms", "v": 1, "msg_id": "s-7",
  "sender": "+15551234567", "text": "Hello!",
  "received_at": 1765400000000,
  "subscription_id": 1,
  "replyable": true,
  "kind": "sms"
}
```

Reply (PC → phone):

```json
{"type":"reply","v":1,"msg_id":"s-7","text":"Hi!","kind":"sms","to":"+15551234567"}
```

Phone sends the SMS with `SmsManager` (requires `SEND_SMS` + default-handler/role
requirements on Android). PC shows the reply only in RAM.

### 9.3 Clipboard (bidirectional)

```json
{
  "type": "clipboard", "v": 1,
  "text": "copied text",
  "hash": "sha256-hex-of-utf8-text",
  "ts": 1765400000123,
  "sensitive": false
}
```

Loop prevention:

* Automatic senders send only when the clipboard text hash differs from the last text
  they observed or last applied. A manual Send clip action always attempts to send the
  current text.
* Receiver applies only if `hash` differs from its current clipboard hash and differs
  from the last applied remote hash. It then remembers `(hash, ts)` so it will not echo
  the same value back.
* Duplicates (same hash) are ignored. If two devices copy the same text simultaneously,
  tie-break by `(ts, uuid)` (higher wins); receivers ignore an older `ts` for a different
  hash only if they have a newer local change. In practice the simple hash/timestamp
  guard is enough.
* `sensitive` is set when the source clipboard advertises a password-manager hint
  (`x-kde-passwordManagerHint` / `application/x-kde-passwordManagerHint`). If the
  receiver has "Don't sync passwords" enabled (default **on**), sensitive entries are
  dropped and never logged. Size limit: 100 KB of text.
* Sending is manual on Android: the Send clip app button and foreground notification
  action send the current clipboard text. Automatic PC clipboard polling and Android
  foreground resync are disabled. The PC auto-send timer is opt-in through
  `clipboard_auto_send` and off by default. Android's `clipboard_sync` setting controls
  whether received PC clipboard text is applied. Per-peer clipboard permission still
  gates both directions.

Implementation note (non-normative): the PC client uses the native Qt clipboard and does
not require `wl-clipboard`, `xclip`, or `xsel`. Android does not register a clipboard
change listener; Send clip reads the clipboard once, when invoked from the focused app.
The notification action opens LinkDrop briefly to gain clipboard access because Android
10+ prevents background applications from reading the clipboard.

### 9.4 Commands

```json
{"type":"command","v":1,"cmd":"ring","action":"start","duration_s":120}
{"type":"command","v":1,"cmd":"ring","action":"stop"}
{"type":"command","v":1,"cmd":"lock"}
{"type":"command","v":1,"cmd":"find"}
```

* `ring` + `start/stop`: ring the phone at maximum volume, even in silent mode (alarm
  stream + Notification Policy Access; Phase 2).
* `lock`: lock the target device. Phone uses DeviceAdmin `lockNow()`; PC uses
  logind/desktop lock.
* `find`: optional PC alarm/notification.
* Receivers send a result:

```json
{"type":"command_result","v":1,"cmd":"lock","ok":true,"error":null}
```

Commands are only accepted from paired peers with `ring`/`lock` permission.

### 9.5 Files (bidirectional, resumable)

```json
{"type":"file_start","v":1,"transfer_id":"<sha256(name|size)[:32]>","name":"photo.jpg","size":7321843,"mime":"image/jpeg","sha256":"<optional full hash>","payload":0}
{"type":"file_resume","v":1,"transfer_id":"...","offset":1048576}
{"type":"file_chunk","v":1,"transfer_id":"...","offset":1048576,"payload":262144}
{"type":"file_end","v":1,"transfer_id":"...","sha256":"<full hex>","payload":0}
{"type":"file_cancel","v":1,"transfer_id":"...","reason":"user"}
{"type":"file_result","v":1,"transfer_id":"...","ok":true,"path":"/home/u/Downloads/photo.jpg","error":null}
```

`path` is informational and may be an absolute path or a platform content URI.

Rules:

* `transfer_id = first 32 hex chars of SHA-256(name + "|" + size)`. It is stable across
  retries so both sides can resume. If the same name+size appears twice concurrently, a
  random suffix is added by the sender and announced in `file_start`.
* Receiver keeps parts under its downloads area (`downloads/.parts/<transfer_id>.part` on
  the PC; an app-private `.parts/<transfer_id>.part` on Android). On `file_start` it
  replies `file_resume` with the current size of the part file (0 for new).
* Sender seeks to `offset`, sends 256 KiB `file_chunk`s, then `file_end`. Receiver
  verifies the final SHA-256, publishes the file atomically (rename), and sends
  `file_result`.
* On disconnect the `.part` file stays. A later retry with the same name+size resumes.
* Sender progress: bytes sent / total; receiver progress: bytes written / total.
* Large files (>5 MiB) while only Bluetooth is available trigger the UI prompt (§10.3).

### 9.6 Screen mirroring (phone → PC)

Screen mirroring runs on the existing trusted session. It never opens a second
connection, port, TLS handshake, or pairing flow.

```json
{"type":"mirror_offer","v":1,"session_id":"mirror-<random>","video":{"codec":"h264","width":1280,"height":720,"fps":30,"bitrate":3500000},"audio":{"codec":"aac","sample_rate":48000,"channels":2},"payload":0}
{"type":"mirror_accept","v":1,"session_id":"mirror-<random>","request_keyframe":true,"payload":0}
{"type":"mirror_reject","v":1,"session_id":"mirror-<random>","reason":"user_rejected","payload":0}
{"type":"mirror_stop","v":1,"session_id":"mirror-<random>","reason":"user_stop","payload":0}
{"type":"mirror_keyframe","v":1,"session_id":"mirror-<random>","payload":0}
{"type":"mirror_video","v":1,"session_id":"mirror-<random>","pts_ms":1234,"codec":"h264","keyframe":true,"payload":20000}
{"type":"mirror_audio","v":1,"session_id":"mirror-<random>","pts_ms":1234,"codec":"aac","sample_rate":48000,"channels":2,"payload":640}
```

Rules:

* The PC validates `session_id` (1–64 chars), H.264 video dimensions/fps/bitrate, and
  optional AAC parameters before accepting. Invalid offers receive `mirror_reject`.
* If the peer's `mirror` permission is `true`, the PC accepts automatically. If `false`,
  the PC prompts; `Always allow this phone` stores the permission as `true`.
* Only one mirror session is active at a time. A second offer receives
  `reason: "busy"`.
* Video is H.264 Annex B without B-frames, normally 720p/30fps/3–4 Mbps, with a keyframe
  every 1–2 s. Audio is AAC-LC in ADTS, normally 48 kHz stereo in ~20 ms chunks.
* `pts_ms` is a monotonic sender timestamp in milliseconds. The PC uses it for A/V sync.
* Either side may send `mirror_stop`; the PC must stop decoding/playback and the phone
  must release its encoders, projection, audio capture, and foreground service.
* `mirror_keyframe` asks the sender for a fresh IDR frame. The PC sends it after decoder
  loss/queue drops, throttled to at most once every 500 ms. The sender should clear any
  queued delta frames and emit a keyframe.
* Keep at most one mirror frame in flight. Use bounded queues; drop oldest delta frames
  under backpressure and request a keyframe after drops. Control messages must not queue
  behind video.
* `mirror_video`/`mirror_audio` payloads are limited to 4 MiB by the receiver. Keep
  mirror media out of logs and disk; it exists only in memory.
* A lost connection stops the session after at most ~10 s. `FLAG_SECURE` content renders
  black and must not be bypassed.

### 9.7 Ping / keepalive

```json
{"type":"ping","v":1,"ts":1765400000000}
{"type":"pong","v":1,"ts":1765400000000}
```

Used every 20 s of idle to detect dead links. A missing pong for 60 s closes the link and
triggers reconnect.

---

## 10. Transport selection and status

### 10.1 Small data

Notifications, SMS, clipboard, commands and pings prefer **Bluetooth** when a trusted BT
session exists, otherwise TCP (Wi-Fi/hotspot). Any authenticated link is acceptable.

### 10.2 Large data

Files prefer **TCP** if available; Bluetooth only with user consent when no TCP link
exists. If a TCP link appears while a slow BT transfer is running, the PC offers to switch
(§10.3) and resumes on TCP from the current offset.

### 10.3 Large-file prompt

When `size > 5 MiB`, only BT is connected, and no prompt was already answered:

```
"This file is large. Turn on hotspot or Wi-Fi on either device for a much faster transfer?"
[I turned it on – retry]   [Send slowly over Bluetooth]
```

* Retry: discovery is forced, wait up to 120 s for a TCP link, then transfer (resuming
  from offset 0 or the current part offset).
* Slow: continue over BT. If TCP later appears, offer switch and resume.

### 10.4 Status strings

* `Connected via Wi-Fi`
* `Connected via Hotspot` (peer IP is the local default gateway, or either side is on a
  known hotspot subnet)
* `Connected via Bluetooth`
* Combined links: `Connected via Wi-Fi + Bluetooth` (display purposes only)
* `Disconnected – searching…`

Classification (PC): if the peer's address equals the default gateway or is in a known
hotspot prefix (`192.168.43.*`, `192.168.137.*`, `10.42.*`, `172.20.10.*`), show
"Hotspot", else "Wi-Fi". Bluetooth sessions are always "Bluetooth".

---

## 11. Privacy rules (normative)

1. Notification/SMS/clipboard content exists **only in LinkDrop RAM** on the PC. It is
   never written to LinkDrop files, logs, crash dumps, or telemetry. Optional desktop
   notification mirroring hands the content to the desktop notification service; its
   retention policy is outside LinkDrop and can be disabled with `notify_desktop`. Logs
   may contain event type, UUID, size and timestamp, never the text/title/body.
2. After the user replies to or dismisses a message, its content is deleted from PC
   memory immediately. The in-memory store is also cleared on shutdown.
3. Clipboard password-manager hints are honored; "Don't sync passwords" defaults on.
4. Files are the only content written to disk, and only to the configured downloads
   folder.
5. No accounts, no cloud, no analytics, no outbound traffic except discovery/connection
   to peers on the local network/Bluetooth.
6. Screen-mirroring video/audio frames exist only in RAM for live playback. They are
   never recorded, persisted, logged, or sent anywhere except the accepted peer session.

---

## 12. Errors and timeouts

| Situation | Behaviour |
|---|---|
| Pair timeout | 30 s, clear pending state |
| Handshake timeout | 10 s, close |
| Idle ping | every 20 s; close after 60 s without pong |
| Reconnect | exponential-ish: immediately, 2 s, 5 s, 10 s, 30 s cap; discovery restarts on network change |
| Unknown message type | ignore (log type only) |
| Permission denied | `error`/`command_result` with `permission_denied`; never execute |
| Key/cert mismatch | close + security event; keep stored peer |
| File hash mismatch | delete/keep part? Keep `.part` for retry, report `file_error` |

---

## 13. Compatibility / versioning

* `v` is the protocol version. A receiver must accept the same major version; unknown
  fields are ignored. Version bumps will be documented here.
* Capabilities can be advertised in `hello` later (`caps` array) without breaking v1.
* The Android app must implement: identity persistence, TLS+fingerprint pinning +
  Ed25519 transcript signatures, pairing, framing, UDP/mDNS/gateway/last-known
  discovery, TCP + RFCOMM links, notifications/SMS/reply, clipboard, files/resume,
  ring/lock. Screen mirroring is optional; an implementation that omits it keeps the
  `mirror` permission false and ignores mirror frames. It may omit other optional
  PC-only features (`find` on PC).
