set(NOISE_SOURCES
    src/protocol/cipherstate.c
    src/protocol/dhstate.c
    src/protocol/errors.c
    src/protocol/handshakestate.c
    src/protocol/hashstate.c
    src/protocol/internal.c
    src/protocol/names.c
    src/protocol/patterns.c
    src/protocol/rand_sodium.c
    src/protocol/randstate.c
    src/protocol/signstate.c
    src/protocol/symmetricstate.c
    src/protocol/util.c
    src/backend/sodium/cipher-chachapoly.c
    src/backend/sodium/dh-curve25519.c
    src/backend/sodium/hash-sha256.c
    src/noise_unused.c
)
add_library(noise-c STATIC ${NOISE_SOURCES})
target_include_directories(noise-c PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/protocol"
)
target_compile_definitions(noise-c PRIVATE USE_LIBSODIUM=1)
target_link_libraries(noise-c PUBLIC sodium)
