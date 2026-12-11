cmake_minimum_required(VERSION 3.24)
project(VISEConsumer LANGUAGES C CXX)

find_package(VISE 0.1 CONFIG REQUIRED)
if(NOT TARGET vise::luau_host_api)
    message(FATAL_ERROR "The VISE SDK package is missing its Luau host API target")
endif()

add_library(sdk_c MODULE plugin.c)
target_link_libraries(sdk_c PRIVATE vise::sdk vise::luau_host_api)
target_compile_features(sdk_c PRIVATE c_std_11)

add_library(sdk_cpp MODULE plugin.cpp)
target_link_libraries(sdk_cpp PRIVATE vise::sdk_cpp)

foreach(plugin IN ITEMS sdk_c sdk_cpp)
    set_target_properties(${plugin} PROPERTIES
        PREFIX ""
        SUFFIX ".asi"
        LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/modules"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/modules"
    )
endforeach()
