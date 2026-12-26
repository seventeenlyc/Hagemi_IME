cmake_minimum_required(VERSION 3.16)
project(HagemiVoiceSession VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

enable_testing()

add_executable(test_voice_session tests/test_voice_session.cpp)
target_include_directories(test_voice_session PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(test_voice_session PRIVATE Threads::Threads)

if(MSVC)
  target_compile_options(test_voice_session PRIVATE /W4 /utf-8)
else()
  target_compile_options(test_voice_session PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME voice_session_unit COMMAND test_voice_session)