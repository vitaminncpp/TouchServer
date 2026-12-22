cmake_minimum_required(VERSION 3.28)
project(TouchDroidQualification LANGUAGES C CXX)

option(TD_PROTOCOL_ONLY "Build only the portable protocol tests" OFF)
enable_testing()
set(cache_dir "${CMAKE_CURRENT_SOURCE_DIR}/../../artifacts/qualification")
set(TD_ARCHIVE_CACHE "${cache_dir}")
set(TD_PROTOCOL_TESTS ${TD_PROTOCOL_ONLY})
add_subdirectory(../../native/protocol protocol)
if(TD_PROTOCOL_ONLY)
    return()
endif()

if(NOT WIN32)
    message(FATAL_ERROR "The QR renderer uses the Windows CRT")
endif()
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
include(FetchContent)
td_archive(qr qr.tar.gz
    https://codeload.github.com/nayuki/QR-Code-generator/tar.gz/refs/tags/v1.8.0
    2ec0a4d33d6f521c942eeaf473d42d5fe139abcfa57d2beffe10c5cf7d34ae60)

add_executable(td_presence wire.cpp)
target_link_libraries(td_presence PRIVATE td_messages)
foreach(case presence ping tags)
    add_test(NAME protobuf.${case} COMMAND td_presence ${case})
endforeach()

add_executable(td_qr qr.cpp "${qr_SOURCE_DIR}/cpp/qrcodegen.cpp")
target_include_directories(td_qr PRIVATE "${qr_SOURCE_DIR}/cpp")

find_package(Java 17 REQUIRED COMPONENTS Development)
set(zxing "${cache_dir}/zxing.jar")
file(DOWNLOAD https://repo.maven.apache.org/maven2/com/google/zxing/core/3.6.0/core-3.6.0.jar
     "${zxing}" EXPECTED_HASH SHA256=79f35eddfe9d72b3a0c84324a712d6fd4c14263e34cff15cb2ab1f3fad6e5392
     TLS_VERIFY ON)
add_custom_command(
    OUTPUT Scan.class
    COMMAND "${Java_JAVAC_EXECUTABLE}" -cp "${zxing}" -d "${CMAKE_CURRENT_BINARY_DIR}"
            "${CMAKE_CURRENT_SOURCE_DIR}/Scan.java"
    DEPENDS Scan.java "${zxing}"
    VERBATIM)
add_custom_target(scanner ALL DEPENDS Scan.class)
option(TD_SAVE_TEST_CARDS "Save synthetic QR cards for physical scanner testing" OFF)
if(TD_SAVE_TEST_CARDS)
    set(cards "${CMAKE_CURRENT_BINARY_DIR}/cards")
endif()
foreach(address ipv4 ipv6 mixed link)
    foreach(theme light dark)
        add_test(NAME qr.${address}.${theme}
            COMMAND "${Java_JAVA_EXECUTABLE}" -Djava.awt.headless=true -cp ".;${zxing}"
                    Scan "$<TARGET_FILE:td_qr>" ${address} ${theme} ${cards})
        set_tests_properties(qr.${address}.${theme} PROPERTIES TIMEOUT 30)
    endforeach()
endforeach()
