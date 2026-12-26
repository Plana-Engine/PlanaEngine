add_compile_definitions(PLANA_LOG_CATEGORY=World)
add_library(plana_world STATIC
    src/ActiveCamera.cpp
    src/Components.cpp
    src/DebugDrawBuffer.cpp
    src/GameResource.cpp
    src/GraphicsSettings.cpp
    src/PlayerSettings.cpp
    src/Prefab.cpp
    src/PrefabAuthoring.cpp
    src/PrefabHotReload.cpp
    src/PrefabVariant.cpp
    src/SceneEditSet.cpp
    src/SceneSerializer.cpp
    src/SoundSettings.cpp
    src/SystemScheduler.cpp
    src/TuningFile.cpp
    src/TransformSync.cpp
    src/World.cpp
    src/WorldDifference.cpp
    src/WorldSystems.cpp
)
add_library(plana::world ALIAS plana_world)
plana_optimize_in_debug(plana_world)

target_include_directories(plana_world
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_world
    PUBLIC
        plana::core
        plana::platform
)
