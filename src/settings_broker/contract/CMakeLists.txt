cmake_minimum_required(VERSION 3.16)
project(hagemi_broker_contract LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(hagemi_broker_contract INTERFACE)
target_include_directories(hagemi_broker_contract INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}"
)

option(HAGEMI_BROKER_CONTRACT_BUILD_TESTS "Build broker contract unit tests" ON)
if(HAGEMI_BROKER_CONTRACT_BUILD_TESTS)
    enable_testing()
    find_package(Threads REQUIRED)
    add_executable(test_broker_contract tests/test_broker_contract.cpp)
    target_link_libraries(test_broker_contract PRIVATE hagemi_broker_contract Threads::Threads)
    if(MSVC)
        target_compile_options(test_broker_contract PRIVATE /W4 /WX /utf-8)
    else()
        target_compile_options(test_broker_contract PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME broker_contract_tests COMMAND test_broker_contract)
endif()