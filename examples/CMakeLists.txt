cmake_minimum_required(VERSION 3.24)
project(ViseExamplesSuite VERSION 0.3.2 LANGUAGES C CXX)

option(VISE_BUILD_EXAMPLES "Build the VISE examples reference suite" ON)

if(NOT VISE_BUILD_EXAMPLES)
    return()
endif()

include(CTest)

set(VISE_SDK_INCLUDE_DIR "" CACHE PATH
    "Optional path to VISE sdk/include when building outside an installed VISE CMake package")

if(NOT TARGET vise::sdk_cpp)
    find_package(VISE 0.1 CONFIG QUIET)
endif()

if(NOT TARGET vise::sdk_cpp)
    if(VISE_SDK_INCLUDE_DIR STREQUAL "")
        get_filename_component(_repo_sdk_include "${CMAKE_CURRENT_SOURCE_DIR}/../sdk/include" ABSOLUTE)
        if(EXISTS "${_repo_sdk_include}/vise.hpp" AND EXISTS "${_repo_sdk_include}/vise_game.hpp")
            set(VISE_SDK_INCLUDE_DIR "${_repo_sdk_include}")
        endif()
    endif()

    if(NOT EXISTS "${VISE_SDK_INCLUDE_DIR}/vise.hpp" OR NOT EXISTS "${VISE_SDK_INCLUDE_DIR}/vise_game.hpp")
        message(FATAL_ERROR
            "Could not locate VISE SDK headers (vise.hpp + vise_game.hpp). "
            "Pass -DCMAKE_PREFIX_PATH=<sdk-prefix> or -DVISE_SDK_INCLUDE_DIR=<path/to/sdk/include>.")
    endif()

    add_library(vise_examples_sdk_local INTERFACE)
    target_include_directories(vise_examples_sdk_local INTERFACE "${VISE_SDK_INCLUDE_DIR}")
    target_compile_features(vise_examples_sdk_local INTERFACE cxx_std_20)
    add_library(vise::sdk ALIAS vise_examples_sdk_local)
    add_library(vise::sdk_cpp ALIAS vise_examples_sdk_local)
    add_library(VISE::sdk ALIAS vise_examples_sdk_local)
endif()

add_subdirectory(cpp-native-mod)
add_subdirectory(cpp-telemetry-hud)
add_subdirectory(cpp-v032-messenger)
add_subdirectory(v032-reference-showcase)
