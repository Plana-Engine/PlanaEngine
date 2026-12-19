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
    bool Once = false;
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
    bool Once = false;
    bool Repeat = false;
    u32 RequestedBursts = 0;
    f32 PlayedSec = 0.0f;
    bool Despawn = false;
};

// Seed of one emitter's spawns this frame, from the entity's uuid, the emitter's name and how many it spawned before:
// an effect played again (saved file, reloaded scene) spawns the same particles.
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
    // Takes the effect file's current description; true when the file changed since the instance read it and the
    // instance started again.
    [[nodiscard]] bool RefreshInstance(ParticleEffectInstance& Instance);

    ParticleEffectLibrary Effects;
    u64 RenderKeyTotal = 0;
    std::set<std::string, std::less<>> OverfullEffects;
};

}  // namespace plana::particles
