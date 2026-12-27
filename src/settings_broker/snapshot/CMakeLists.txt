cmake_minimum_required(VERSION 3.16)
project(hagemi_broker_snapshot LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(hagemi_broker_snapshot INTERFACE)
target_include_directories(hagemi_broker_snapshot INTERFACE
    "${CMAKE_CURRENT_SOURCE_DIR}"
    "${CMAKE_CURRENT_SOURCE_DIR}/../.."
    "${CMAKE_CURRENT_SOURCE_DIR}/../contract"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../app_settings"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../settings_control"
    "${CMAKE_CURRENT_SOURCE_DIR}/../../config_store"
)

option(HAGEMI_BROKER_SNAPSHOT_BUILD_TESTS "Build broker snapshot bridge unit tests" ON)
if(HAGEMI_BROKER_SNAPSHOT_BUILD_TESTS)
    enable_testing()
    find_package(Threads REQUIRED)
    add_executable(test_broker_snapshot tests/test_broker_snapshot.cpp)
    target_link_libraries(test_broker_snapshot PRIVATE hagemi_broker_snapshot Threads::Threads)
    target_compile_definitions(test_broker_snapshot PRIVATE HAGEMI_BROKER_SNAPSHOT_ENABLE_TEST_ACCESS=1)
    if(MSVC)
        target_compile_options(test_broker_snapshot PRIVATE /W4 /WX /utf-8)
    else()
        target_compile_options(test_broker_snapshot PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()
    add_test(NAME broker_snapshot_tests COMMAND test_broker_snapshot)
    set_tests_properties(broker_snapshot_tests PROPERTIES TIMEOUT 30)
endif()
