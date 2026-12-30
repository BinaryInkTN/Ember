cmake_minimum_required(VERSION 3.15)

project(community_chat C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

if(DEFINED ENV{AROMA_SDK_PATH})
    set(AROMA_DIR "$ENV{AROMA_SDK_PATH}")
else()
    get_filename_component(AROMA_DIR
        "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
endif()

if(NOT TARGET aroma)
    add_subdirectory("${AROMA_DIR}" aroma_sdk)
endif()

find_package(Threads REQUIRED)
if(NOT TARGET sodium)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/third_party/libsodium" libsodium_build)
endif()
if(NOT TARGET noise-c)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/third_party/noise-c" noise_build)
endif()

add_library(speexdsp STATIC
    third_party/speexdsp/libspeexdsp/mdf.c
    third_party/speexdsp/libspeexdsp/preprocess.c
    third_party/speexdsp/libspeexdsp/filterbank.c
    third_party/speexdsp/libspeexdsp/fftwrap.c
    third_party/speexdsp/libspeexdsp/smallft.c
    third_party/speexdsp/libspeexdsp/resample.c
)
target_compile_definitions(speexdsp PRIVATE
    FLOATING_POINT
    USE_SMALLFT
    EXPORT=
)
target_include_directories(speexdsp PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/src/voice/speex_config"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/voice/speex_config/speex"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/speexdsp/include"
    PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/speexdsp/libspeexdsp"
)

add_library(rnnoise STATIC
    third_party/rnnoise/src/denoise.c
    third_party/rnnoise/src/rnn.c
    third_party/rnnoise/src/rnn_data.c
    third_party/rnnoise/src/pitch.c
    third_party/rnnoise/src/celt_lpc.c
    third_party/rnnoise/src/kiss_fft.c
)
target_include_directories(rnnoise PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/rnnoise/include"
    PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/rnnoise/src"
)

add_executable(22_community_chat
    src/main.c
    src/app/app_theme.c
    src/app/app_ui.c
    src/app/app_splash.c
    src/app/app_auth.c
    src/app/app_nav.c
    src/app/image_viewer.c
    src/app/passcode.c
    src/app/legal_content.c
    src/app/legal_ui.c
    src/chat/chat_backend.c
    src/chat/chat_channels.c
    src/chat/chat_messages.c
    src/chat/chat_composer.c
    src/friends/friends.c
    src/games/games.c
    src/games/chess_engine.c
    src/voice/voice_calls.c
    src/voice/voice_tor.c
    src/voice/voice_note.c
    src/voice/noise_suppress.c
    src/voice/aec.c
    src/voice/audio_devices.c
    src/voice/ringtone.c
    src/net/nat.c
    src/net/p2p.c
    src/crypto/e2ee.c
    src/crypto/vault.c
    src/storage/local_db.c
    src/qr/qr_scan.c
    src/qr/qr_code.c
    src/voice/media_io.c
    src/platform/android_audio.c
    src/resources/roboto_font.c
    src/resources/ringtone_data.c
    third_party/quirc/quirc.c
    third_party/quirc/identify.c
    third_party/quirc/decode.c
    third_party/quirc/version_db.c
)
target_link_libraries(22_community_chat PRIVATE aroma SQLite3 speexdsp rnnoise sodium noise-c)
target_include_directories(22_community_chat PRIVATE
    "${AROMA_DIR}/src/core"
    "${AROMA_DIR}/src/backends/graphics/utils"
    "${AROMA_DIR}/vendors/sqlite3"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/app"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/chat"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/friends"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/games"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/voice"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/net"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/crypto"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libsodium/src/libsodium/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/noise-c/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/storage"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/qr"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/platform"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/resources"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/quirc"
    "${CMAKE_CURRENT_SOURCE_DIR}/webrtc_engine"
)

if(WIN32)
    # Windows uses the built-in voice_tor.c fallback (no Rust WebRTC or
    # PulseAudio dependencies) and Winsock for P2P networking.
    target_sources(22_community_chat PRIVATE src/voice/win_audio.c)
    target_include_directories(22_community_chat PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/opus/include"
    )
    # Voice notes and voice calls use the vendored Opus codec on Windows.
    set(OPUS_BUILD_SHARED_LIBRARY OFF CACHE BOOL "" FORCE)
    set(OPUS_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
    set(OPUS_BUILD_TESTING OFF CACHE BOOL "" FORCE)
    set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
    set(OPUS_DISABLE_INTRINSICS ON CACHE BOOL "" FORCE)
    set(OPUS_FORTIFY_SOURCE OFF CACHE BOOL "" FORCE)
    set(OPUS_STACK_PROTECTOR OFF CACHE BOOL "" FORCE)
    set(OPUS_INSTALL_PKG_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
    set(OPUS_INSTALL_CMAKE_CONFIG_MODULE OFF CACHE BOOL "" FORCE)
    add_subdirectory("${CMAKE_CURRENT_SOURCE_DIR}/third_party/opus" opus_build)
    target_link_libraries(22_community_chat PRIVATE
        opus ws2_32 iphlpapi advapi32 user32 shell32 bcrypt crypt32 pthread winmm
    )
    # Produce a self-contained GUI executable (no console window and no
    # libwinpthread-1.dll needed).
    target_link_options(22_community_chat PRIVATE -static -mwindows)
    # --- Bundled Tor: copied to <app dir>/tor, where nat.c looks for it ---
    set(TOR_BUNDLE_WIN_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tor-bundle-win"
        CACHE PATH "Extracted Windows Tor Expert Bundle (contains tor/tor.exe)")
    if(EXISTS "${TOR_BUNDLE_WIN_DIR}/tor/tor.exe")
        add_custom_command(TARGET 22_community_chat POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_directory
                "${TOR_BUNDLE_WIN_DIR}/tor" "$<TARGET_FILE_DIR:22_community_chat>/tor"
            COMMENT "Bundling Tor next to the app"
        )
        if(EXISTS "${TOR_BUNDLE_WIN_DIR}/data")
            add_custom_command(TARGET 22_community_chat POST_BUILD
                COMMAND "${CMAKE_COMMAND}" -E copy_directory
                    "${TOR_BUNDLE_WIN_DIR}/data" "$<TARGET_FILE_DIR:22_community_chat>/data"
                COMMENT "Bundling Tor GeoIP data next to the app"
            )
        endif()
        install(DIRECTORY "${TOR_BUNDLE_WIN_DIR}/tor" DESTINATION .)
        if(EXISTS "${TOR_BUNDLE_WIN_DIR}/data")
            install(DIRECTORY "${TOR_BUNDLE_WIN_DIR}/data" DESTINATION .)
        endif()
        if(EXISTS "${TOR_BUNDLE_WIN_DIR}/docs")
            install(DIRECTORY "${TOR_BUNDLE_WIN_DIR}/docs" DESTINATION .)
        endif()
    else()
        message(WARNING
            "Windows Tor not found at ${TOR_BUNDLE_WIN_DIR}/tor/tor.exe. "
            "Extract the Windows Tor Expert Bundle there or pass "
            "-DTOR_BUNDLE_WIN_DIR=<folder>; P2P networking will be unavailable.")
    endif()
    install(TARGETS 22_community_chat RUNTIME DESTINATION .)
elseif(NOT EMSCRIPTEN AND NOT ANDROID)
    set(AROMA_WEBRTC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/webrtc_engine")
    set(AROMA_WEBRTC_LIB "${AROMA_WEBRTC_DIR}/target/release/libaroma_webrtc.a")
    find_program(CARGO_EXECUTABLE cargo)
    if(CARGO_EXECUTABLE)
        add_custom_command(
            OUTPUT "${AROMA_WEBRTC_LIB}"
            COMMAND "${CARGO_EXECUTABLE}" build --release
            WORKING_DIRECTORY "${AROMA_WEBRTC_DIR}"
            DEPENDS "${AROMA_WEBRTC_DIR}/Cargo.toml" "${AROMA_WEBRTC_DIR}/src/lib.rs"
            COMMENT "Building aroma_webrtc native WebRTC engine"
        )
        add_custom_target(aroma_webrtc_build DEPENDS "${AROMA_WEBRTC_LIB}")
        add_dependencies(22_community_chat aroma_webrtc_build)
    endif()

    find_library(PULSE_SIMPLE_LIB pulse-simple)
    find_library(PULSE_LIB pulse)
    target_link_libraries(22_community_chat PRIVATE
        "${AROMA_WEBRTC_LIB}"
        curl
        pthread
        dl
        m
    )
    if(PULSE_SIMPLE_LIB)
        target_link_libraries(22_community_chat PRIVATE "${PULSE_SIMPLE_LIB}")
    endif()
    if(PULSE_LIB)
        target_link_libraries(22_community_chat PRIVATE "${PULSE_LIB}")
    endif()

    # --- Bundled Tor: copied to <app dir>/tor, where nat.c looks for it ---
    set(TOR_BUNDLE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/tor-bundle"
        CACHE PATH "Extracted Tor Expert Bundle (contains tor/tor)")
    if(NOT EXISTS "${TOR_BUNDLE_DIR}/tor/tor")
        message(FATAL_ERROR
            "Tor not found at ${TOR_BUNDLE_DIR}/tor/tor. "
            "Extract the bundle there or pass -DTOR_BUNDLE_DIR=<folder>.")
    endif()
    add_custom_command(TARGET 22_community_chat POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_directory
            "${TOR_BUNDLE_DIR}/tor" "$<TARGET_FILE_DIR:22_community_chat>/tor"
        COMMENT "Bundling Tor next to the app"
    )
    install(TARGETS 22_community_chat RUNTIME DESTINATION .)
    install(DIRECTORY "${TOR_BUNDLE_DIR}/tor" DESTINATION .
        USE_SOURCE_PERMISSIONS)
    # License texts, if this bundle has them
    if(EXISTS "${TOR_BUNDLE_DIR}/docs")
        install(DIRECTORY "${TOR_BUNDLE_DIR}/docs" DESTINATION .)
    endif()
endif()

if(NOT EMSCRIPTEN)
    find_package(Vulkan QUIET)
    if(Vulkan_FOUND)
        target_link_libraries(22_community_chat PRIVATE Vulkan::Vulkan)
    endif()
endif()

if(EMSCRIPTEN)
    target_sources(22_community_chat PRIVATE src/voice/webrtc_web.c)
    set_target_properties(22_community_chat PROPERTIES SUFFIX ".html")
    target_link_options(22_community_chat PRIVATE
        "-sMIN_WEBGL_VERSION=1"
        "-sMAX_WEBGL_VERSION=2"
        "-sFULL_ES3=1"
        "-sASYNCIFY=1"
        "-sALLOW_MEMORY_GROWTH=1"
        "-sSTACK_SIZE=1048576"
        "-sEXPORTED_RUNTIME_METHODS=UTF8ToString,stringToUTF8,lengthBytesUTF8,HEAPU8,HEAP32,HEAPU32"
        "--shell-file"
        "${CMAKE_CURRENT_SOURCE_DIR}/web/shell.html"
    )

    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/assets")
        target_link_options(22_community_chat PRIVATE
            "--preload-file"
            "${CMAKE_CURRENT_SOURCE_DIR}/assets@/assets"
        )
    endif()

    message(STATUS "Windowing Backend: EMSCRIPTEN/WebGL")
elseif(ANDROID)
    message(STATUS "Windowing Backend: Android Native")
else()
    message(STATUS "Windowing Backend: GLPS")
endif()