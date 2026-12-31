cmake_minimum_required(VERSION 3.20)
project(hagemi_settings_app LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
  set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

if(NOT WIN32)
  message(FATAL_ERROR "native/settings_app builds the Windows HagemiIME-Settings.exe binary only.")
endif()

set(HAGEMI_IME_SETTINGS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../src/ime_settings"
    CACHE PATH "Path to src/ime_settings headers")

if(MSVC)
  add_executable(HagemiIME-Settings WIN32
    settings_app_win32.cpp
    app.manifest
  )
else()
  add_executable(HagemiIME-Settings WIN32
    settings_app_win32.cpp
    settings_app.rc
  )
endif()
target_include_directories(HagemiIME-Settings PRIVATE
  "${HAGEMI_IME_SETTINGS_DIR}"
)
target_compile_definitions(HagemiIME-Settings PRIVATE
  UNICODE
  _UNICODE
  _WIN32_WINNT=0x0A00
)
if(MSVC)
  target_compile_options(HagemiIME-Settings PRIVATE /W4 /utf-8)
else()
  target_compile_options(HagemiIME-Settings PRIVATE -Wall -Wextra -Wpedantic)
endif()
target_link_libraries(HagemiIME-Settings PRIVATE
  user32
  gdi32
  comctl32
  comdlg32
  shell32
  advapi32
  ole32
  uuid
)
