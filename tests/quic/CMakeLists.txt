cmake_minimum_required(VERSION 3.28)
project(TouchDroidQuicProbe LANGUAGES C CXX)
if(NOT WIN32)
    message(FATAL_ERROR "This qualification uses Windows CNG and Winsock")
endif()

# Isolate candidate dependencies from packaged builds and the native CI matrix.
include(FetchContent)
set(archive_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../artifacts/qualification")
file(MAKE_DIRECTORY "${archive_dir}")
function(candidate name url sha256)
    set(path "${archive_dir}/${name}.tar.gz")
    file(DOWNLOAD "${url}" "${path}" EXPECTED_HASH "SHA256=${sha256}" TLS_VERIFY ON)
    FetchContent_Declare(${name} URL "${path}" URL_HASH "SHA256=${sha256}" EXCLUDE_FROM_ALL)
    FetchContent_MakeAvailable(${name})
    set(${name}_SOURCE_DIR "${${name}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()

set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
set(BUILD_SHARED_LIBS OFF)
set(OPENSSL_NO_ASM ON)
if(MSVC)
    add_compile_options(/MP4)
endif()
# Match BORINGSSL_VERSION in ngtcp2's build workflow at v1.27.0.
candidate(boringssl
    https://codeload.github.com/google/boringssl/tar.gz/ed9209cff8b5a2fbc6c10050f29b3355048bda85
    046965cfd80e906a0fdb0226570ecd59432b75e8db82ccd91e93eb169bbd9fe8)
set(BORINGSSL_INCLUDE_DIR "${boringssl_SOURCE_DIR}/include")
set(ENABLE_OPENSSL OFF)
set(ENABLE_BORINGSSL ON)
set(ENABLE_LIB_ONLY ON)
set(ENABLE_SHARED_LIB OFF)
set(ENABLE_STATIC_LIB ON)
candidate(ngtcp2
    https://codeload.github.com/ngtcp2/ngtcp2/tar.gz/refs/tags/v1.27.0
    d06512282a247c4cceff43e0ccd97f1c911e972ca2da1686461834a2662d6141)

add_executable(td_quic_probe probe.cpp identity.cpp)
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
