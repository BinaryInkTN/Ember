# Ember
Peer-to-peer chat and voice app built with AromaUI. 
Decentralized, and end to end encryption for messages!

## Features

<img src="image.png" width="400"/>
<img src="image-1.png" width="400"/>
<img src="image-2.png" width="400"/>

- End-to-end encrypted messaging (X25519 + HKDF-SHA256 + ChaCha20-Poly1305)
- Direct messages, group rooms, replies, edits, pins, forwarding, and file sharing
- Voice calls and voice notes with Opus encoding, SpeexDSP echo cancellation, and RNNoise noise suppression
- Android earpiece / speaker routing toggle
- Friend invites via QR code (`quirc`)
- Local app passcode and biometric unlock
- Themes (Ember, Tide, Moss) and audio settings (AEC, noise suppression, default route)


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
# Build for android/linux
aroma build android/linux


# Sideload/run the app
aroma run android/linux

# Run on emulator for android
aroma run android --emu
```

Requires Android SDK 34 and NDK 25.2.9519653.

## Data locations

- Linux: `${XDG_DATA_HOME:-~/.local/share}/AromaCommunity` (override with `AROMA_CHAT_DATA_DIR`)
- Android: app internal files directory
- Web: browser `localStorage`

## License & credits

MIT. Third-party libraries: AromaUI (MIT), Opus (BSD-3), SpeexDSP (BSD-3), RNNoise (BSD-3), quirc (ISC), SQLite3 (Public Domain), Tor (BSD-3), cJSON (MIT), stb_image (MIT), FreeType (FTL).
# Ember
