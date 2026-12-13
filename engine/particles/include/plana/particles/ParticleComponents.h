#pragma once

#include <map>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/particles/ParticleEffect.h"
#include "plana/world/EntityRef.h"

// The particles' data: the component and request game code uses, and the instances drawn this frame
// (ParticleInstances), which the particles systems write and render extraction reads. The systems that change them are
// in ParticleSimulation.h.

namespace plana::particles {

// Defined in engine/particles/src only.
struct ParticlesWriteKey;

// A particle effect file (`.particle.json`, ParticleEffectDescription) played on the entity: it emits along the
// entity's forward (core::Axis::Forward), continuously while enabled and in bursts that game code requests
// (ParticleBurstRequest). An effect that plays once at a place (an impact) is an entity spawned with Once set.
// Particles are not entities: the GPU simulates them (ParticleSimulation only decides when they start), they are visual
// only (never read by gameplay, physics or the network) and keep flying in world space after they leave the entity,
// also when it is destroyed.
struct ParticleEffectComponent {
    bool Enabled = true;
    // Content path of the effect file (`game://particles/muzzle_flash.particle.json`).
    core::ParticleEffectPath EffectPath;
    // Plays the effect once from the tick it starts: one burst of every emitter, continuous emission for each
    // emitter's duration_sec, then particles.step despawns the entity (its particles still finish).
    bool Once = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Fixed-tick time a Once effect has played (runtime only, never saved): particles.step is its only writer (AGENTS.md
// rule `write-owner`) and despawns the entity when it reaches the end of the effect's emission.
struct ParticleEffectRuntimeComponent {
    using WriteKey = ParticlesWriteKey;
    using RuntimeOf = ParticleEffectComponent;

    f32 PlayedSec = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Spawning of one emitter of one effect instance. The particles themselves live on the GPU (the renderer keeps
// MaxParticles slots per RenderKey); this side only decides how many start each render frame.
struct ParticleEmitterState {
    // Names the emitter's particle slots in the renderer; a new key starts with no particles.
    u64 RenderKey = 0;
    // Fraction of a particle carried to the next frame by continuous emission.
    f32 SpawnCarry = 0.0f;
    // Emitting time left until the next repeated burst (ParticleEmitterDescription::BurstIntervalSec); 0 = at the
    // next emitting frame.
    f32 NextBurstInSec = 0.0f;
    // Particles ever spawned by this emitter (a key of the random stream, so every spawn draws new values).
    u64 SpawnedTotal = 0;
    // Particles started this render frame (AdvanceFrame).
    u32 FrameSpawnCount = 0;
    // Live particles the renderer last counted (two or three frames old; 0 without graphics).
    u32 LiveParticles = 0;
};

// The playing effect of one entity's ParticleEffectComponent.
struct ParticleEffectInstance {
    // The entity's Uuid.
    core::Uuid Id{};
    core::ParticleEffectPath EffectPath;
    // The loaded file the emitters come from (a hot reload swaps it).
    std::shared_ptr<const ParticleEffectDescription> Source;
    // The file's emitters, one state each.
    std::vector<ParticleEmitterDescription> Emitters;
    std::vector<ParticleEmitterState> States;
    // Where emission happens and the effect's forward (it follows its entity every tick).
    core::WorldPosition64 Origin{0.0, 0.0, 0.0};
    core::Vec3 Axis = core::Axis::Forward;
    // Game time since the instance started, and since it was detached.
    f32 AgeSec = 0.0f;
    f32 DetachedAgeSec = 0.0f;
    // Bursts of every emitter waiting for the next frame with time passing.
    u32 PendingBursts = 0;
    // The component's Enabled and Once.
    bool Enabled = true;
    bool Once = false;
    // The entity (or its ParticleEffect component) is gone: the instance only lets its particles finish.
    bool Detached = false;

    [[nodiscard]] usize GetLiveParticleCount() const noexcept;
    [[nodiscard]] u64 GetSpawnedTotal() const noexcept;
};

// Request (World::SendRequest): one burst of every emitter of the ParticleEffect on Effect, at the entity along its
// forward (a muzzle flash on the gun). Dropped when the entity is gone or its effect is disabled.
struct ParticleBurstRequest {
    world::EntityRef Effect{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// Live particle count the renderer read back for one emitter (ParticleEmitterState::RenderKey).
struct ParticleLiveCount {
    u64 RenderKey = 0;
    u32 LiveParticles = 0;
};

// Every playing effect and the rendered frame they were advanced for: a World resource only the particles systems
// write (particles.step, particles.frame) and render extraction reads. Visual only and outside the simulation state
// (ParticleSimulation.h); scene loads reset it.
struct ParticleInstances {
    static constexpr std::string_view ResourceName = "ParticleInstances";
    // Only the particles systems write it (AGENTS.md rule `write-owner`).
    using WriteKey = ParticlesWriteKey;

    // Effects on entities, by the entity's Uuid.
    std::map<core::Uuid, ParticleEffectInstance> EntityInstances;
    // Game time of the last rendered frame and how many have run (the renderer simulates each frame once).
    f32 FrameDeltaSec = 0.0f;
    u64 FrameSerial = 0;

    [[nodiscard]] usize GetLiveParticleCount() const noexcept;
};

// Seed of the random stream of the particles an emitter starts this frame (the GPU draws particle i of the frame from
// this seed and i).
[[nodiscard]] u32 MakeParticleSpawnSeed(const ParticleEmitterState& State) noexcept;

}  // namespace plana::particles
