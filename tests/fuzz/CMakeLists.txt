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

    if(TARGET vise_console_engine)
        add_executable(vise_vfs_event_bridge_tests
            "${PROJECT_SOURCE_DIR}/tests/vfs_event_bridge_tests.cpp"
        )
        target_link_libraries(vise_vfs_event_bridge_tests PRIVATE
            vise_console_engine
            vise::offline_core
        )
        target_include_directories(vise_vfs_event_bridge_tests PRIVATE
            "${PROJECT_SOURCE_DIR}/plugins/vise-console/src"
        )
        target_compile_features(vise_vfs_event_bridge_tests PRIVATE cxx_std_20)
        if(MSVC)
            target_compile_options(vise_vfs_event_bridge_tests PRIVATE /W4 /WX /permissive- /utf-8)
        else()
            target_compile_options(vise_vfs_event_bridge_tests PRIVATE -Wall -Wextra -Wpedantic -Werror)
        endif()
        if(WIN32 AND TARGET vise_vfs_asi)
            add_dependencies(vise_vfs_event_bridge_tests vise_vfs_asi)
            add_test(
                NAME vise.offline.vfs_event_bridge
                COMMAND vise_vfs_event_bridge_tests $<TARGET_FILE:vise_vfs_asi>
            )
        else()
            add_test(
                NAME vise.offline.vfs_event_bridge
                COMMAND vise_vfs_event_bridge_tests
            )
        endif()
        set_tests_properties(vise.offline.vfs_event_bridge PROPERTIES TIMEOUT 30)
    endif()
endif()
