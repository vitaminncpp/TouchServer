cmake_minimum_required(VERSION 3.28)
project(TouchDroidListener LANGUAGES C CXX)
if(NOT WIN32)
    message(FATAL_ERROR "The desktop listener requires Windows")
endif()
include(quic-dependencies.cmake)

# Reuse the pinned protocol archive cache and build touchdroid::wire without tests.
set(TD_ARCHIVE_CACHE "${CMAKE_CURRENT_LIST_DIR}/../../artifacts/qualification" CACHE PATH "Verified source archive cache" FORCE)
set(TD_PROTOCOL_TESTS OFF CACHE BOOL "" FORCE)
add_subdirectory(../protocol protocol)

# Pinned Nayuki QR-Code-generator v1.8.0 (MIT, qualified in Phase 02.2).
set(qr_archive "${TD_ARCHIVE_CACHE}/qr.tar.gz")
file(DOWNLOAD
    "https://codeload.github.com/nayuki/QR-Code-generator/tar.gz/refs/tags/v1.8.0"
    "${qr_archive}" TIMEOUT 300
    EXPECTED_HASH "SHA256=2ec0a4d33d6f521c942eeaf473d42d5fe139abcfa57d2beffe10c5cf7d34ae60"
    TLS_VERIFY ON)
FetchContent_Declare(qrcodegen URL "${qr_archive}"
    URL_HASH "SHA256=2ec0a4d33d6f521c942eeaf473d42d5fe139abcfa57d2beffe10c5cf7d34ae60"
    EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(qrcodegen)

# Rust SPAKE2-P256 PIN provider (Pakery 0.6.2, production-only crate).
find_program(CARGO_EXECUTABLE cargo REQUIRED)
if(CMAKE_VS_PLATFORM_NAME STREQUAL "ARM64")
    set(TD_RUST_TARGET "aarch64-pc-windows-msvc")
elseif(CMAKE_VS_PLATFORM_NAME STREQUAL "Win32")
    set(TD_RUST_TARGET "i686-pc-windows-msvc")
else()
    set(TD_RUST_TARGET "x86_64-pc-windows-msvc")
endif()
set(TD_PIN_MANIFEST "${CMAKE_CURRENT_LIST_DIR}/../pin/Cargo.toml")
set(TD_PIN_TARGET_DIR "${CMAKE_BINARY_DIR}/pin-cargo")
set(TD_PIN_LIB "${TD_PIN_TARGET_DIR}/${TD_RUST_TARGET}/release/td_pin.lib")
add_custom_command(
    OUTPUT "${TD_PIN_LIB}"
    COMMAND "${CARGO_EXECUTABLE}" build --release --locked --target "${TD_RUST_TARGET}"
            --manifest-path "${TD_PIN_MANIFEST}" --target-dir "${TD_PIN_TARGET_DIR}"
    DEPENDS "${TD_PIN_MANIFEST}" "${CMAKE_CURRENT_LIST_DIR}/../pin/src/lib.rs"
            "${CMAKE_CURRENT_LIST_DIR}/../pin/Cargo.lock"
    COMMENT "Building Rust td_pin staticlib (${TD_RUST_TARGET})"
    VERBATIM)
add_custom_target(td_pin_build DEPENDS "${TD_PIN_LIB}")
add_library(td_pin STATIC IMPORTED GLOBAL)
set_target_properties(td_pin PROPERTIES
    IMPORTED_LOCATION "${TD_PIN_LIB}"
    INTERFACE_INCLUDE_DIRECTORIES "${CMAKE_CURRENT_LIST_DIR}/../pin/include")
add_dependencies(td_pin td_pin_build)

add_library(td_listener STATIC
    src/network.cpp
    src/discovery.cpp
    src/quic.cpp
    src/pairing.cpp
    src/windows_input.cpp
    src/windows_clipboard.cpp
    ../receiver/src/clipboard_worker.cpp
    ../receiver/src/session.cpp
    ../receiver/src/input_dispatcher.cpp
    ../receiver/src/input_worker.cpp
    "${qrcodegen_SOURCE_DIR}/cpp/qrcodegen.cpp")
target_include_directories(td_listener
    PUBLIC include ../receiver/include ../protocol/include ../pin/include
    PRIVATE "${qrcodegen_SOURCE_DIR}/cpp")
target_compile_features(td_listener PUBLIC cxx_std_17)
target_compile_definitions(td_listener PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX _WIN32_WINNT=0x0A00)
target_link_libraries(td_listener
    PUBLIC touchdroid::wire
    PRIVATE td_pin ngtcp2_crypto_boringssl_static ngtcp2_static
        ssl crypto ws2_32 dnsapi iphlpapi crypt32 bcrypt ncrypt ole32 oleaut32 uuid
        ntdll userenv advapi32 synchronization user32 wtsapi32)
if(MSVC)
    target_compile_options(td_listener PRIVATE /W4 /permissive-)
endif()

foreach(lib td_listener td_wire td_messages ngtcp2_static ngtcp2_crypto_boringssl_static ssl crypto)
    set_target_properties(${lib} PROPERTIES ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
        ARCHIVE_OUTPUT_NAME "${lib}")
endforeach()

# Also emit a complete linker manifest (MSBuild .props) for TouchDroid.exe by
# letting CMake resolve every transitive static library for a tiny dummy target.
file(WRITE "${CMAKE_BINARY_DIR}/td_link_deps.py" [=[
import re, sys, xml.etree.ElementTree as ET
vcxproj, out_props = sys.argv[1], sys.argv[2]
ns = {"m": "http://schemas.microsoft.com/developer/msbuild/2003"}
root = ET.parse(vcxproj).getroot()
blocks = []
for ig in root.findall("m:ItemDefinitionGroup", ns):
    cond = ig.attrib.get("Condition", "")
    link = ig.find("m:Link/m:AdditionalDependencies", ns)
    if link is None or not link.text:
        continue
    deps = []
    for d in link.text.split(";"):
        if not d or d.startswith("%(") or d.startswith(("-", "/")):
            continue
        if "\\" in d and not re.match(r"^[A-Za-z]:\\", d):
            d = "$(ListenerBuild)\\" + d
        deps.append(d)
    # Remove test-only profile/probe libs if any appear; keep everything td_listener needs.
    deps_str = ";".join(deps)
    c_attr = f' Condition="{cond}"' if cond else ""
    blocks.append(f'  <ItemDefinitionGroup{c_attr}>\n    <Link>\n      <AdditionalDependencies>{deps_str};%(AdditionalDependencies)</AdditionalDependencies>\n    </Link>\n  </ItemDefinitionGroup>')
with open(out_props, "w", encoding="utf-8") as f:
    f.write('<?xml version="1.0" encoding="utf-8"?>\n<Project xmlns="http://schemas.microsoft.com/developer/msbuild/2003">\n')
    f.write("\n".join(blocks) + "\n")
    f.write('</Project>\n')
]=])
file(WRITE "${CMAKE_BINARY_DIR}/td_link_probe.cpp" "int main() { return 0; }\n")
add_executable(td_link_probe EXCLUDE_FROM_ALL "${CMAKE_BINARY_DIR}/td_link_probe.cpp")
target_link_libraries(td_link_probe PRIVATE td_listener)
find_package(Python3 COMPONENTS Interpreter REQUIRED)
add_custom_command(TARGET td_listener POST_BUILD
    COMMAND "${Python3_EXECUTABLE}" "${CMAKE_BINARY_DIR}/td_link_deps.py"
            "${CMAKE_BINARY_DIR}/td_link_probe.vcxproj"
            "${CMAKE_BINARY_DIR}/td_listener_deps.props"
    VERBATIM)

option(TD_NETWORK_TESTS "Run the transport probes and private listener tests" OFF)
if(TD_NETWORK_TESTS)
    enable_testing()
    add_subdirectory(../../tests/quic tests)
endif()
