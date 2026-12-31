cmake_minimum_required(VERSION 3.28)
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    project(TouchDroidQuicProbe LANGUAGES C CXX)
    include(../../native/windows/quic-dependencies.cmake)
endif()

add_executable(td_quic_probe "${CMAKE_CURRENT_LIST_DIR}/probe.cpp" "${CMAKE_CURRENT_LIST_DIR}/identity.cpp")
target_compile_features(td_quic_probe PRIVATE cxx_std_17)
target_compile_definitions(td_quic_probe PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
target_link_libraries(td_quic_probe PRIVATE ngtcp2_crypto_boringssl_static ngtcp2_static
                      ssl crypto ws2_32 crypt32 ncrypt bcrypt)
if(MSVC)
    target_compile_options(td_quic_probe PRIVATE /W4 /permissive-)
endif()

enable_testing()
foreach(case pair control missing-cert desktop-pin peer-pin version no-datagram small-datagram)
    add_test(NAME quic.${case} COMMAND td_quic_probe ${case})
    set_tests_properties(quic.${case} PROPERTIES TIMEOUT 20)
endforeach()

if(TARGET td_listener)
    set(TD_PIN_PEER_MANIFEST "${CMAKE_CURRENT_LIST_DIR}/pin_peer/Cargo.toml")
    set(TD_PIN_PEER_TARGET_DIR "${CMAKE_BINARY_DIR}/pin-peer-cargo")
    set(TD_PIN_PEER_LIB "${TD_PIN_PEER_TARGET_DIR}/${TD_RUST_TARGET}/release/td_pin_peer.lib")
    add_custom_command(
        OUTPUT "${TD_PIN_PEER_LIB}"
        COMMAND "${CARGO_EXECUTABLE}" build --release --locked --target "${TD_RUST_TARGET}"
                --manifest-path "${TD_PIN_PEER_MANIFEST}" --target-dir "${TD_PIN_PEER_TARGET_DIR}"
        DEPENDS "${TD_PIN_PEER_MANIFEST}" "${CMAKE_CURRENT_LIST_DIR}/pin_peer/src/lib.rs"
                "${CMAKE_CURRENT_LIST_DIR}/pin_peer/Cargo.lock"
        COMMENT "Building test-only Rust td_pin_peer staticlib (${TD_RUST_TARGET})"
        VERBATIM)
    add_custom_target(td_pin_peer_build DEPENDS "${TD_PIN_PEER_LIB}")
    add_library(td_pin_peer STATIC IMPORTED GLOBAL)
    set_target_properties(td_pin_peer PROPERTIES
        IMPORTED_LOCATION "${TD_PIN_PEER_LIB}"
        INTERFACE_INCLUDE_DIRECTORIES "${CMAKE_CURRENT_LIST_DIR}/pin_peer")
    add_dependencies(td_pin_peer td_pin_peer_build)

    target_compile_definitions(td_quic_probe PRIVATE TD_NETWORK_TESTS)
    target_sources(td_quic_probe PRIVATE ../../native/windows/src/profile.cpp)
    target_include_directories(td_quic_probe PRIVATE ../../native/windows/src)
    target_link_libraries(td_quic_probe PRIVATE td_listener td_pin_peer synchronization)
    foreach(case lifecycle policy bind ipv4 ipv6 pairing closed unknown monitor)
        add_test(NAME listener.${case} COMMAND td_quic_probe net-${case})
        set_tests_properties(listener.${case} PROPERTIES TIMEOUT 20)
    endforeach()
    foreach(case window qr-ok qr-wrong qr-mismatch qr-deny qr-persist qr-busy qr-repair qr-cooldown qr-bad-stream pin-ok pin-wrong)
        add_test(NAME pairing.${case} COMMAND td_quic_probe pair-${case})
        set_tests_properties(pairing.${case} PROPERTIES TIMEOUT 30)
    endforeach()
    foreach(case local-stop ok matrix race framing liveness termination worker pause-reset locked lock-ready pause-health
                 just-before deadline expiry-cleanup zero-credit partial-credit reset direction)
        add_test(NAME session.${case} COMMAND td_quic_probe session-${case})
        set_tests_properties(session.${case} PROPERTIES TIMEOUT 30)
    endforeach()
    foreach(case loss watchdog safety ipv6 negotiated grant-denied exact reset
            stall paused slow edit coalescing control win-features win-pipeline)
        add_test(NAME input.${case} COMMAND td_quic_probe input-${case})
        set_tests_properties(input.${case} PROPERTIES TIMEOUT 30)
    endforeach()
    foreach(case roundtrip grants errors protocol retransmit timeout revoke isolation ipv6)
        add_test(NAME clip.${case} COMMAND td_quic_probe clip-${case})
        set_tests_properties(clip.${case} PROPERTIES TIMEOUT 45)
    endforeach()
    # These listener fixtures all bind the production port on loopback.
    set_tests_properties(listener.lifecycle session.worker session.pause-reset
        session.locked session.lock-ready session.pause-health
        PROPERTIES RESOURCE_LOCK listener_port_5480)
endif()
