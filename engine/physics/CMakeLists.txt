add_compile_definitions(PLANA_LOG_CATEGORY=Physics)
add_library(plana_physics STATIC
    src/CharacterPhysics.cpp
    src/ClothSolver.cpp
    src/JoltJobSystemAdapter.cpp
    src/PhysicsBodySync.cpp
    src/PhysicsComponents.cpp
    src/PhysicsDebugDraw.cpp
    src/PhysicsQueries.cpp
    src/PhysicsRequests.cpp
    src/PhysicsSnapshot.cpp
    src/PhysicsSystems.cpp
    src/PhysicsWorld.cpp
    src/RagdollPhysics.cpp
    src/SurfaceType.cpp
)
add_library(plana::physics ALIAS plana_physics)
plana_optimize_in_debug(plana_physics)

target_include_directories(plana_physics
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_physics
    PUBLIC
        plana::core
        plana::asset
        plana::world
    PRIVATE
        plana::compiler_options
        plana::platform
        Jolt::Jolt
)
