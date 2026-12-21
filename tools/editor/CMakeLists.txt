add_compile_definitions(PLANA_LOG_CATEGORY=Editor)
add_library(plana_editor_lib STATIC
    src/AiChatPanel.cpp
    src/EditHistoryPanel.cpp
    src/EditorShell.cpp
    src/FieldRows.cpp
    src/ContentBrowser.cpp
    src/EditorApp.cpp
    src/EditorSessionCommands.cpp
    src/EditorSessionDialogs.cpp
    src/EditorSessionMenus.cpp
    src/EditorSessionPanels.cpp
    src/EditorSessionScenes.cpp
    src/EditorSessionViewport.cpp
    src/FocusSelection.cpp
    src/PerformancePanel.cpp
    src/Shortcuts.cpp
    src/TimelinePanel.cpp
    src/ViewMenu.cpp
    src/SceneHandoff.cpp
)
add_library(plana::editor ALIAS plana_editor_lib)

target_include_directories(plana_editor_lib
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_editor_lib
    PUBLIC
        plana::core
        plana::platform
        plana::world
        plana::runtime
        plana::ui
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
)
