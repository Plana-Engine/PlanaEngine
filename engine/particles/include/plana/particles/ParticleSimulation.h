#pragma once

#include <map>
#include <memory>
#include <set>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/ParticlePlayback.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/particles/ParticleEffect.h"

namespace plana::render_extract {
struct RenderExtractWriteKey;
}  // namespace plana::render_extract

namespace plana::particles {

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
    core::ParticlePlayback Playback = core::ParticlePlayback::Continuous;
    bool Detached = false;

    [[nodiscard]] usize GetLiveParticleCount() const noexcept;
    [[nodiscard]] u64 GetSpawnedTotal() const noexcept;
};

struct ParticleLiveCount {
    u64 RenderKey = 0;
    u32 LiveParticles = 0;
};

struct ParticleInstances {
    static constexpr std::string_view ResourceName = "ParticleInstances";
    using WriteKey = render_extract::RenderExtractWriteKey;

    std::map<core::Uuid, ParticleEffectInstance> EntityInstances;
    f32 FrameDeltaSec = 0.0f;
    u64 FrameSerial = 0;

    [[nodiscard]] usize GetLiveParticleCount() const noexcept;
};

struct ParticleSourceState {
    core::Uuid Id{};
    core::ParticleEffectPath EffectPath;
    core::WorldPosition64 Origin{0.0, 0.0, 0.0};
    core::Vec3 Axis = core::Axis::Forward;
    bool Enabled = true;
    core::ParticlePlayback Playback = core::ParticlePlayback::Continuous;
    u32 RequestedBursts = 0;
    f32 PlayedSec = 0.0f;
    bool Despawn = false;
};

[[nodiscard]] u32 MakeParticleSpawnSeed(const ParticleEffectInstance& Instance, usize EmitterIndex) noexcept;

class ParticleSimulation {
public:
    static constexpr std::string_view ServiceName = "ParticleSimulation";

    [[nodiscard]] ParticleEffectLibrary& GetEffects() noexcept {
        return Effects;
    }
    [[nodiscard]] const ParticleEffectLibrary& GetEffects() const noexcept {
        return Effects;
    }

    void Step(ParticleInstances& Instances, std::span<ParticleSourceState> Sources, f32 TickSec, bool Paused);

    static void AdvanceFrame(ParticleInstances& Instances, f32 FrameDeltaSec);

    static void SetLiveParticleCounts(ParticleInstances& Instances, std::span<const ParticleLiveCount> Counts);

    static void Clear(ParticleInstances& Instances);

    [[nodiscard]] core::Json Inspect(const ParticleInstances& Instances) const;

private:
    [[nodiscard]] bool RefreshInstance(ParticleEffectInstance& Instance);

    ParticleEffectLibrary Effects;
    u64 RenderKeyTotal = 0;
    std::set<std::string, std::less<>> OverfullEffects;
};

}  // namespace plana::particles
