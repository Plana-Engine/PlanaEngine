add_compile_definitions(PLANA_LOG_CATEGORY=Agent)
add_library(plana_agent STATIC
    src/AgentAuth.cpp
    src/AgentDispatcher.cpp
    src/AgentIpcClient.cpp
    src/AgentIpcServer.cpp
    src/CommandTargets.cpp
    src/DebugCommands.cpp
    src/EditHistoryCommands.cpp
    src/EditorCommandRegistry.cpp
    src/EngineCommands.cpp
    src/EntityCommands.cpp
    src/EntityLinkNames.cpp
    src/JsonRpcFraming.cpp
    src/McpHttp.cpp
    src/McpServerBridge.cpp
    src/ReplayCommands.cpp
    src/SceneCommands.cpp
    src/SimulationCommands.cpp
    src/Socket.cpp
    src/TuningCommands.cpp
    src/UndoStack.cpp
    src/UnsavedEditsFile.cpp
    src/UnsavedWork.cpp
    src/WorldCommands.cpp
    src/WorldEditor.cpp
)
add_library(plana::agent ALIAS plana_agent)

target_include_directories(plana_agent
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_agent
    PUBLIC
        plana::core
        plana::platform
        plana::world
    PRIVATE
        plana::audio
        plana::render
        plana::render_extract
        plana::runtime
)

if(WIN32)
    target_link_libraries(plana_agent
        PRIVATE
            ws2_32
    )
endif()
