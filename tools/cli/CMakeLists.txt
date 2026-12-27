add_compile_definitions(PLANA_LOG_CATEGORY=Cli)
add_library(plana_cli_lib STATIC
    src/MovieWriter.cpp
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
)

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
