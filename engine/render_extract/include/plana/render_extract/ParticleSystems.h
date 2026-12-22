#pragma once

#include "plana/core/Result.h"
#include "plana/world/SystemSchedulerFwd.h"

namespace plana::particles {
class ParticleSimulation;
}  // namespace plana::particles

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::render_extract {

void StepWorldParticles(world::World& TargetWorld, particles::ParticleSimulation& Particles);

[[nodiscard]] core::Result<void> AddParticleSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    particles::ParticleSimulation& Particles
);

}  // namespace plana::render_extract
