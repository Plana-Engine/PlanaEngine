add_compile_definitions(PLANA_LOG_CATEGORY=Cli)
add_library(plana_cli_lib STATIC
    src/CliApp.cpp
    src/MovieWriter.cpp
    src/ScreenshotKey.cpp
)
add_library(plana::cli_lib ALIAS plana_cli_lib)

target_include_directories(plana_cli_lib
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_cli_lib
    PUBLIC
        plana::core
        plana::render
        plana::runtime
        plana::launch
    PRIVATE
        plana::compiler_options
        plana::platform
        plana::rhi
        plana::audio
        plana::agent
        $<$<BOOL:${PLANA_BUILD_EDITOR}>:plana::editor>
)

# Only the CLI and the tests know whether the Editor is built; the engine modules never see this define.
target_compile_definitions(plana_cli_lib PRIVATE $<$<BOOL:${PLANA_BUILD_EDITOR}>:PLANA_BUILD_EDITOR=1>)

add_executable(plana_cli
    src/Main.cpp
)

plana_add_windows_exe_resources(plana_cli)

set_target_properties(plana_cli PROPERTIES
    OUTPUT_NAME "plana"
)

target_link_libraries(plana_cli
    PRIVATE
        plana::compiler_options
        plana::cli_lib
)

plana_record_build(plana_cli plana_cli)
plana_link_while_running(plana_cli)
