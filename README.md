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

### Windows

Cross-compile from Linux with MinGW-w64, or build natively with MinGW-w64:

```bash
# Build with the AromaUI CLI (uses x86_64-w64-mingw32-gcc)
aroma build windows --release

# Run under Wine from Linux
aroma run windows

# Package the portable Windows bundle into dist/
aroma bundle windows
```

The manual CMake flow uses `tor-bundle-win/` and produces
`build_windows/22_community_chat.exe` with `tor/` and `data/` beside it:

```bash
cmake -S . -B build_windows \
  -DCMAKE_TOOLCHAIN_FILE=<mingw-toolchain.cmake> \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build_windows -j$(nproc)
```

Requires a Windows Tor Expert Bundle extracted to `tor-bundle-win/` (or pass
`-DTOR_BUNDLE_WIN_DIR=<path>`). The executable is statically linked against
the MinGW runtime; Win32, WGL/OpenGL and DPAPI are used for windowing,
rendering and vault storage.

`aroma bundle windows` writes `dist/Ember-<version>-win64.zip` containing
`Ember.exe`, `tor/`, `data/` and `docs/`.

### Android

Android builds require Android SDK 36, build-tools 36.0.0, NDK
28.2.13676358, and CMake 3.22.1. Use the Aroma CLI for all builds:

```bash
# Debug build
aroma build android

# Sideload/run on a device
aroma run android

# Run on an emulator
aroma run android --emu

# Signed release APK
aroma build android --release

# Signed Android App Bundle for Google Play
aroma build android --release --aab
```

Release builds require an upload keystore. Copy
`android/keystore.properties.example` to `android/keystore.properties`
(gitignored) and fill it in, or export `EMBER_KEYSTORE_PATH`,
`EMBER_KEYSTORE_PASSWORD`, `EMBER_KEY_ALIAS`, and `EMBER_KEY_PASSWORD`.
Release tasks fail clearly if signing material is missing.

See [`docs/play-store.md`](docs/play-store.md) for Play Console metadata, Data
Safety and content-rating answers, store asset paths (`assets/store/`), and the
pre-upload checklist. Reviewer test steps are in
[`docs/reviewer-instructions.md`](docs/reviewer-instructions.md).

### Privacy and legal

- [Privacy Policy](privacy.html) ([Markdown](docs/privacy-policy.md))
- [Community Guidelines & Terms](terms.html) ([Markdown](docs/community-guidelines.md))
- [Child Safety Standards](https://binaryinktn.github.io/Ember/terms.html#child-safety)
- Public URLs: <https://binaryinktn.github.io/Ember/privacy.html>,
  <https://binaryinktn.github.io/Ember/terms.html>, and
  <https://binaryinktn.github.io/Ember/terms.html#child-safety>
- Ember is intended for adults aged 18 and over. Child Safety / CSAM contact:
  <overflowtn@gmail.com>.

## Data locations

- Linux: `${XDG_DATA_HOME:-~/.local/share}/AromaCommunity` (override with `AROMA_CHAT_DATA_DIR`)
- Windows: `%LOCALAPPDATA%/aroma_community_chat` (override with `AROMA_CHAT_DATA_DIR`)
- Android: app internal files directory
- Web: browser `localStorage`

## License & credits

MIT. Third-party libraries: AromaUI (MIT), Opus (BSD-3), SpeexDSP (BSD-3), RNNoise (BSD-3), quirc (ISC), SQLite3 (Public Domain), Tor (BSD-3), cJSON (MIT), stb_image (MIT), FreeType (FTL).
