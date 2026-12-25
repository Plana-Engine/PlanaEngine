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
#include "plana/core/Result.h"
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
    bool Emitting = true;
    core::ParticlePlayback Playback = core::ParticlePlayback::Continuous;
    bool Detached = false;

    [[nodiscard]] usize GetLiveParticleCount() const noexcept;
    [[nodiscard]] u64 GetSpawnedTotal() const noexcept;
    [[nodiscard]] f32 GetLongestLifetimeSec() const noexcept;
};

struct ParticleLiveCount {
    u64 RenderKey = 0;
    u32 LiveParticles = 0;
};

struct ParticleSpawn {
    u64 RenderKey = 0;
    u32 Count = 0;
    u32 Seed = 0;
    core::WorldPosition64 Origin{0.0, 0.0, 0.0};
    core::Vec3 Axis = core::Axis::Forward;
};

struct ParticleStep {
    f32 DeltaSec = 0.0f;
    std::vector<ParticleSpawn> Spawns;
};

struct ParticleInstances {
    static constexpr std::string_view ResourceName = "ParticleInstances";
    using WriteKey = render_extract::RenderExtractWriteKey;

    std::map<core::Uuid, ParticleEffectInstance> EntityInstances;
    // Every step of the frame being built, oldest first. A replay that catches up runs many ticks per drawn frame.
    std::vector<ParticleStep> FrameSteps;
    u64 Frame = 0;

    [[nodiscard]] usize GetLiveParticleCount() const noexcept;
    [[nodiscard]] f32 GetLongestLifetimeSec() const noexcept;
};

struct ParticleSourceState {
    core::Uuid Id{};
    core::ParticleEffectPath EffectPath;
    core::WorldPosition64 Origin{0.0, 0.0, 0.0};
    core::Vec3 Axis = core::Axis::Forward;
    bool Emitting = true;
    core::ParticlePlayback Playback = core::ParticlePlayback::Continuous;
    u32 RequestedBursts = 0;
    f32 PlayedSec = 0.0f;
    bool Despawn = false;
};

[[nodiscard]] u32 MakeParticleSpawnSeed(const ParticleEffectInstance& Instance, usize EmitterIndex) noexcept;

class ParticleSimulation {
public:
    static constexpr std::string_view ServiceName = "ParticleSimulation";
    static constexpr bool OutsideSimulation = true;

    [[nodiscard]] ParticleEffectLibrary& GetEffects() noexcept {
        return Effects;
    }
    [[nodiscard]] const ParticleEffectLibrary& GetEffects() const noexcept {
        return Effects;
    }

    void Step(ParticleInstances& Instances, std::span<ParticleSourceState> Sources, f32 TickSec, bool Paused);

    // Changes an effect while it plays: running instances keep their particles as long as the emitters stay the same
    // ones, and start over otherwise. A changed file always starts over (GetEffects().FromJson).
    [[nodiscard]] core::Result<void> EditEffect(
        ParticleInstances& Instances,
        std::string_view Path,
        const core::Json& Root
    );

    static void AdvanceFrame(ParticleInstances& Instances, f32 FrameDeltaSec, u64 Frame);

    static void SetLiveParticleCounts(ParticleInstances& Instances, std::span<const ParticleLiveCount> Counts);

    static void Clear(ParticleInstances& Instances);

    // For instances put back from a snapshot: the particles on the GPU are from another moment, so none is kept.
    void DropDrawnParticles(ParticleInstances& Instances);

    [[nodiscard]] core::Json Inspect(const ParticleInstances& Instances) const;

private:
    void FollowSource(ParticleEffectInstance& Instance, ParticleSourceState& Source);
    [[nodiscard]] bool RefreshInstance(ParticleEffectInstance& Instance);

    ParticleEffectLibrary Effects;
    u64 RenderKeyTotal = 0;
    std::set<std::string, std::less<>> OverfullEffects;
};

}  // namespace plana::particles
