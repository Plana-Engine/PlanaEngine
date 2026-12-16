add_compile_definitions(PLANA_LOG_CATEGORY=DevTools)
add_library(plana_devtools_lib STATIC
    src/AiChatPanel.cpp
    src/ContentBrowser.cpp
    src/DevToolsApp.cpp
    src/FocusSelection.cpp
    src/PerformancePanel.cpp
    src/Shortcuts.cpp
    src/ViewMenu.cpp
    src/SceneHandoff.cpp
)
add_library(plana::devtools ALIAS plana_devtools_lib)

target_include_directories(plana_devtools_lib
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_devtools_lib
    PUBLIC
        plana::core
        plana::platform
        plana::world
        plana::runtime
    PRIVATE
        plana::compiler_options
        plana::rhi
        plana::asset
        plana::render
        plana::physics
        plana::anim
        plana::gameplay
        plana::render_extract
        plana::agent
        imgui::imgui
        SDL3::SDL3
)
