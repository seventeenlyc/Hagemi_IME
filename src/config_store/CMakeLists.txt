cmake_minimum_required(VERSION 3.16)
project(HagemiConfigStore VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

enable_testing()

add_executable(test_config_store tests/test_config_store.cpp)
target_include_directories(test_config_store PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

if(MSVC)
  target_compile_options(test_config_store PRIVATE /W4 /utf-8)
else()
  target_compile_options(test_config_store PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(WIN32)
  target_link_libraries(test_config_store PRIVATE Advapi32)
endif()

add_test(NAME config_store_unit COMMAND test_config_store)
