cmake_minimum_required(VERSION 3.20)
project(HagemiImeSettingsUI VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

enable_testing()

add_executable(test_settings_model tests/test_settings_model.cpp)
target_include_directories(test_settings_model PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

if(MSVC)
  target_compile_options(test_settings_model PRIVATE /W4 /utf-8)
else()
  target_compile_options(test_settings_model PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME settings_model COMMAND test_settings_model)

if(WIN32)
  add_executable(hagemi_settings_ui WIN32 settings_window_win32.cpp)
  target_include_directories(hagemi_settings_ui PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
  if(MSVC)
    target_compile_options(hagemi_settings_ui PRIVATE /W4 /utf-8)
  endif()
endif()