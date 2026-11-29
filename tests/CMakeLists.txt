include(Catch)

add_executable(plana_tests
    TestCoreFoundation.cpp
    TestCoreMemory.cpp
    TestJobSystem.cpp
    TestRuntimeAndCli.cpp
)

target_link_libraries(plana_tests
    PRIVATE
        Catch2::Catch2WithMain
        plana::core
        plana::platform
        plana::runtime
        plana::cli_lib
)

catch_discover_tests(plana_tests)

add_test(
    NAME plana_cli_headless_10_frames
    COMMAND plana_cli --headless --frames 10 --inspect
)

if(PLANA_ENFORCE_STYLE)
    add_test(
        NAME plana_coding_style_check
        COMMAND "${CMAKE_COMMAND}"
            "-DSOURCE_ROOT=${CMAKE_SOURCE_DIR}"
            "-DCLANG_FORMAT_EXE=${PLANA_CLANG_FORMAT_EXE}"
            -P "${CMAKE_SOURCE_DIR}/cmake/CheckStyle.cmake"
    )
endif()
