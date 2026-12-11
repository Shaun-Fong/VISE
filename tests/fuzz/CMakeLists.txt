option(VISE_LIBFUZZER "Build VISE fuzz test binaries with libFuzzer (LLVMFuzzerTestOneInput)" OFF)

add_executable(vise_parser_fuzz_tests
    parser_fuzz_tests.cpp
)

target_link_libraries(vise_parser_fuzz_tests PRIVATE vise::offline_core)
target_include_directories(vise_parser_fuzz_tests PRIVATE
    "${PROJECT_SOURCE_DIR}/plugins/vise-vfs/src"
    "${PROJECT_SOURCE_DIR}/plugins/vise-menu/src"
    "${PROJECT_SOURCE_DIR}/plugins/vise-mnk/src"
)
target_compile_features(vise_parser_fuzz_tests PRIVATE cxx_std_20)

add_executable(vise_luau_font_fuzz_tests
    luau_font_fuzz_tests.cpp
    "${PROJECT_SOURCE_DIR}/plugins/luau/src/guarded_read.cpp"
)

target_link_libraries(vise_luau_font_fuzz_tests PRIVATE vise::offline_core)
target_include_directories(vise_luau_font_fuzz_tests PRIVATE
    "${PROJECT_SOURCE_DIR}/plugins/luau/src"
    "${PROJECT_SOURCE_DIR}/plugins/vise-mnk/src"
)
target_compile_features(vise_luau_font_fuzz_tests PRIVATE cxx_std_20)

foreach(_fuzz_target IN ITEMS vise_parser_fuzz_tests vise_luau_font_fuzz_tests)
    if(MSVC)
        target_compile_options(${_fuzz_target} PRIVATE /W4 /permissive- /utf-8)
    else()
        target_compile_options(${_fuzz_target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()

    if(VISE_LIBFUZZER)
        target_compile_definitions(${_fuzz_target} PRIVATE VISE_LIBFUZZER=1)
        if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
            target_compile_options(${_fuzz_target} PRIVATE -fsanitize=fuzzer)
            target_link_options(${_fuzz_target} PRIVATE -fsanitize=fuzzer)
        endif()
    endif()
endforeach()

if(NOT VISE_LIBFUZZER)
    add_test(NAME vise.offline.parser_fuzz_smoke COMMAND vise_parser_fuzz_tests)
    set_tests_properties(vise.offline.parser_fuzz_smoke PROPERTIES TIMEOUT 15)

    add_test(NAME vise.offline.luau_font_fuzz_smoke COMMAND vise_luau_font_fuzz_tests)
    set_tests_properties(vise.offline.luau_font_fuzz_smoke PROPERTIES TIMEOUT 15)
endif()
