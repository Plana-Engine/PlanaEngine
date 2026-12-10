add_library(plana_world STATIC
    src/ActiveCamera.cpp
    src/Components.cpp
    src/DebugDrawBuffer.cpp
    src/GameResource.cpp
    src/ParticleEffect.cpp
    src/ParticleSimulation.cpp
    src/Prefab.cpp
    src/PrefabAuthoring.cpp
    src/PrefabHotReload.cpp
    src/ProfileTuningStore.cpp
    src/SceneEditSet.cpp
    src/SceneSerializer.cpp
    src/SystemScheduler.cpp
    src/TuningDomainRegistry.cpp
    src/EngineTuningStore.cpp
    src/TransformSync.cpp
    src/World.cpp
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
