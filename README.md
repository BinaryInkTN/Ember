# Ember

Peer-to-peer chat and voice app built with AromaUI. No central server — peers connect directly over Tor onion services or LAN, store everything locally in SQLite, and encrypt messages end-to-end.

## Features

- End-to-end encrypted messaging (X25519 + HKDF-SHA256 + ChaCha20-Poly1305)
- Direct messages, group rooms, replies, edits, pins, forwarding, and file sharing
- Voice calls and voice notes with Opus encoding, SpeexDSP echo cancellation, and RNNoise noise suppression
- Android earpiece / speaker routing toggle
- Friend invites via QR code (`quirc`)
- Local app passcode and biometric unlock
- Themes (Ember, Tide, Moss) and audio settings (AEC, noise suppression, default route)

## Project layout

```
src/
  main.c            Entry point and event loop
  app/              State, UI builders, theme, splash, onboarding, nav, image viewer, passcode
  chat/             Backend sync, channels, messages, composer
  crypto/           X25519, HKDF-SHA256, ChaCha20-Poly1305 E2EE
  friends/          Friends list, requests, invites, QR scanning
  net/              P2P transport and Tor NAT traversal
  platform/         Android audio/routing/insets and Win32 shims
  qr/               QR encoding and decoding
  resources/        Embedded fonts
  storage/          SQLite persistence
  voice/            Calls, voice notes, SpeexDSP AEC, RNNoise, media I/O
third_party/        Submodules: opus, quirc, speexdsp, rnnoise
android/            Android Gradle / NDK project
```

## Build

Clone with submodules:

```bash
git clone --recurse-submodules https://github.com/BinaryInkTN/Ember.git
```

### Linux

```bash
cmake -S . -B build
cmake --build build -j$(nproc)
./build/22_community_chat
```

Requires a Tor Expert Bundle extracted to `tor-bundle/` (or pass `-DTOR_BUNDLE_DIR=<path>`).

### Android

```bash
cd android
./gradlew :app:assembleDebug
```

Requires Android SDK 34 and NDK 25.2.9519653.

### Web

```bash
../../bin/aroma build web
```

Web builds don't include LAN/Tor P2P sockets.

## Local testing (Linux)

Run two instances on separate data directories and ports:

```bash
AROMA_CHAT_DATA_DIR=/tmp/ember_a AROMA_P2P_PORT=4319 AROMA_P2P_DISCOVERY_PORT=4318 ./build/22_community_chat
AROMA_CHAT_DATA_DIR=/tmp/ember_b AROMA_P2P_PORT=4321 AROMA_P2P_DISCOVERY_PORT=4320 AROMA_P2P_PEERS=127.0.0.1:4319 ./build/22_community_chat
```

## Data locations

- Linux: `${XDG_DATA_HOME:-~/.local/share}/AromaCommunity` (override with `AROMA_CHAT_DATA_DIR`)
- Android: app internal files directory
- Web: browser `localStorage`

## License & credits

MIT. Third-party libraries: AromaUI (MIT), Opus (BSD-3), SpeexDSP (BSD-3), RNNoise (BSD-3), quirc (ISC), SQLite3 (Public Domain), Tor (BSD-3), cJSON (MIT), stb_image (MIT), FreeType (FTL).
# Ember
