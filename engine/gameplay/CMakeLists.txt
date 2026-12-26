add_compile_definitions(PLANA_LOG_CATEGORY=Gameplay)
add_library(plana_gameplay STATIC
    src/CameraRig.cpp
    src/CameraRigSystems.cpp
    src/CameraRigTypes.cpp
    src/CameraShake.cpp
    src/CharacterSystems.cpp
    src/FollowLag.cpp
    src/GameModule.cpp
    src/GameState.cpp
    src/Interaction.cpp
    src/InteractionCandidates.cpp
    src/InteractionTarget.cpp
    src/LocomotionDebugDraw.cpp
    src/UiAction.cpp
    src/UiScreen.cpp
    src/KinematicMover.cpp
    src/Player.cpp
    src/PlayerSpawn.cpp
    src/PlayerStartDebugDraw.cpp
    src/PlayerCharacterInput.cpp
    src/SaveGame.cpp
    src/SceneLoading.cpp
    src/SkeletonDebugDraw.cpp
    src/InteractionTypes.cpp
)
add_library(plana::gameplay ALIAS plana_gameplay)
plana_precompile_world_header(plana_gameplay)

target_include_directories(plana_gameplay
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_gameplay
    PUBLIC
        plana::core
        plana::platform
        plana::asset
        plana::world
        plana::physics
        plana::anim
        plana::navigation
        plana::ai
        plana::water
    PRIVATE
        plana::compiler_options
)
