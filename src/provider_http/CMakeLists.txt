cmake_minimum_required(VERSION 3.16)
project(hagemi_provider_http LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(provider_http INTERFACE)
target_include_directories(provider_http INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})

if(WIN32)
    target_link_libraries(provider_http INTERFACE winhttp)
endif()

find_package(Threads REQUIRED)
enable_testing()

add_executable(test_provider_http tests/test_provider_http.cpp)
target_link_libraries(test_provider_http PRIVATE provider_http Threads::Threads)
if(WIN32)
    target_link_libraries(test_provider_http PRIVATE ws2_32)
endif()

if(MSVC)
    target_compile_options(test_provider_http PRIVATE /W4 /permissive-)
else()
    target_compile_options(test_provider_http PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME test_provider_http COMMAND test_provider_http)