cmake_minimum_required(VERSION 3.20)
project(HagemiMsiLauncher LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(NOT WIN32 OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "HagemiIME-Launcher must be built as a Windows x64 executable")
endif()

if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

add_executable(hagemi_msi_launcher WIN32
  launcher_main.cpp
)

set_target_properties(hagemi_msi_launcher PROPERTIES
  OUTPUT_NAME "HagemiIME-Launcher"
)

target_include_directories(hagemi_msi_launcher PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/..
  ${CMAKE_CURRENT_SOURCE_DIR}/../../src
)

target_compile_definitions(hagemi_msi_launcher PRIVATE UNICODE _UNICODE)

if(MSVC)
  target_compile_options(hagemi_msi_launcher PRIVATE /W4 /permissive- /utf-8)
  target_link_options(hagemi_msi_launcher PRIVATE "/MANIFESTUAC:level='asInvoker' uiAccess='false'")
endif()

target_link_libraries(hagemi_msi_launcher PRIVATE
  advapi32
  bcrypt
  ole32
  shell32
  user32
  uuid
)
