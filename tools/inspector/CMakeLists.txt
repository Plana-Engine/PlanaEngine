add_library(plana_inspector_lib STATIC
    src/InspectorApp.cpp
)
add_library(plana::inspector ALIAS plana_inspector_lib)

target_include_directories(plana_inspector_lib
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_inspector_lib
    PUBLIC
        plana::runtime
        plana::agent
    PRIVATE
        plana::compiler_options
        imgui::imgui
        SDL3::SDL3
)

add_executable(plana_inspector
    src/Main.cpp
)

set_target_properties(plana_inspector PROPERTIES
    OUTPUT_NAME "plana_inspector"
)

target_link_libraries(plana_inspector
    PRIVATE
        plana::compiler_options
        plana::inspector
)
