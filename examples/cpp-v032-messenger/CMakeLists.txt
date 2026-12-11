cmake_minimum_required(VERSION 3.24)
project(ViseCppV032Messenger VERSION 0.3.2 LANGUAGES CXX)

option(VISE_MESSENGER_BUILD_TESTS "Build offline mock-host C++20 messenger tests" ON)

set(VISE_SDK_INCLUDE_DIR "" CACHE PATH
    "Optional path to VISE sdk/include when building outside an installed VISE CMake package")

if(NOT TARGET vise::sdk_cpp)
    find_package(VISE 0.1 CONFIG QUIET)
endif()

if(NOT TARGET vise::sdk_cpp)
    if(VISE_SDK_INCLUDE_DIR STREQUAL "")
        get_filename_component(_repo_sdk_include "${CMAKE_CURRENT_SOURCE_DIR}/../../sdk/include" ABSOLUTE)
        if(EXISTS "${_repo_sdk_include}/vise.hpp" AND EXISTS "${_repo_sdk_include}/vise_natives.hpp")
            set(VISE_SDK_INCLUDE_DIR "${_repo_sdk_include}")
        endif()
    endif()

    if(NOT EXISTS "${VISE_SDK_INCLUDE_DIR}/vise.hpp" OR NOT EXISTS "${VISE_SDK_INCLUDE_DIR}/vise_natives.hpp")
        message(FATAL_ERROR
            "Could not locate VISE SDK headers (vise.hpp + vise_natives.hpp). "
            "Pass -DCMAKE_PREFIX_PATH=<sdk-prefix> or -DVISE_SDK_INCLUDE_DIR=<path/to/sdk/include>.")
    endif()

    add_library(vise_messenger_sdk_local INTERFACE)
    target_include_directories(vise_messenger_sdk_local INTERFACE "${VISE_SDK_INCLUDE_DIR}")
    target_compile_features(vise_messenger_sdk_local INTERFACE cxx_std_20)
    add_library(vise::sdk_cpp ALIAS vise_messenger_sdk_local)
endif()

add_library(v032_messenger_headers INTERFACE)
target_include_directories(v032_messenger_headers INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_features(v032_messenger_headers INTERFACE cxx_std_20)

add_library(cpp_v032_messenger MODULE src/v032_messenger_plugin.cpp)
target_link_libraries(cpp_v032_messenger PRIVATE vise::sdk_cpp v032_messenger_headers)
target_compile_features(cpp_v032_messenger PRIVATE cxx_std_20)

if(WIN32)
    set(_plugin_suffix ".asi")
else()
    set(_plugin_suffix ".so")
endif()

set_target_properties(cpp_v032_messenger PROPERTIES
    CXX_EXTENSIONS OFF
    PREFIX ""
    SUFFIX "${_plugin_suffix}"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/modules"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/modules"
)

if(MSVC)
    target_compile_options(cpp_v032_messenger PRIVATE /W4 /WX /permissive-)
else()
    target_compile_options(cpp_v032_messenger PRIVATE -Wall -Wextra -Wpedantic -Werror)
endif()

if(VISE_MESSENGER_BUILD_TESTS)
    include(CTest)
    add_executable(v032_messenger_tests
        tests/v032_messenger_tests.cpp
        src/v032_messenger_plugin.cpp
    )
    target_link_libraries(v032_messenger_tests PRIVATE vise::sdk_cpp v032_messenger_headers)
    target_compile_features(v032_messenger_tests PRIVATE cxx_std_20)
    set_target_properties(v032_messenger_tests PROPERTIES CXX_EXTENSIONS OFF)

    if(MSVC)
        target_compile_options(v032_messenger_tests PRIVATE /W4 /WX /permissive-)
    else()
        target_compile_options(v032_messenger_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
    endif()

    add_test(NAME v032_messenger_tests COMMAND v032_messenger_tests)
endif()
