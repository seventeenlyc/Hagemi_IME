cmake_minimum_required(VERSION 3.16)
project(hagemi_provider_runtime LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(provider_runtime INTERFACE)
target_include_directories(provider_runtime INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/..
)

enable_testing()

# Standalone offline unit test (zero third-party dependencies).
add_executable(test_provider_runtime tests/test_provider_runtime.cpp)
target_link_libraries(test_provider_runtime PRIVATE provider_runtime)

if(MSVC)
    target_compile_options(test_provider_runtime PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(test_provider_runtime PRIVATE -Wall -Wextra -Wpedantic -pthread)
    target_link_libraries(test_provider_runtime PRIVATE pthread)
endif()

add_test(NAME test_provider_runtime COMMAND test_provider_runtime)

# Optional integration test using real provider_wire_adapter.hpp + pinned offline
# nlohmann/json 3.12.0 (NO implicit download / FetchContent allowed).
option(HAGEMI_ENABLE_PROVIDER_RUNTIME_REAL_WIRE_TESTS
       "Build real provider_wire_adapter integration tests with pinned nlohmann_json 3.12.0"
       ON)
if(HAGEMI_ENABLE_PROVIDER_RUNTIME_REAL_WIRE_TESTS)
    set(HAGEMI_PROVIDER_JSON_INCLUDE "" CACHE PATH "Verified nlohmann/json v3.12.0 include directory")
    if(NOT EXISTS "${HAGEMI_PROVIDER_JSON_INCLUDE}/nlohmann/json.hpp")
        message(FATAL_ERROR "Supply -DHAGEMI_PROVIDER_JSON_INCLUDE=<directory>. No implicit downloads.")
    endif()
    file(SHA256 "${HAGEMI_PROVIDER_JSON_INCLUDE}/nlohmann/json.hpp" HAGEMI_JSON_SHA256)
    if(NOT HAGEMI_JSON_SHA256 STREQUAL "aaf127c04cb31c406e5b04a63f1ae89369fccde6d8fa7cdda1ed4f32dfc5de63")
        message(FATAL_ERROR "Pinned nlohmann/json SHA-256 mismatch")
    endif()
    add_executable(test_provider_runtime_real_wire tests/test_provider_runtime_real_wire.cpp)
    target_link_libraries(test_provider_runtime_real_wire PRIVATE
        provider_runtime
    )
    target_include_directories(test_provider_runtime_real_wire SYSTEM PRIVATE "${HAGEMI_PROVIDER_JSON_INCLUDE}")
    if(MSVC)
        target_compile_options(test_provider_runtime_real_wire PRIVATE /W4 /permissive- /utf-8)
    else()
        target_compile_options(test_provider_runtime_real_wire PRIVATE -Wall -Wextra -Wpedantic -pthread)
        target_link_libraries(test_provider_runtime_real_wire PRIVATE pthread)
    endif()
    add_test(NAME test_provider_runtime_real_wire COMMAND test_provider_runtime_real_wire)
endif()