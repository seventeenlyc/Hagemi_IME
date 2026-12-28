cmake_minimum_required(VERSION 3.25)
project(HagemiHostedEmbeddedSetup LANGUAGES CXX RC)
if(NOT WIN32 OR NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "Hosted setup fixture requires native x64 Windows/MSVC")
endif()
if(NOT HAGEMI_HOSTED_SETUP_TEST OR NOT DEFINED HAGEMI_EMBEDDED_RESOURCE_DIR)
  message(FATAL_ERROR "Explicit hosted setup fixture and generated resources required")
endif()
file(TO_CMAKE_PATH "${HAGEMI_EMBEDDED_RESOURCE_DIR}" HAGEMI_EMBEDDED_RESOURCE_DIR)
if(NOT EXISTS "${HAGEMI_EMBEDDED_RESOURCE_DIR}/payload_resources.hpp" OR
   NOT EXISTS "${HAGEMI_EMBEDDED_RESOURCE_DIR}/payload.rc")
  message(FATAL_ERROR "Generated payload resources missing")
endif()
add_executable(hagemi_hosted_setup setup_entry.cpp "${HAGEMI_EMBEDDED_RESOURCE_DIR}/payload.rc")
set_target_properties(hagemi_hosted_setup PROPERTIES
    CXX_STANDARD 17 CXX_STANDARD_REQUIRED ON CXX_EXTENSIONS OFF
    MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>"
    OUTPUT_NAME "HagemiIME-HostedSetup-Test")
target_include_directories(hagemi_hosted_setup PRIVATE "${HAGEMI_EMBEDDED_RESOURCE_DIR}" ../../src)
target_compile_definitions(hagemi_hosted_setup PRIVATE HAGEMI_HOSTED_SETUP_TEST=1 UNICODE _UNICODE)
target_compile_options(hagemi_hosted_setup PRIVATE "$<$<COMPILE_LANGUAGE:CXX>:/W4;/permissive-;/utf-8>")
target_link_options(hagemi_hosted_setup PRIVATE "/MANIFESTUAC:level='requireAdministrator' uiAccess='false'")
target_link_libraries(hagemi_hosted_setup PRIVATE advapi32 bcrypt ole32 uuid shell32)
