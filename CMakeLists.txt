cmake_minimum_required(VERSION 3.20)
project(HagemiIME VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(hagemi_ime_headers INTERFACE)
target_include_directories(hagemi_ime_headers INTERFACE ${CMAKE_CURRENT_SOURCE_DIR}/src)

if(MSVC)
  target_compile_options(hagemi_ime_headers INTERFACE /W4 /utf-8)
else()
  target_compile_options(hagemi_ime_headers INTERFACE -Wall -Wextra -Wpedantic)
endif()

add_executable(hagemi_worker src/ai_worker/worker_main.cpp)
target_link_libraries(hagemi_worker PRIVATE hagemi_ime_headers)

option(HAGEMI_BUILD_TESTS "Build Phase 1 unit tests" ON)
if(HAGEMI_BUILD_TESTS)
  enable_testing()
  find_package(Python3 REQUIRED COMPONENTS Interpreter)
  add_test(NAME worker_process COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_worker_process.py $<TARGET_FILE:hagemi_worker>)

  add_executable(test_core_pinyin tests/test_core_pinyin.cpp)
  target_link_libraries(test_core_pinyin PRIVATE hagemi_ime_headers)
  add_test(NAME core_pinyin COMMAND test_core_pinyin)

  add_executable(test_ipc_cancellation tests/test_ipc_cancellation.cpp)
  target_link_libraries(test_ipc_cancellation PRIVATE hagemi_ime_headers)
  add_test(NAME ipc_cancellation COMMAND test_ipc_cancellation)

  add_executable(test_privacy_guard tests/test_privacy_guard.cpp)
  target_link_libraries(test_privacy_guard PRIVATE hagemi_ime_headers)
  add_test(NAME privacy_guard COMMAND test_privacy_guard)
  foreach(t test_core_pinyin test_ipc_cancellation test_privacy_guard)
    if(MSVC)
      target_compile_options(${t} PRIVATE /UNDEBUG)
    else()
      target_compile_options(${t} PRIVATE -UNDEBUG)
    endif()
  endforeach()
endif()
