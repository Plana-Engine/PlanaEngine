add_compile_definitions(PLANA_LOG_CATEGORY=Agent)
add_library(plana_agent STATIC
    src/AiAgentInstaller.cpp
    src/AiChatCodeCheckpoint.cpp
    src/AiChatReloadNotice.cpp
    src/AiChatRestart.cpp
    src/AiChatSession.cpp
    src/AssetCommands.cpp
    src/AssetImport.cpp
    src/CaptureCommands.cpp
    src/CaptureCompareCommand.cpp
    src/HumanoidCommands.cpp
    src/ImageSheet.cpp
    src/MaterialCommands.cpp
    src/MaterialOverrides.cpp
    src/Mp4Metadata.cpp
    src/ModelSourceFiles.cpp
    src/ParticleCommands.cpp
    src/PlaytestCommand.cpp
    src/RecordingMetadata.cpp
    src/SceneRecorder.cpp
    src/Screenshot.cpp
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
