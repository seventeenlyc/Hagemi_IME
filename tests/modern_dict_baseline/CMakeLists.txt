cmake_minimum_required(VERSION 3.16)
project(hagemi_modern_dict_baseline_probe LANGUAGES CXX)

if(NOT WIN32 OR NOT MSVC)
  message(FATAL_ERROR "Windows MSVC hosted baseline only")
endif()

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Strictly offline: caller MUST supply pinned librime include dir and library path.
set(LIBRIME_INCLUDE_DIR "" CACHE PATH "Path to directory containing rime_api.h")
set(LIBRIME_LIBRARY "" CACHE FILEPATH "Path to librime import/static/shared library")

if(NOT LIBRIME_INCLUDE_DIR OR NOT EXISTS "${LIBRIME_INCLUDE_DIR}/rime_api.h")
  message(FATAL_ERROR "LIBRIME_INCLUDE_DIR must point to a directory containing rime_api.h")
endif()
if(NOT LIBRIME_LIBRARY OR NOT EXISTS "${LIBRIME_LIBRARY}")
  message(FATAL_ERROR "LIBRIME_LIBRARY must point to an existing librime library file")
endif()

add_executable(hagemi_baseline_probe probe.cpp)
target_include_directories(hagemi_baseline_probe PRIVATE "${LIBRIME_INCLUDE_DIR}")
target_link_libraries(hagemi_baseline_probe PRIVATE "${LIBRIME_LIBRARY}")

if(MSVC)
  target_compile_options(hagemi_baseline_probe PRIVATE /W4 /utf-8)
else()
  target_compile_options(hagemi_baseline_probe PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(hagemi_profile_probe profile_probe.cpp)
target_include_directories(hagemi_profile_probe PRIVATE "${LIBRIME_INCLUDE_DIR}")
target_link_libraries(hagemi_profile_probe PRIVATE "${LIBRIME_LIBRARY}")
target_compile_options(hagemi_profile_probe PRIVATE /W4 /utf-8)

add_executable(hagemi_simp_baseline_probe simp_probe.cpp)
target_include_directories(hagemi_simp_baseline_probe PRIVATE "${LIBRIME_INCLUDE_DIR}")
target_link_libraries(hagemi_simp_baseline_probe PRIVATE "${LIBRIME_LIBRARY}")
target_compile_options(hagemi_simp_baseline_probe PRIVATE /W4 /utf-8)

add_executable(hagemi_correction_probe correction_probe.cpp)
target_include_directories(hagemi_correction_probe PRIVATE "${LIBRIME_INCLUDE_DIR}")
target_link_libraries(hagemi_correction_probe PRIVATE "${LIBRIME_LIBRARY}")
target_compile_options(hagemi_correction_probe PRIVATE /W4 /utf-8)

add_executable(hagemi_settings_rime_probe settings_rime_probe.cpp)
target_include_directories(hagemi_settings_rime_probe PRIVATE
  "${LIBRIME_INCLUDE_DIR}"
  "${CMAKE_CURRENT_SOURCE_DIR}/../../src/ime_settings"
)
target_link_libraries(hagemi_settings_rime_probe PRIVATE "${LIBRIME_LIBRARY}")
target_compile_options(hagemi_settings_rime_probe PRIVATE /W4 /utf-8)
