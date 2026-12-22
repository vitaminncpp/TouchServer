include(FetchContent)
file(TO_CMAKE_PATH "${TD_ARCHIVE_CACHE}" cache_dir)
file(MAKE_DIRECTORY "${cache_dir}")
function(td_archive name file url sha256)
    set(path "${cache_dir}/${file}")
    file(DOWNLOAD "${url}" "${path}" EXPECTED_HASH "SHA256=${sha256}" TLS_VERIFY ON)
    FetchContent_Declare(${name} URL "${path}" URL_HASH "SHA256=${sha256}" EXCLUDE_FROM_ALL)
    FetchContent_MakeAvailable(${name})
    set(${name}_SOURCE_DIR "${${name}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(BUILD_SHARED_LIBS OFF)
set(BUILD_TESTING OFF)
set(ABSL_PROPAGATE_CXX_STD ON)
set(protobuf_INSTALL OFF)
set(protobuf_BUILD_PROTOC_BINARIES OFF)
set(protobuf_BUILD_LIBPROTOBUF OFF)
set(protobuf_BUILD_LIBUPB OFF)
set(protobuf_LOCAL_DEPENDENCIES_ONLY ON)
set(protobuf_WITH_ZLIB OFF)
set(protobuf_MSVC_STATIC_RUNTIME OFF)
if(MSVC)
    add_compile_options(/MP2)
endif()

td_archive(absl abseil.tar.gz
    https://codeload.github.com/abseil/abseil-cpp/tar.gz/refs/tags/20250814.1
    1692f77d1739bacf3f94337188b78583cf09bab7e420d2dc6c5605a4f86785a1)
td_archive(protobuf protobuf.tar.gz
    https://codeload.github.com/protocolbuffers/protobuf/tar.gz/refs/tags/v37.1
    8925a1372fbf57fdacf5968eb957f8f0812b25bbe4a683021cee06ce1073fad7)
if(TD_HOST_PROTOC)
    set(protoc "${TD_HOST_PROTOC}")
elseif(CMAKE_HOST_WIN32)
    td_archive(compiler protoc.zip
        https://github.com/protocolbuffers/protobuf/releases/download/v37.1/protoc-37.1-win64.zip
        45c8ba4bd45cee831504da9a1bd410e5c50e3a48bf658553de5586071e7640c0)
    set(protoc "${compiler_SOURCE_DIR}/bin/protoc.exe")
else()
    find_program(protoc protoc REQUIRED NO_CMAKE_FIND_ROOT_PATH)
endif()
execute_process(COMMAND "${protoc}" --version OUTPUT_VARIABLE version
                OUTPUT_STRIP_TRAILING_WHITESPACE COMMAND_ERROR_IS_FATAL ANY)
if(NOT version STREQUAL "libprotoc 37.1")
    message(FATAL_ERROR "Unexpected protoc version: ${version}")
endif()
message(STATUS "Host generator: ${version}")
