add_compile_definitions(PLANA_LOG_CATEGORY=Agent)
add_library(plana_agent STATIC
    src/AgentAssetTools.cpp
    src/AgentAuth.cpp
    src/AiChatRestart.cpp
    src/AiChatCodeCheckpoint.cpp
    src/AiChatReloadNotice.cpp
    src/AiChatSession.cpp
    src/AgentCaptureCompare.cpp
    src/AgentCaptureTools.cpp
    src/AgentDebugTools.cpp
    src/AgentDispatcher.cpp
    src/AgentEntityTools.cpp
    src/AgentParticleTools.cpp
    src/AgentPlaytest.cpp
    src/AgentPrefabTools.cpp
    src/AgentReplay.cpp
    src/AgentSceneTools.cpp
    src/AgentSimTools.cpp
    src/EditorCommandRegistry.cpp
    src/AgentToolParams.cpp
    src/UndoStack.cpp
    src/UnsavedEditsFile.cpp
    src/WorldEditor.cpp
    src/ImageSheet.cpp
    src/JsonRpcFraming.cpp
    src/AgentIpcClient.cpp
    src/AgentIpcServer.cpp
    src/MaterialOverrides.cpp
    src/McpServerBridge.cpp
    src/SceneRecorder.cpp
    src/Screenshot.cpp
    src/SocketSubsystem.cpp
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
