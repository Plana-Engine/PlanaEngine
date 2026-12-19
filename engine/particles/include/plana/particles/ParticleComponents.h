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

namespace plana::particles {

struct ParticlesWriteKey;

struct ParticleEffectComponent {
    bool Enabled = true;
    core::ParticleEffectPath EffectPath;
    bool Once = false;
    bool Repeat = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ParticleEffectRuntimeComponent {
    using WriteKey = ParticlesWriteKey;
    using RuntimeOf = ParticleEffectComponent;

    f32 PlayedSec = 0.0f;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ParticleEmitterState {
    u64 RenderKey = 0;
    f32 SpawnCarry = 0.0f;
    f32 NextBurstInSec = 0.0f;
    u64 SpawnedTotal = 0;
    u32 FrameSpawnCount = 0;
    u32 LiveParticles = 0;
};

struct ParticleEffectInstance {
    core::Uuid Id{};
    core::ParticleEffectPath EffectPath;
    std::shared_ptr<const ParticleEffectDescription> Source;
    std::vector<ParticleEmitterDescription> Emitters;
    std::vector<ParticleEmitterState> States;
    core::WorldPosition64 Origin{0.0, 0.0, 0.0};
    core::Vec3 Axis = core::Axis::Forward;
    f32 AgeSec = 0.0f;
    f32 DetachedAgeSec = 0.0f;
    u32 PendingBursts = 0;
    bool Enabled = true;
    bool Once = false;
    bool Detached = false;

    [[nodiscard]] usize GetLiveParticleCount() const noexcept;
    [[nodiscard]] u64 GetSpawnedTotal() const noexcept;
};

struct ParticleBurstRequest {
    world::EntityRef Effect{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct ParticleLiveCount {
    u64 RenderKey = 0;
    u32 LiveParticles = 0;
};

struct ParticleInstances {
    static constexpr std::string_view ResourceName = "ParticleInstances";
    using WriteKey = ParticlesWriteKey;

    std::map<core::Uuid, ParticleEffectInstance> EntityInstances;
    f32 FrameDeltaSec = 0.0f;
    u64 FrameSerial = 0;

    [[nodiscard]] usize GetLiveParticleCount() const noexcept;
};

// Seed of one emitter's spawns this frame, from the entity's uuid, the emitter's name and how many it spawned before:
// an effect played again (saved file, reloaded scene) spawns the same particles.
[[nodiscard]] u32 MakeParticleSpawnSeed(const ParticleEffectInstance& Instance, usize EmitterIndex) noexcept;

}  // namespace plana::particles
