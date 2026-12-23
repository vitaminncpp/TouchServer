add_library(td_protocol INTERFACE)
target_include_directories(td_protocol INTERFACE protocol/include)
target_compile_features(td_protocol INTERFACE cxx_std_17)

add_library(td_transport INTERFACE)
target_include_directories(td_transport INTERFACE transport/include)
target_link_libraries(td_transport INTERFACE td_protocol)

add_library(td_receiver STATIC receiver/src/runtime.cpp receiver/src/host.cpp receiver/src/session.cpp
    receiver/src/input_dispatcher.cpp receiver/src/input_worker.cpp)
target_include_directories(td_receiver PUBLIC receiver/include)
target_link_libraries(td_receiver PUBLIC td_transport)
if(MSVC)
    target_compile_options(td_receiver PRIVATE /W4 /permissive-)
endif()

if(WIN32)
    add_library(td_profile STATIC windows/src/profile.cpp)
    target_include_directories(td_profile PUBLIC windows/include)
    target_link_libraries(td_profile PUBLIC td_receiver PRIVATE ncrypt crypt32 bcrypt)
    if(MSVC)
        target_compile_options(td_profile PRIVATE /W4 /permissive-)
    endif()
endif()
