cmake_minimum_required(VERSION 3.16)
project(hagemi_app_settings LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(app_settings INTERFACE)
target_include_directories(app_settings INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})

enable_testing()

add_executable(test_app_settings tests/test_app_settings.cpp)
target_link_libraries(test_app_settings PRIVATE app_settings)

if(MSVC)
    target_compile_options(test_app_settings PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(test_app_settings PRIVATE -Wall -Wextra -Wpedantic -pthread)
    target_link_libraries(test_app_settings PRIVATE pthread)
endif()

add_test(NAME test_app_settings COMMAND test_app_settings)