cmake_minimum_required(VERSION 3.16)
project(hagemi_voice_runtime LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
find_package(Threads REQUIRED)

# Reuse of src/voice_session public headers.
set(HAGEMI_VOICE_SESSION_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../voice_session"
    CACHE PATH "Path to src/voice_session headers")

add_executable(test_voice_runtime
    tests/test_voice_runtime.cpp
)
target_include_directories(test_voice_runtime PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${HAGEMI_VOICE_SESSION_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/.."
)
target_link_libraries(test_voice_runtime PRIVATE Threads::Threads)
if(MSVC)
    target_compile_options(test_voice_runtime PRIVATE /W4 /utf-8)
else()
    target_compile_options(test_voice_runtime PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_executable(voice_runtime_fixture
    examples/voice_runtime_fixture.cpp
)
target_include_directories(voice_runtime_fixture PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${HAGEMI_VOICE_SESSION_DIR}"
)
target_link_libraries(voice_runtime_fixture PRIVATE Threads::Threads)
if(MSVC)
    target_compile_options(voice_runtime_fixture PRIVATE /W4 /utf-8)
else()
    target_compile_options(voice_runtime_fixture PRIVATE -Wall -Wextra -Wpedantic)
endif()

enable_testing()
add_test(NAME test_voice_runtime COMMAND test_voice_runtime)
add_test(NAME voice_runtime_fixture COMMAND voice_runtime_fixture)
set_tests_properties(test_voice_runtime voice_runtime_fixture PROPERTIES TIMEOUT 30)
