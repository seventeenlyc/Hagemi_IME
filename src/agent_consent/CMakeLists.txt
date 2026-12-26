cmake_minimum_required(VERSION 3.16)
project(HagemiAgentConsent VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

enable_testing()

add_executable(test_agent_consent tests/test_agent_consent.cpp)
target_include_directories(test_agent_consent PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(test_agent_consent PRIVATE Threads::Threads)

if(MSVC)
  target_compile_options(test_agent_consent PRIVATE /W4 /utf-8)
else()
  target_compile_options(test_agent_consent PRIVATE -Wall -Wextra -Wpedantic)
endif()

add_test(NAME agent_consent_unit COMMAND test_agent_consent)