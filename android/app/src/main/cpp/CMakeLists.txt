cmake_minimum_required(VERSION 3.22.1)
project("community_chat_android")

get_filename_component(AROMA_ROOT
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../../../" ABSOLUTE)

set(FT_DISABLE_ZLIB TRUE CACHE BOOL "" FORCE)
set(FT_DISABLE_BZIP2 TRUE CACHE BOOL "" FORCE)
set(FT_DISABLE_PNG TRUE CACHE BOOL "" FORCE)
set(FT_DISABLE_BROTLI TRUE CACHE BOOL "" FORCE)
add_subdirectory("${AROMA_ROOT}/vendors/freetype" freetype_build)

# Keep NDK r28+ compatibility shims ahead of the sysroot headers for the SDK.
include_directories(BEFORE "${CMAKE_CURRENT_LIST_DIR}/compat")

add_subdirectory("${AROMA_ROOT}/vendors/sqlite3" sqlite3_build)
add_subdirectory("${AROMA_ROOT}/src" aroma_lib)

find_package(Threads REQUIRED)
if(NOT TARGET sodium)
    add_subdirectory(
        "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/libsodium"
        libsodium_build
    )
endif()
if(NOT TARGET noise-c)
    add_subdirectory(
        "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/noise-c"
        noise_build
    )
endif()


set(ANDROID_GLUE_DIR ${ANDROID_NDK}/sources/android/native_app_glue)
set(ANDROID_GLUE_SRC ${ANDROID_GLUE_DIR}/android_native_app_glue.c)

# Bundle Opus for native Android voice chat. Linux still loads the system
# libopus dynamically in media_io.c.
set(OPUS_BUILD_SHARED_LIBRARY OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
set(OPUS_DEEP_PLC OFF CACHE BOOL "" FORCE)
set(OPUS_DRED OFF CACHE BOOL "" FORCE)
set(OPUS_OSCE OFF CACHE BOOL "" FORCE)
add_subdirectory(
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/opus"
    opus_build
    EXCLUDE_FROM_ALL
)

add_library(speexdsp STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/speexdsp/libspeexdsp/mdf.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/speexdsp/libspeexdsp/preprocess.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/speexdsp/libspeexdsp/filterbank.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/speexdsp/libspeexdsp/fftwrap.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/speexdsp/libspeexdsp/smallft.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/speexdsp/libspeexdsp/resample.c"
)
target_compile_definitions(speexdsp PRIVATE
    FLOATING_POINT
    USE_SMALLFT
    EXPORT=
)
target_include_directories(speexdsp PUBLIC
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/voice/speex_config"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/voice/speex_config/speex"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/speexdsp/include"
    PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/speexdsp/libspeexdsp"
)
target_compile_options(speexdsp PRIVATE -O2)

add_library(rnnoise STATIC
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/rnnoise/src/denoise.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/rnnoise/src/rnn.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/rnnoise/src/rnn_data.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/rnnoise/src/pitch.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/rnnoise/src/celt_lpc.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/rnnoise/src/kiss_fft.c"
)
target_include_directories(rnnoise PUBLIC
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/rnnoise/include"
    PRIVATE
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/rnnoise/src"
)
target_compile_options(rnnoise PRIVATE -O2)

add_library(aroma_app SHARED
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/main.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/app/app_theme.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/app/app_ui.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/app/app_splash.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/app/app_auth.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/app/app_nav.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/app/image_viewer.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/app/passcode.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/app/legal_content.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/app/legal_ui.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/chat/chat_backend.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/chat/chat_channels.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/chat/chat_messages.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/chat/chat_composer.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/friends/friends.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/games/games.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/games/chess_engine.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/voice/voice_calls.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/voice/voice_note.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/voice/voice_tor.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/voice/noise_suppress.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/voice/media_io.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/voice/aec.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/voice/ringtone.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/net/p2p.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/net/nat.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/crypto/e2ee.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/crypto/vault.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/storage/local_db.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/qr/qr_scan.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/qr/qr_code.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/platform/android_audio.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/resources/roboto_font.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/resources/ringtone_data.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/quirc/quirc.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/quirc/identify.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/quirc/decode.c"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/quirc/version_db.c"
    "${ANDROID_GLUE_SRC}"
)

target_include_directories(aroma_app PRIVATE
    "${AROMA_ROOT}/include"
    "${AROMA_ROOT}/src/core"
    "${AROMA_ROOT}/src/backends/graphics/utils"
    "${AROMA_ROOT}/vendors/sqlite3"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/quirc"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/opus/include"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/app"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/chat"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/friends"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/games"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/voice"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/net"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/crypto"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/libsodium/src/libsodium/include"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../third_party/noise-c/include"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/storage"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/qr"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/platform"
    "${CMAKE_CURRENT_LIST_DIR}/../../../../../src/resources"
    "${AROMA_ROOT}/src"
    "${ANDROID_GLUE_DIR}"
)

# The passcode KDF runs on demand and is far too slow at the debug
# default -O0 on phones; optimize the app code to avoid ANRs.
target_compile_options(aroma_app PRIVATE -O2)

target_link_libraries(aroma_app PRIVATE
    android
    aroma
    SQLite3
    log
    opus
    speexdsp
    rnnoise
    sodium
    noise-c
    OpenSLES
    dl
    m
)

# Android 15+ supports 16 KB page-size devices. Align every shared object this
# project links to 16 KB boundaries (NDK r28 also does this by default, but
# make it explicit so older toolchains cannot silently regress).
if(ANDROID)
    target_link_options(aroma_app PRIVATE
        "-Wl,-z,max-page-size=16384"
        "-Wl,-z,common-page-size=16384"
    )
endif()
