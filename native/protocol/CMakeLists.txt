cmake_minimum_required(VERSION 3.28)
project(TouchDroidProtocol VERSION 1.0.0 LANGUAGES C CXX)

set(TD_ARCHIVE_CACHE "${CMAKE_BINARY_DIR}/downloads" CACHE PATH "Verified source archive cache")
set(TD_HOST_PROTOC "" CACHE FILEPATH "Optional host protoc 37.1 executable")
option(TD_PROTOCOL_TESTS "Test the portable v1 codec" ${PROJECT_IS_TOP_LEVEL})
include(dependencies.cmake)

add_custom_command(
    OUTPUT touchdroid_v1.pb.cc touchdroid_v1.pb.h
    COMMAND "${protoc}" "--cpp_out=${CMAKE_CURRENT_BINARY_DIR}"
            "--proto_path=${CMAKE_CURRENT_SOURCE_DIR}" touchdroid_v1.proto
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/touchdroid_v1.proto" "${protoc}"
    VERBATIM)
add_library(td_messages STATIC touchdroid_v1.pb.cc touchdroid_v1.pb.h)
target_include_directories(td_messages PUBLIC "${CMAKE_CURRENT_BINARY_DIR}")
target_compile_features(td_messages PUBLIC cxx_std_17)
# Lite's generated public headers need utf8_validity.h.
target_link_libraries(td_messages PUBLIC protobuf::libprotobuf-lite utf8_validity)

add_library(td_wire STATIC src/codec.cpp)
add_library(touchdroid::wire ALIAS td_wire)
target_include_directories(td_wire PUBLIC include)
target_link_libraries(td_wire PUBLIC td_messages)

if(TD_PROTOCOL_TESTS)
    enable_testing()
    add_executable(td_wire_tests tests/codec_tests.cpp)
    target_link_libraries(td_wire_tests PRIVATE td_wire)
    foreach(case fixtures registry framing bounds malformed values)
        add_test(NAME wire.${case} COMMAND td_wire_tests ${case})
        set_tests_properties(wire.${case} PROPERTIES TIMEOUT 30)
    endforeach()
endif()
