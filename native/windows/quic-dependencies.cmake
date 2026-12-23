include(FetchContent)
set(archive_dir "${CMAKE_CURRENT_LIST_DIR}/../../artifacts/qualification")
file(MAKE_DIRECTORY "${archive_dir}")
function(candidate name url sha256)
    set(path "${archive_dir}/${name}.tar.gz")
    file(DOWNLOAD "${url}" "${path}" TIMEOUT 300 EXPECTED_HASH "SHA256=${sha256}" TLS_VERIFY ON)
    FetchContent_Declare(${name} URL "${path}" URL_HASH "SHA256=${sha256}" EXCLUDE_FROM_ALL)
    FetchContent_MakeAvailable(${name})
    set(${name}_SOURCE_DIR "${${name}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()

set(BUILD_TESTING OFF)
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
