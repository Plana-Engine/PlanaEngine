add_library(plana_particles STATIC
    src/ParticleEffect.cpp
    src/ParticleSimulation.cpp
)
add_library(plana::particles ALIAS plana_particles)
# Emitter spawning runs per rendered frame over every live instance.
plana_optimize_in_debug(plana_particles)

target_include_directories(plana_particles
    PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
)

target_link_libraries(plana_particles
    PUBLIC
        plana::core
        plana::platform
        plana::world
    PRIVATE
        plana::compiler_options
)
