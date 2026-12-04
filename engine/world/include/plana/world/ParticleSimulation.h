#pragma once

#include <map>
#include <memory>
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/world/ParticleEffect.h"

namespace plana::world {

class World;

// One live particle, in world space, with the size and color drawn at its spawn (the over-life multipliers apply on
// top).
struct Particle {
    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    core::Vec3 VelocityMps{0.0f, 0.0f, 0.0f};
    f32 AgeSec = 0.0f;
    f32 LifetimeSec = 1.0f;
    f32 SizeM = 0.1f;
    core::Vec4 Color{1.0f, 1.0f, 1.0f, 1.0f};
};

// The particles of one emitter of one effect instance.
struct ParticleEmitterPool {
    std::vector<Particle> Particles;
    // Fraction of a particle carried to the next step by continuous emission.
    f32 SpawnCarry = 0.0f;
    // Particles ever spawned by this pool (a key of the random stream, so every spawn draws new values).
    u64 SpawnedTotal = 0;
};

// One playing effect: on an entity (ParticleEffectComponent) or played once at a place (GameParticles::Play).
struct ParticleEffectInstance {
    // The entity's Uuid, or a generated one for a played effect.
    core::Uuid Id{};
    std::string EffectPath;
    // The loaded file the emitters were resolved from (a hot reload swaps it).
    std::shared_ptr<const ParticleEffectDescription> Source;
    std::vector<ParticleParameterOverride> Overrides;
    // Emitters with the parameters applied, one pool each.
    std::vector<ParticleEmitterDescription> Emitters;
    std::vector<ParticleEmitterPool> Pools;
    // Where emission happens and the effect's +Z (an entity instance follows its entity every step).
    core::WorldPosition64 Origin{0.0, 0.0, 0.0};
    core::Vec3 Axis{0.0f, 0.0f, 1.0f};
    f32 AgeSec = 0.0f;
    bool OnEntity = false;
    // The entity (or its ParticleEffect component) is gone: the instance only lets its particles finish.
    bool Detached = false;

    [[nodiscard]] usize GetLiveParticleCount() const noexcept;
};

// An effect played once by game code: bursts at Position along Direction, then emits continuously for each emitter's
// DurationSec.
struct ParticlePlayRequest {
    std::string EffectPath;
    core::WorldPosition64 Position{0.0, 0.0, 0.0};
    // Zero = world +Z.
    core::Vec3 Direction{0.0f, 0.0f, 0.0f};
    std::vector<ParticleParameterOverride> Parameters;
};

// Simulates every particle effect (particles are not entities): effects on entities with a ParticleEffectComponent
// and effects game code plays at a place. Stepped by the "world.particles" fixed-tick system; the render extraction
// reads the instances. Particles are visual only: nothing in gameplay, physics or the network reads them, so the
// instances are a cache outside the simulation state (dropping them only removes particles on screen; AGENTS.md rule
// `ecs-state-placement`). Spawning is deterministic: the random stream depends only on the world seed, the tick, the
// instance, the emitter and its spawn count.
class ParticleSimulation {
public:
    [[nodiscard]] ParticleEffectLibrary& GetEffects() noexcept {
        return Effects;
    }
    [[nodiscard]] const ParticleEffectLibrary& GetEffects() const noexcept {
        return Effects;
    }

    // Queues a burst of every emitter of the effect on this entity for the next Step. Unknown entities are dropped.
    void RequestBurst(const core::Uuid& EffectEntity);
    // Queues a played effect for the next Step. Missing or invalid files are logged and dropped there.
    void RequestPlay(ParticlePlayRequest Request);

    // Ages and moves every particle by DeltaSec, removes dead ones, emits continuous and requested particles, picks up
    // reloaded effect files, detaches instances whose entity is gone and writes each component's LiveParticles.
    // DeltaSec <= 0 (paused) changes nothing and keeps the requests for the next step.
    void Step(World& TargetWorld, f32 DeltaSec, u64 SimTick);

    // Drops every particle and request (scene load). Loaded effect files stay.
    void Clear();

    [[nodiscard]] const std::map<core::Uuid, ParticleEffectInstance>& GetEntityInstances() const noexcept {
        return EntityInstances;
    }
    [[nodiscard]] const std::vector<ParticleEffectInstance>& GetPlayedInstances() const noexcept {
        return PlayedInstances;
    }
    [[nodiscard]] usize GetLiveParticleCount() const noexcept;
    [[nodiscard]] nlohmann::json Inspect() const;

private:
    ParticleEffectLibrary Effects;
    std::map<core::Uuid, ParticleEffectInstance> EntityInstances;
    std::vector<ParticleEffectInstance> PlayedInstances;
    std::vector<core::Uuid> PendingBursts;
    std::vector<ParticlePlayRequest> PendingPlays;
    u64 PlayedTotal = 0;
};

// Linear RGBA color and diameter of a particle of Emitter at its current age (spawn values times the over-life
// multipliers).
[[nodiscard]] core::Vec4 EvaluateParticleColor(
    const ParticleEmitterDescription& Emitter,
    const Particle& Value
) noexcept;
[[nodiscard]] f32 EvaluateParticleSizeM(const ParticleEmitterDescription& Emitter, const Particle& Value) noexcept;

}  // namespace plana::world
