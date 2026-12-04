#pragma once

#include <map>
#include <nlohmann/json_fwd.hpp>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/Components.h"

namespace plana::world {

class World;

// One live particle, in world space.
struct Particle {
    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    core::Vec3 VelocityMps{0.0f, 0.0f, 0.0f};
    f32 AgeSec = 0.0f;
    f32 LifetimeSec = 1.0f;
};

// The particles of one emitter entity and the emitter settings they were last simulated with.
struct ParticlePool {
    core::Uuid Emitter{};
    ParticleEmitterComponent Settings{};
    std::vector<Particle> Particles;
    // Fraction of a particle carried to the next tick by continuous emission.
    f32 SpawnCarry = 0.0f;
    // Particles ever spawned by this pool (a key of the random stream, so every spawn draws new values).
    u64 SpawnedTotal = 0;
    // The emitter entity (or its ParticleEmitter component) is gone: the pool only lets its particles finish.
    bool Detached = false;
};

// A burst requested by game code for the next particle step (gameplay::GameParticles).
struct ParticleBurstRequest {
    core::Uuid Emitter{};
    // Zero = the emitter's BurstCount.
    u32 Count = 0;
    // False: at the emitter entity along its local +Z. True: at Position along Direction (zero = the entity's +Z).
    bool HasPlacement = false;
    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    core::Vec3 Direction{0.0f, 0.0f, 0.0f};
};

// Simulates the particles of every ParticleEmitterComponent in pools keyed by the emitter's Uuid (particles are not
// entities). Stepped by the "world.particles" fixed-tick system; the render extraction reads the pools. Particles are
// visual only: nothing in gameplay, physics or the network reads them, so the pools are a cache outside the
// simulation state (dropping them only removes particles on screen; AGENTS.md rule `ecs-state-placement`).
// Spawning is deterministic: the random stream depends only on the world seed, the tick, the emitter and its spawn
// count, so a replay draws the same particles.
class ParticleSimulation {
public:
    // Queues a burst for the next Step. Unknown emitters are dropped there.
    void RequestBurst(const ParticleBurstRequest& Request);

    // Ages and moves every particle by DeltaSec, removes dead ones, emits continuous and requested particles, detaches
    // pools whose emitter is gone and writes each emitter's LiveParticles. DeltaSec <= 0 (paused) changes nothing and
    // keeps the requests for the next step.
    void Step(World& TargetWorld, f32 DeltaSec, u64 SimTick);

    // Drops every particle and request (scene load).
    void Clear();

    [[nodiscard]] const std::map<core::Uuid, ParticlePool>& GetPools() const noexcept {
        return Pools;
    }
    [[nodiscard]] usize GetLiveParticleCount() const noexcept;
    [[nodiscard]] nlohmann::json Inspect() const;

private:
    std::map<core::Uuid, ParticlePool> Pools;
    std::vector<ParticleBurstRequest> PendingBursts;
};

// Linear RGBA color and diameter of a particle at its current age (linear between the emitter's start and end values).
[[nodiscard]] core::Vec4 EvaluateParticleColor(
    const ParticleEmitterComponent& Settings,
    const Particle& Value
) noexcept;
[[nodiscard]] f32 EvaluateParticleSizeM(const ParticleEmitterComponent& Settings, const Particle& Value) noexcept;

}  // namespace plana::world
