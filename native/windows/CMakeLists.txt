cmake_minimum_required(VERSION 3.28)
project(TouchDroidListener LANGUAGES C CXX)
if(NOT WIN32)
    message(FATAL_ERROR "The desktop listener requires Windows")
endif()
include(quic-dependencies.cmake)

add_library(td_listener STATIC src/network.cpp src/discovery.cpp src/quic.cpp)
target_include_directories(td_listener PUBLIC include ../receiver/include ../protocol/include)
target_compile_features(td_listener PUBLIC cxx_std_17)
target_compile_definitions(td_listener PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_link_libraries(td_listener PRIVATE ngtcp2_crypto_boringssl_static ngtcp2_static
    ssl crypto ws2_32 dnsapi iphlpapi crypt32 bcrypt ncrypt ole32 oleaut32 uuid)
if(MSVC)
    target_compile_options(td_listener PRIVATE /W4 /permissive-)
endif()

foreach(lib td_listener ngtcp2_static ngtcp2_crypto_boringssl_static ssl crypto)
    set_target_properties(${lib} PROPERTIES ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
        ARCHIVE_OUTPUT_NAME "${lib}")
endforeach()

option(TD_NETWORK_TESTS "Run the transport probes and private listener tests" OFF)
if(TD_NETWORK_TESTS)
    enable_testing()
    add_subdirectory(../../tests/quic tests)
endif()
