add_library(plana_editor_lib STATIC
    src/EditorApp.cpp
)
add_library(plana::editor ALIAS plana_editor_lib)

target_include_directories(plana_editor_lib
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_editor_lib
    PUBLIC
        plana::runtime
        plana::agent
    PRIVATE
        plana::compiler_options
        imgui::imgui
        SDL3::SDL3
)

add_executable(plana_editor
    src/Main.cpp
)

set_target_properties(plana_editor PROPERTIES
    OUTPUT_NAME "plana_editor"
)

target_link_libraries(plana_editor
    PRIVATE
        plana::compiler_options
        plana::editor
)
