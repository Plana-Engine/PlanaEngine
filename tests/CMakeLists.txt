include(Catch)

add_executable(plana_tests
    TestAgentIpcAndMcp.cpp
    TestCoreFoundation.cpp
    TestCoreMemory.cpp
    TestCoreReflection.cpp
    TestJobSystem.cpp
    TestRhiAndRender.cpp
    TestRuntimeAndCli.cpp
    TestWorldEcsAndScene.cpp
)

target_compile_definitions(plana_tests
    PRIVATE
        PLANA_TEST_GOLDEN_DIR="${CMAKE_CURRENT_SOURCE_DIR}/golden"
)

target_link_libraries(plana_tests
    PRIVATE
        Catch2::Catch2WithMain
        plana::core
        plana::platform
        plana::rhi
        plana::render
        plana::world
        plana::runtime
        plana::agent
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
