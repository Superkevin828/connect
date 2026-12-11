# LinkDrop

LinkDrop connects a Linux PC and an Android phone over the local network. It pairs
explicitly, then provides clipboard sync, notification and SMS relay, resumable file
transfer, phone ringing, phone locking, and PC lock/find actions.

The active implementation is C++17/Qt 6 for the PC app, core transport, and phone
simulator, plus Kotlin/Jetpack Compose for Android. The protocol is documented in
[`docs/PROTOCOL.md`](docs/PROTOCOL.md); it is normative and must not be changed casually.

## Features

- Pinned self-signed TLS with Ed25519 identities and signed authentication transcripts.
- Six-digit pairing code with confirmation on both devices.
- Discovery over mDNS, UDP broadcast/multicast, gateway/hotspot probes, and last-known
  endpoints. Bluetooth RFCOMM transport is specified but not implemented in this build.
- Manual clipboard sending with sensitive-data filtering and a 100 KiB limit. Android
  has a Send clip action in the app and foreground notification; incoming PC clipboard
  text is still applied. Automatic PC clipboard polling is opt-in and off by default.
- RAM-only notification and SMS relay; content is removed after reply or dismissal.
- Phone notifications mirrored into the Linux desktop notification center over D-Bus
  with an audible alert and Reply/Dismiss actions where supported; all configurable
  under Settings.
- Resumable SHA-256-verified file transfer over TCP.
- Ring, stop-ring, phone lock, PC lock, and PC find commands gated by per-peer permissions;
  each paired phone has its own action page in the Devices tab.
- Phone-to-PC screen mirroring with H.264 video, AAC audio, A/V sync, a resizable viewer,
  and an optional debug overlay for FPS, bitrate, latency, and drops. Mirroring uses the
  existing secure session and requires an explicit PC consent prompt unless the paired
  phone is set to always allow.
- Closing the window keeps LinkDrop running in the system tray; reopen it from the tray
  icon, or use the tray menu to quit. Disable this with the Settings → Background option.

## Requirements

- A Debian-based Linux distribution (tested development target: Debian/Cutefish).
- C++17 compiler, CMake 3.21+, pkg-config, OpenSSL development files.
- Qt 6.4+ development packages for Core, Network, Gui, Widgets, DBus, Multimedia, and Test.
- Avahi client development files and a running Avahi daemon.
- FFmpeg development libraries: `libavcodec`, `libavutil`, `libswresample`, and
  `libswscale` (for mirror decoding).

Install dependencies on Debian/Ubuntu:

```sh
sudo apt-get update
sudo apt-get install -y build-essential cmake ninja-build pkg-config \
  qt6-base-dev qt6-base-dev-tools qt6-multimedia-dev \
  libavahi-client-dev libavahi-common-dev avahi-daemon libssl-dev \
  libavcodec-dev libavutil-dev libswresample-dev libswscale-dev
```

## Build and test

```sh
cmake -S . -B build -G Ninja
cmake --build build
ctest --test-dir build --output-on-failure
```

## Install

```sh
./install.sh
```

Use `PREFIX="$HOME/.local" ./install.sh` for a per-user install. The script builds,
runs the C++ tests, installs the PC app and phone simulator, and installs the desktop
entry and icon under the selected prefix.

## Run

```sh
linkdrop-pc
```

The PC app reads configuration from `${XDG_CONFIG_HOME:-$HOME/.config}/linkdrop`.
Set `LINKDROP_CONFIG_DIR` to use another directory. Downloaded files go to the
configured downloads directory, defaulting to the XDG Downloads location.

## Phone simulator

The C++ phone simulator exercises the full transport and feature protocol without
Android tooling:

```sh
linkdrop-phone-simulator --name "Test Phone"
```

It prints JSON events and accepts commands such as `list`, `connect <uuid>`,
`pair <uuid>`, `confirm <uuid> yes`, `clip <text>`, `notify <title> <text>`,
`sms <sender> <text>`, `file <uuid> <path>`, `reply <msg-id> <text>`,
`dismiss <msg-id>`, `ring <uuid>`, `stop-ring <uuid>`, `lock <uuid>`, `messages`,
`mirror-start <uuid>`, `mirror-stop`, and `quit`. Mirror commands exercise the control
flow with synthetic media payloads; use the Android app for real capture.
The PC asks before accepting each mirror session unless that phone was explicitly
remembered; stop mirroring from the viewer or that phone's action page.

Useful options: `--config <path>`, `--port 0`, `--discovery-port 0`,
`--auto-confirm`, `--no-udp`, `--no-mdns`, and `--no-bt`.

## Security and privacy

- Peer identity, public keys, TLS fingerprints, permissions, and endpoints are stored in
  `peers.json`; mismatches are rejected and never silently repaired.
- Message and SMS bodies live only in LinkDrop memory and disappear after reply,
  dismissal, or shutdown. Optional desktop notification mirroring passes the text to the
  system notification service, whose retention policy is outside LinkDrop; disable
  “Show phone notifications on this PC” in Settings if that is not acceptable.
- Password-manager clipboard hints are skipped unless explicitly enabled.
- Pairing requires signed confirmation from both sides; the optional auto-confirm setting
  skips the prompt only after it is explicitly enabled.

## Android

Kotlin/Compose sources and Gradle files live in `android/`. The Android app implements
the Wi-Fi TCP path; Bluetooth RFCOMM is not implemented yet. Clipboard text is sent only
when you tap Send clip in the app or in the foreground notification; automatic clipboard
watching and foreground resync are disabled. Received PC clipboard items are still
applied when Receive clipboard is enabled. Android 10+ blocks background clipboard
reads, so the notification action briefly opens LinkDrop to read the clipboard. The
foreground service notification provides Send clip, Lock, Send files, and Stop actions;
while mirroring it instead shows STOP MIRROR. Starting a mirror session requires
approving Android's system screen-capture prompt. On Android 10+ the mirror feature
captures the screen and internal playback audio with MediaProjection,
AudioPlaybackCapture, MediaCodec, and a media-projection foreground service. Android 9
and below mirror video only. DRM/`FLAG_SECURE` content stays black.
Android SDK installation and Android builds are intentionally out of scope for this
environment. See [`docs/ANDROID_PLAN.md`](docs/ANDROID_PLAN.md) for API mappings and
testing plans.

To build a debug APK without a local Android SDK, open
[`build_apk_colab.ipynb`](build_apk_colab.ipynb) in Google Colab. It installs JDK 17 and
the Android SDK, builds with the checked-in Gradle wrapper, and downloads the APK.

## Repository layout

- `core/` — shared C++ transport, identity, discovery, pairing, and feature engine.
- `pc-app/` — Qt Widgets PC application.
- `phone-simulator/` — C++ Qt Core protocol simulator.
- `tests/` — Qt Test suite, including an in-process paired-engine integration test.
- `android/` — Kotlin/Compose Android application sources.
- `docs/` — research notes, normative protocol, and Android plan.
