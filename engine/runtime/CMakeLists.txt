add_compile_definitions(PLANA_LOG_CATEGORY=Runtime)
add_library(plana_runtime STATIC
    src/AudioSystems.cpp
    src/FrameHistory.cpp
    src/InputTickLog.cpp
    src/InterpolationSystems.cpp
    src/PlayerJoin.cpp
    src/Runtime.cpp
    src/RuntimeCamera.cpp
    src/RuntimeCapture.cpp
    src/RuntimeFrame.cpp
    src/RuntimeInput.cpp
    src/RuntimeInspect.cpp
    src/RuntimeReplay.cpp
    src/RuntimeScene.cpp
    src/RuntimeSystems.cpp
    src/RuntimeSequence.cpp
    src/RuntimeTuning.cpp
    src/UiVideoPlayers.cpp
)
add_library(plana::runtime ALIAS plana_runtime)
plana_optimize_in_debug(plana_runtime)

target_include_directories(plana_runtime
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_runtime
    PUBLIC
        plana::core
        plana::platform
        plana::render
        plana::render_extract
        plana::world
    PRIVATE
        plana::rhi
        plana::asset
        plana::physics
        plana::anim
        plana::character
        plana::particles
        plana::audio
        plana::ui
        plana::video
        plana::gameplay
        plana::ai
)
