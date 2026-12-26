cmake_minimum_required(VERSION 3.16)
project(hagemi_formal_settings LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Read-only reuse of formal non-secret settings contract (src/app_settings/).
set(HAGEMI_APP_SETTINGS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../src/app_settings"
    CACHE PATH "Path to src/app_settings headers")

add_executable(test_formal_settings
    tests/test_formal_settings.cpp
)
target_include_directories(test_formal_settings PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${HAGEMI_APP_SETTINGS_DIR}"
)
if(MSVC)
    target_compile_options(test_formal_settings PRIVATE /W4 /utf-8)
else()
    target_compile_options(test_formal_settings PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()
add_test(NAME test_formal_settings COMMAND test_formal_settings)

if(WIN32)
    add_executable(hagemi_formal_settings_win32 WIN32
        formal_settings_window_win32.cpp
    )
    target_include_directories(hagemi_formal_settings_win32 PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}"
        "${HAGEMI_APP_SETTINGS_DIR}"
    )
    target_compile_definitions(hagemi_formal_settings_win32 PRIVATE UNICODE _UNICODE)
    if(MSVC)
        target_compile_options(hagemi_formal_settings_win32 PRIVATE /W4 /utf-8)
    endif()
    target_link_libraries(hagemi_formal_settings_win32 PRIVATE user32 gdi32 comctl32 shell32)
endif()
add_executable(test_settings_control_protocol tests/test_settings_control_protocol.cpp)
target_include_directories(test_settings_control_protocol PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${HAGEMI_APP_SETTINGS_DIR}")
add_test(NAME settings_control_protocol COMMAND test_settings_control_protocol)
if(WIN32)
    add_subdirectory(../../src/settings_control control_fixture)
    target_sources(hagemi_formal_settings_win32 PRIVATE windows_settings_control_client.cpp)
    add_dependencies(hagemi_formal_settings_win32 hagemi_settings_control_fixture)
    add_custom_command(TARGET hagemi_formal_settings_win32 POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            $<TARGET_FILE:hagemi_settings_control_fixture>
            $<TARGET_FILE_DIR:hagemi_formal_settings_win32>/hagemi_settings_control_fixture.exe)
    add_executable(test_windows_settings_control tests/test_windows_settings_control.cpp windows_settings_control_client.cpp)
    target_include_directories(test_windows_settings_control PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}" "${HAGEMI_APP_SETTINGS_DIR}")
    if(MSVC)
        target_compile_options(test_windows_settings_control PRIVATE /W4 /utf-8)
    endif()
    add_dependencies(test_windows_settings_control hagemi_settings_control_fixture)
    add_test(NAME windows_settings_control COMMAND test_windows_settings_control $<TARGET_FILE:hagemi_settings_control_fixture>)
    set_tests_properties(windows_settings_control PROPERTIES TIMEOUT 20)
endif()
