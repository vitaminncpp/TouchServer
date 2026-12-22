cmake_minimum_required(VERSION 3.21)
project(TouchDroidNative LANGUAGES CXX)

# Build separately from the WinUI project, including on a headless build agent.
add_subdirectory(native)
include(CTest)
if(BUILD_TESTING)
    add_subdirectory(tests)
endif()
