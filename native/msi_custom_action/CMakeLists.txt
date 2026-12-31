cmake_minimum_required(VERSION 3.20)
project(HagemiMsiActions LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "HagemiMsiActions must be built as a Windows x64 DLL")
endif()

if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

add_library(HagemiMsiActions SHARED
  msi_actions.cpp
  HagemiMsiActions.def
)

target_include_directories(HagemiMsiActions PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/..
  ${CMAKE_CURRENT_SOURCE_DIR}/../../src
)

target_compile_definitions(HagemiMsiActions PRIVATE UNICODE _UNICODE)

if(MSVC)
  target_compile_options(HagemiMsiActions PRIVATE /W4 /permissive- /utf-8)
endif()

target_link_libraries(HagemiMsiActions PRIVATE
  msi
  ole32
  advapi32
  bcrypt
  uuid
  shell32
  user32
)
