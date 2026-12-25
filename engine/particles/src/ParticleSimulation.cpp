#include "plana/particles/ParticleSimulation.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <span>
#include <unordered_map>
#include <utility>

#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Random.h"
#include "plana/core/Uuid.h"

namespace plana::particles {

namespace {

void AddSpawn(ParticleEmitterState& State, u32 Count) {
    State.FrameSpawnCount += Count;
    State.SpawnedTotal += Count;
}

void EmitRepeatedBursts(const ParticleEmitterDescription& Emitter, ParticleEmitterState& State, f32 FrameDeltaSec) {
    if (State.NextBurstInSec <= 0.0f) {
        const f64 OverdueSec = -static_cast<f64>(State.NextBurstInSec);
        const f64 IntervalSec = static_cast<f64>(Emitter.Spawn.BurstIntervalSec);
        const f64 DueBursts = std::floor(OverdueSec / IntervalSec) + 1.0;
        const f64 DueParticles =
            std::min(DueBursts * static_cast<f64>(Emitter.Spawn.BurstCount), static_cast<f64>(Emitter.MaxParticles));
        AddSpawn(State, static_cast<u32>(DueParticles));
        State.NextBurstInSec = static_cast<f32>(IntervalSec - std::fmod(OverdueSec, IntervalSec));
    }
    State.NextBurstInSec -= FrameDeltaSec;
}

void EmitContinuous(ParticleEffectInstance& Instance, f32 FrameDeltaSec) {
    for (usize Index = 0; Index < Instance.Emitters.size(); ++Index) {
        const ParticleEmitterDescription& Emitter = Instance.Emitters[Index];
        ParticleEmitterState& State = Instance.States[Index];
        const f32 EmittedSec = Instance.AgeSec - Emitter.Spawn.DelaySec;
        const bool Emitting = Instance.Emitting && !Instance.Detached && EmittedSec >= 0.0f &&
            (Instance.Playback == core::ParticlePlayback::Continuous || EmittedSec < Emitter.Spawn.DurationSec);
        if (!Emitting) {
            State.SpawnCarry = 0.0f;
            State.NextBurstInSec = 0.0f;
            continue;
        }
        if (Emitter.Spawn.BurstIntervalSec > 0.0f) {
            EmitRepeatedBursts(Emitter, State, FrameDeltaSec);
        }
        if (!(Emitter.Spawn.RatePerSec > 0.0f)) {
            State.SpawnCarry = 0.0f;
            continue;
        }
        State.SpawnCarry += Emitter.Spawn.RatePerSec * FrameDeltaSec;
        const f32 Whole = std::floor(State.SpawnCarry);
        State.SpawnCarry -= Whole;
        AddSpawn(State, static_cast<u32>(std::min(Whole, static_cast<f32>(Emitter.MaxParticles))));
    }
}

void EmitBursts(ParticleEffectInstance& Instance, f32 FrameDeltaSec) {
    for (usize Index = 0; Index < Instance.Emitters.size(); ++Index) {
        const ParticleSpawnSettings& Spawn = Instance.Emitters[Index].Spawn;
        ParticleEmitterState& State = Instance.States[Index];
        State.DelayedBurstsSec.insert(State.DelayedBurstsSec.end(), Instance.PendingBursts, Spawn.DelaySec);
        const usize Due = std::erase_if(State.DelayedBurstsSec, [](f32 RemainingSec) {
            return RemainingSec <= 0.0f;
        });
        if (Due > 0u && Instance.Emitting) {
            AddSpawn(State, static_cast<u32>(Due) * Spawn.BurstCount);
            State.NextBurstInSec = Spawn.BurstIntervalSec;
        }
        for (f32& RemainingSec : State.DelayedBurstsSec) {
            RemainingSec -= FrameDeltaSec;
        }
    }
    Instance.PendingBursts = 0u;
}

[[nodiscard]] f32 GetOnceEmissionEndSec(const ParticleEffectInstance& Instance) noexcept {
    f32 EndSec = 0.0f;
    for (const ParticleEmitterDescription& Emitter : Instance.Emitters) {
        EndSec = std::max(
            EndSec,
            Emitter.Spawn.DelaySec + (Emitter.Spawn.SpawnsOverTime() ? Emitter.Spawn.DurationSec : 0.0f)
        );
    }
    return EndSec;
}

void RestartInstance(ParticleEffectInstance& Instance) {
    Instance.AgeSec = 0.0f;
    Instance.PendingBursts = Instance.Playback == core::ParticlePlayback::Continuous ? 0u : 1u;
    for (ParticleEmitterState& State : Instance.States) {
        State = ParticleEmitterState{.RenderKey = State.RenderKey};
    }
}

void AdvanceInstance(ParticleEffectInstance& Instance, f32 FrameDeltaSec) {
    for (ParticleEmitterState& State : Instance.States) {
        State.FrameSpawnCount = 0u;
    }
    if (!(FrameDeltaSec > 0.0f)) {
        return;
    }
    if (Instance.Source != nullptr) {
        EmitBursts(Instance, FrameDeltaSec);
        EmitContinuous(Instance, FrameDeltaSec);
    }
    for (ParticleEmitterState& State : Instance.States) {
        State.SinceSpawnSec = State.FrameSpawnCount > 0u ? 0.0f : State.SinceSpawnSec + FrameDeltaSec;
    }
    Instance.AgeSec += FrameDeltaSec;
    if (Instance.Detached) {
        Instance.DetachedAgeSec += FrameDeltaSec;
    }
}

void AppendSpawns(const ParticleEffectInstance& Instance, std::vector<ParticleSpawn>& OutSpawns) {
    for (usize Index = 0; Index < Instance.States.size(); ++Index) {
        const ParticleEmitterState& State = Instance.States[Index];
        if (State.FrameSpawnCount == 0u) {
            continue;
        }
        OutSpawns.push_back(
            ParticleSpawn{
                .RenderKey = State.RenderKey,
                .Count = State.FrameSpawnCount,
                .Seed = MakeParticleSpawnSeed(Instance, Index),
                .Origin = Instance.Origin,
                .Axis = Instance.Axis,
            }
        );
    }
}

[[nodiscard]] core::Json InspectInstance(const ParticleEffectInstance& Instance) {
    core::Json Emitters = core::Json::MakeArray();
    for (usize Index = 0; Index < Instance.Emitters.size(); ++Index) {
        Emitters.PushBack({
            {"name", Instance.Emitters[Index].Name},
            {"live_particles", Instance.States[Index].LiveParticles},
            {"spawned_total", Instance.States[Index].SpawnedTotal},
        });
    }
    return core::Json{
        {"entity_uuid", Instance.Id.ToString()},
        {"effect_path", Instance.EffectPath.GetPath()},
        {"detached", Instance.Detached},
        {"live_particles", Instance.GetLiveParticleCount()},
        {"spawned_total", Instance.GetSpawnedTotal()},
        {"age_sec", Instance.AgeSec},
        {"emitters", std::move(Emitters)},
    };
}

// Whether the emitters keep their particle slots on the GPU, so an edit does not have to start them over.
[[nodiscard]] bool HasSameEmitters(
    const std::vector<ParticleEmitterDescription>& Left,
    const std::vector<ParticleEmitterDescription>& Right
) {
    return std::ranges::equal(
        Left,
        Right,
        [](const ParticleEmitterDescription& Old, const ParticleEmitterDescription& New) {
            return Old.Name == New.Name && Old.MaxParticles == New.MaxParticles && Old.Render.Type == New.Render.Type;
        }
    );
}

// A Once or Repeat effect that is still going.
struct PlayingOnce {
    ParticleSourceState* Source = nullptr;
    f32 PlayedSec = 0.0f;
};

}  // namespace

f32 ParticleEffectInstance::GetLongestLifetimeSec() const noexcept {
    f32 Longest = 0.0f;
    for (const ParticleEmitterDescription& Emitter : Emitters) {
        Longest = std::max({Longest, Emitter.Lifetime.Sec.Min, Emitter.Lifetime.Sec.Max});
    }
    return Longest;
}

usize ParticleEffectInstance::GetLiveParticleCount() const noexcept {
    usize Count = 0;
    for (const ParticleEmitterState& State : States) {
        Count += State.LiveParticles;
    }
    return Count;
}

u64 ParticleEffectInstance::GetSpawnedTotal() const noexcept {
    u64 Total = 0;
    for (const ParticleEmitterState& State : States) {
        Total += State.SpawnedTotal;
    }
    return Total;
}

bool ParticleSimulation::RefreshInstance(ParticleEffectInstance& Instance) {
    if (!Instance.EffectPath.IsSet()) {
        return false;
    }
    std::shared_ptr<const ParticleEffectDescription> Current = Effects.GetOrLoad(Instance.EffectPath.GetPath());
    if (Current == nullptr || Current == Instance.Source) {
        return false;
    }
    const bool Restarted = Instance.Source != nullptr;
    Instance.Emitters = Current->Emitters;
    Instance.States.assign(Instance.Emitters.size(), ParticleEmitterState{});
    for (ParticleEmitterState& State : Instance.States) {
        State.RenderKey = ++RenderKeyTotal;
    }
    Instance.Source = std::move(Current);
    if (Restarted) {
        RestartInstance(Instance);
    }
    return Restarted;
}

void ParticleSimulation::FollowSource(ParticleEffectInstance& Instance, ParticleSourceState& Source) {
    if (Instance.EffectPath != Source.EffectPath) {
        Instance = ParticleEffectInstance{
            .Id = Source.Id,
            .EffectPath = Source.EffectPath,
            .PendingBursts = Source.Playback == core::ParticlePlayback::Continuous ? 0u : 1u,
        };
        Source.PlayedSec = 0.0f;
    }
    Instance.Detached = false;
    Instance.DetachedAgeSec = 0.0f;
    Instance.Emitting = Source.Emitting;
    Instance.Playback = Source.Playback;
    Instance.Origin = Source.Origin;
    Instance.Axis = Source.Axis;
    if (RefreshInstance(Instance)) {
        Source.PlayedSec = 0.0f;
    }
    if (Source.Emitting && Instance.Source != nullptr) {
        Instance.PendingBursts += Source.RequestedBursts;
    }
}

void ParticleSimulation::Step(
    ParticleInstances& Instances,
    std::span<ParticleSourceState> Sources,
    f32 TickSec,
    bool Paused
) {
    for (auto& [Id, Instance] : Instances.EntityInstances) {
        Instance.Detached = true;
    }
    std::map<const ParticleEffectDescription*, std::vector<PlayingOnce>> Playing;
    for (ParticleSourceState& Source : Sources) {
        ParticleEffectInstance& Instance = Instances.EntityInstances[Source.Id];
        FollowSource(Instance, Source);
        if (Source.Playback == core::ParticlePlayback::Continuous || Paused) {
            continue;
        }
        const bool Repeats = Source.Playback == core::ParticlePlayback::Repeat;
        if (Repeats && (Instance.Source != nullptr) &&
            (Source.PlayedSec >= GetOnceEmissionEndSec(Instance) + Instance.GetLongestLifetimeSec())) {
            RestartInstance(Instance);
            Source.PlayedSec = 0.0f;
        }
        if ((Instance.Source == nullptr) || (!Repeats && (Source.PlayedSec >= GetOnceEmissionEndSec(Instance)))) {
            Source.Despawn = true;
        } else {
            Playing[Instance.Source.get()].push_back({.Source = &Source, .PlayedSec = Source.PlayedSec});
        }
        Source.PlayedSec += TickSec;
    }
    for (auto& [Effect, Entries] : Playing) {
        if (Entries.size() <= Effect->MaxInstances) {
            continue;
        }
        std::ranges::sort(Entries, [](const PlayingOnce& Left, const PlayingOnce& Right) {
            return Left.PlayedSec != Right.PlayedSec ? Left.PlayedSec > Right.PlayedSec
                                                     : Left.Source->Id < Right.Source->Id;
        });
        for (const PlayingOnce& Oldest : std::span(Entries).first(Entries.size() - Effect->MaxInstances)) {
            Oldest.Source->Despawn = true;
        }
        if (OverfullEffects.insert(Effect->Path).second) {
            PLANA_LOG_WARN(
                "{}: more than max_instances {} Once or Repeat effects at a time; the oldest end early",
                Effect->Path,
                Effect->MaxInstances
            );
        }
    }
}

core::Result<void> ParticleSimulation::EditEffect(
    ParticleInstances& Instances,
    std::string_view Path,
    const core::Json& Root
) {
    if (core::Result<void> Edited = Effects.FromJson(Path, Root); !Edited) {
        return Edited;
    }
    const std::shared_ptr<const ParticleEffectDescription> Current = Effects.Find(Path);
    for (auto& [Id, Instance] : Instances.EntityInstances) {
        if (Instance.EffectPath.GetPath() == Path && Instance.Source != nullptr &&
            HasSameEmitters(Instance.Emitters, Current->Emitters)) {
            Instance.Emitters = Current->Emitters;
            Instance.Source = Current;
        }
    }
    return {};
}

void ParticleSimulation::AdvanceFrame(ParticleInstances& Instances, f32 FrameDeltaSec, u64 Frame) {
    if (Instances.Frame != Frame) {
        Instances.Frame = Frame;
        Instances.FrameSteps.clear();
    }
    ParticleStep& Step = Instances.FrameSteps.emplace_back(ParticleStep{.DeltaSec = std::max(FrameDeltaSec, 0.0f)});
    for (auto& [Id, Instance] : Instances.EntityInstances) {
        AdvanceInstance(Instance, Step.DeltaSec);
        AppendSpawns(Instance, Step.Spawns);
    }

    std::erase_if(Instances.EntityInstances, [](const std::pair<const core::Uuid, ParticleEffectInstance>& Entry) {
        const ParticleEffectInstance& Instance = Entry.second;
        return Instance.Detached && Instance.DetachedAgeSec >= Instance.GetLongestLifetimeSec();
    });
}

void ParticleSimulation::SetLiveParticleCounts(
    ParticleInstances& Instances,
    std::span<const ParticleLiveCount> Counts
) {
    std::unordered_map<u64, u32> ByKey;
    ByKey.reserve(Counts.size());
    for (const ParticleLiveCount& Count : Counts) {
        ByKey[Count.RenderKey] = Count.LiveParticles;
    }
    for (auto& [Id, Instance] : Instances.EntityInstances) {
        for (ParticleEmitterState& State : Instance.States) {
            const auto Found = ByKey.find(State.RenderKey);
            State.LiveParticles = (Found != ByKey.end()) ? Found->second : 0u;
        }
    }
}

void ParticleSimulation::Clear(ParticleInstances& Instances) {
    Instances.EntityInstances.clear();
    Instances.FrameSteps.clear();
}

void ParticleSimulation::DropDrawnParticles(ParticleInstances& Instances) {
    for (auto& [Id, Instance] : Instances.EntityInstances) {
        for (ParticleEmitterState& State : Instance.States) {
            State.RenderKey = ++RenderKeyTotal;
            State.LiveParticles = 0u;
        }
    }
    Instances.FrameSteps.clear();
}

usize ParticleInstances::GetLiveParticleCount() const noexcept {
    usize Count = 0;
    for (const auto& [Id, Instance] : EntityInstances) {
        Count += Instance.GetLiveParticleCount();
    }
    return Count;
}

f32 ParticleInstances::GetLongestLifetimeSec() const noexcept {
    f32 Longest = 0.0f;
    for (const auto& [Id, Instance] : EntityInstances) {
        Longest = std::max(Longest, Instance.GetLongestLifetimeSec());
    }
    return Longest;
}

core::Json ParticleSimulation::Inspect(const ParticleInstances& Instances) const {
    core::Json Playing = core::Json::MakeArray();
    for (const auto& [Id, Instance] : Instances.EntityInstances) {
        Playing.PushBack(InspectInstance(Instance));
    }
    f32 FrameDeltaSec = 0.0f;
    for (const ParticleStep& Step : Instances.FrameSteps) {
        FrameDeltaSec += Step.DeltaSec;
    }
    return core::Json{
        {"live_particles", Instances.GetLiveParticleCount()},
        {"frame_delta_sec", FrameDeltaSec},
        {"instances", std::move(Playing)},
        {"effects", Effects.Inspect()},
    };
}

u32 MakeParticleSpawnSeed(const ParticleEffectInstance& Instance, usize EmitterIndex) noexcept {
    core::RandomStream Random = core::RandomStream::FromKeys({
        Instance.Id.High,
        Instance.Id.Low,
        core::HashString64(Instance.Emitters[EmitterIndex].Name),
        Instance.States[EmitterIndex].SpawnedTotal,
    });
    return static_cast<u32>(Random.NextU64() >> 32U);
}

}  // namespace plana::particles
