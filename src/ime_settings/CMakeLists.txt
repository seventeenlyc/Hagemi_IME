cmake_minimum_required(VERSION 3.16)
project(hagemi_ime_settings LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(hagemi_ime_settings INTERFACE)
target_include_directories(hagemi_ime_settings INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}")

enable_testing()

foreach(target test_ime_settings test_dict_importer)
    add_executable(${target} "tests/${target}.cpp")
    target_link_libraries(${target} PRIVATE hagemi_ime_settings)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /utf-8)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
    add_test(NAME ${target} COMMAND ${target})
endforeach()
