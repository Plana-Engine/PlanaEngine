#include "plana/particles/ParticleSimulation.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <unordered_map>
#include <utility>

#include "ParticlesWriteKey.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Random.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::particles {

const core::TypeDescriptor& ParticleEffectComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<ParticleEffectComponent>(
            "ParticleEffect",
            "Particle effect file played along the entity's forward (local -Z): continuous emission while enabled and "
            "bursts requested by game code. Particles are visual only and are not entities"
        )
            .Requires<world::TransformComponent>()
            .Field("Enabled", &ParticleEffectComponent::Enabled, core::FieldFlags::None, "Effect is emitting")
            .Field(
                "EffectPath",
                &ParticleEffectComponent::EffectPath,
                core::FieldFlags::None,
                "Content path of the .particle.json effect file"
            )
            .Field(
                "Once",
                &ParticleEffectComponent::Once,
                core::FieldFlags::None,
                "Plays the effect once (a burst, then each emitter's duration) and despawns the entity"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& ParticleEffectRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<ParticleEffectRuntimeComponent>(
            "ParticleEffectRuntime",
            "Fixed-tick time a Once particle effect has played (written by particles.step)"
        )
            .Field(
                "PlayedSec",
                &ParticleEffectRuntimeComponent::PlayedSec,
                core::FieldFlags::Transient | core::FieldFlags::ReadOnly,
                "Seconds the Once effect has played"
            )
            .Build();
    return Description;
}

void ParticleSimulation::RegisterComponents(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<ParticleEffectComponent>();
    TargetWorld.RegisterComponent<ParticleEffectRuntimeComponent>();
    TargetWorld.RegisterRequest<ParticleBurstRequest>();
}

const core::TypeDescriptor& ParticleBurstRequest::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<ParticleBurstRequest>(
            "ParticleBurstRequest",
            "One burst of every emitter of the ParticleEffect on an entity"
        )
            .Field("Effect", &ParticleBurstRequest::Effect, core::FieldFlags::None, "Entity with a ParticleEffect")
            .Build();
    return Description;
}

namespace {

// Adds Count particles to this frame's spawn of the emitter (the renderer replaces the oldest when the emitter is
// full).
void AddSpawn(ParticleEmitterState& State, u32 Count) {
    State.FrameSpawnCount += Count;
    State.SpawnedTotal += Count;
}

// Repeated bursts of one emitter over FrameDeltaSec. Every burst whose time has come starts now, counted at once
// rather than one interval at a time, so neither a tiny interval nor a long frame makes many steps; one frame never
// starts more particles than the emitter holds (the renderer would replace them before they are drawn).
void EmitRepeatedBursts(const ParticleEmitterDescription& Emitter, ParticleEmitterState& State, f32 FrameDeltaSec) {
    if (State.NextBurstInSec <= 0.0f) {
        const f64 OverdueSec = -static_cast<f64>(State.NextBurstInSec);
        const f64 IntervalSec = static_cast<f64>(Emitter.BurstIntervalSec);
        const f64 DueBursts = std::floor(OverdueSec / IntervalSec) + 1.0;
        const f64 DueParticles =
            std::min(DueBursts * static_cast<f64>(Emitter.BurstCount), static_cast<f64>(Emitter.MaxParticles));
        AddSpawn(State, static_cast<u32>(DueParticles));
        // The next burst after the last one due: in (0, interval].
        State.NextBurstInSec = static_cast<f32>(IntervalSec - std::fmod(OverdueSec, IntervalSec));
    }
    State.NextBurstInSec -= FrameDeltaSec;
}

// Continuous emission and repeated bursts of every emitter over FrameDeltaSec (a Once effect only inside each emitter's
// duration).
void EmitContinuous(ParticleEffectInstance& Instance, f32 FrameDeltaSec) {
    for (usize Index = 0; Index < Instance.Emitters.size(); ++Index) {
        const ParticleEmitterDescription& Emitter = Instance.Emitters[Index];
        ParticleEmitterState& State = Instance.States[Index];
        const bool Emitting =
            Instance.Enabled && !Instance.Detached && (!Instance.Once || (Instance.AgeSec < Emitter.DurationSec));
        if (!Emitting) {
            State.SpawnCarry = 0.0f;
            State.NextBurstInSec = 0.0f;
            continue;
        }
        if (Emitter.BurstIntervalSec > 0.0f) {
            EmitRepeatedBursts(Emitter, State, FrameDeltaSec);
        }
        if (!(Emitter.SpawnRatePerSec > 0.0f)) {
            State.SpawnCarry = 0.0f;
            continue;
        }
        State.SpawnCarry += Emitter.SpawnRatePerSec * FrameDeltaSec;
        const f32 Whole = std::floor(State.SpawnCarry);
        State.SpawnCarry -= Whole;
        AddSpawn(State, static_cast<u32>(std::min(Whole, static_cast<f32>(Emitter.MaxParticles))));
    }
}

// Pending bursts (a Once effect's start, ParticleBurstRequest); each one also restarts the emitter's burst interval.
void EmitBursts(ParticleEffectInstance& Instance) {
    for (; Instance.PendingBursts > 0u; --Instance.PendingBursts) {
        for (usize Index = 0; Index < Instance.Emitters.size(); ++Index) {
            AddSpawn(Instance.States[Index], Instance.Emitters[Index].BurstCount);
            Instance.States[Index].NextBurstInSec = Instance.Emitters[Index].BurstIntervalSec;
        }
    }
}

// Longest particle lifetime of any emitter: after this much time without spawning every particle has ended.
[[nodiscard]] f32 GetLongestLifetimeSec(const ParticleEffectInstance& Instance) noexcept {
    f32 Longest = 0.0f;
    for (const ParticleEmitterDescription& Emitter : Instance.Emitters) {
        Longest = std::max({Longest, Emitter.LifetimeSec.Min, Emitter.LifetimeSec.Max});
    }
    return Longest;
}

// When a Once effect's emission ends: its start burst only, or the longest duration of an emitter that emits over
// time. Its particles then finish on their own after the entity is despawned.
[[nodiscard]] f32 GetOnceEmissionEndSec(const ParticleEffectInstance& Instance) noexcept {
    f32 EndSec = 0.0f;
    for (const ParticleEmitterDescription& Emitter : Instance.Emitters) {
        if ((Emitter.SpawnRatePerSec > 0.0f) || (Emitter.BurstIntervalSec > 0.0f)) {
            EndSec = std::max(EndSec, Emitter.DurationSec);
        }
    }
    return EndSec;
}

void AdvanceInstance(ParticleEffectInstance& Instance, f32 FrameDeltaSec) {
    for (ParticleEmitterState& State : Instance.States) {
        State.FrameSpawnCount = 0u;
    }
    if (!(FrameDeltaSec > 0.0f)) {
        return;
    }
    if (Instance.Source != nullptr) {
        EmitBursts(Instance);
        EmitContinuous(Instance, FrameDeltaSec);
    }
    Instance.AgeSec += FrameDeltaSec;
    if (Instance.Detached) {
        Instance.DetachedAgeSec += FrameDeltaSec;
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

}  // namespace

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

// Picks up the instance's effect file when it is loaded or reloaded. Emitter states (and so the particles on the GPU)
// are kept when the emitter names are the same (a hot reload that changes values), otherwise the instance starts
// over.
void ParticleSimulation::RefreshInstance(ParticleEffectInstance& Instance) {
    if (!Instance.EffectPath.IsSet()) {
        return;
    }
    std::shared_ptr<const ParticleEffectDescription> Current = Effects.Get(Instance.EffectPath.GetPath());
    if (Current == nullptr || Current == Instance.Source) {
        return;
    }
    const bool SameEmitters = std::ranges::equal(
        Current->Emitters,
        Instance.Emitters,
        [](const ParticleEmitterDescription& Left, const ParticleEmitterDescription& Right) {
            return Left.Name == Right.Name;
        }
    );
    if (!SameEmitters) {
        Instance.States.assign(Current->Emitters.size(), ParticleEmitterState{});
        for (ParticleEmitterState& State : Instance.States) {
            State.RenderKey = ++RenderKeyTotal;
        }
    }
    Instance.Emitters = Current->Emitters;
    Instance.Source = std::move(Current);
}

void ParticleSimulation::Step(ParticleStepWorld TargetWorld) {
    ParticleInstances& Instances = TargetWorld.GetResource<ParticleInstances>();
    for (auto& [Id, Instance] : Instances.EntityInstances) {
        Instance.Detached = true;
    }
    const world::FixedTime& Time = TargetWorld.GetResource<world::FixedTime>();
    const f32 TickSec = static_cast<f32>(Time.DeltaSec);
    const std::vector<ParticleBurstRequest> Bursts = TargetWorld.TakeRequests<ParticleBurstRequest>();
    // Once effects still playing after this tick, per effect file, for max_instances.
    struct PlayingOnce {
        world::EntityId Entity;
        core::Uuid Id;
        f32 PlayedSec = 0.0f;
    };
    std::map<const ParticleEffectDescription*, std::vector<PlayingOnce>> Playing;
    TargetWorld.Each<world::GlobalTransformComponent, ParticleEffectComponent, ParticleEffectRuntimeComponent>(
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& Transform,
            const ParticleEffectComponent& Component,
            ParticleEffectRuntimeComponent& Runtime) {
            const core::Uuid Id = TargetWorld.GetUuid(Entity);
            ParticleEffectInstance& Instance = Instances.EntityInstances[Id];
            if (Instance.EffectPath != Component.EffectPath) {
                // A Once effect starts with one burst of every emitter.
                Instance = ParticleEffectInstance{
                    .Id = Id,
                    .EffectPath = Component.EffectPath,
                    .PendingBursts = Component.Once ? 1u : 0u,
                };
                Runtime.PlayedSec = 0.0f;
            }
            Instance.Detached = false;
            Instance.DetachedAgeSec = 0.0f;
            Instance.Enabled = Component.Enabled;
            Instance.Once = Component.Once;
            Instance.Origin = Transform.Position;
            Instance.Axis = Transform.GetForward();
            RefreshInstance(Instance);
            if (Component.Enabled && Instance.Source != nullptr) {
                // count_if, not count: MSVC's vectorized count rejects 16-byte values.
                Instance.PendingBursts +=
                    static_cast<u32>(std::ranges::count_if(Bursts, [&Id](const ParticleBurstRequest& Burst) {
                        return Burst.Effect.Id == Id;
                    }));
            }
            if (!Component.Once || Time.IsPaused()) {
                return;
            }
            // A Once effect whose file is missing or invalid (logged by the library) ends at once.
            if ((Instance.Source == nullptr) || (Runtime.PlayedSec >= GetOnceEmissionEndSec(Instance))) {
                TargetWorld.GetCommands().Despawn(Entity);
            } else {
                Playing[Instance.Source.get()].push_back({.Entity = Entity, .Id = Id, .PlayedSec = Runtime.PlayedSec});
            }
            Runtime.PlayedSec += TickSec;
        }
    );
    // Over max_instances, the oldest Once effects end (their particles finish).
    for (auto& [Effect, Entries] : Playing) {
        if (Entries.size() <= Effect->MaxInstances) {
            continue;
        }
        std::ranges::sort(Entries, [](const PlayingOnce& Left, const PlayingOnce& Right) {
            return Left.PlayedSec != Right.PlayedSec ? Left.PlayedSec > Right.PlayedSec : Left.Id < Right.Id;
        });
        for (usize Index = 0; Index < Entries.size() - Effect->MaxInstances; ++Index) {
            TargetWorld.GetCommands().Despawn(Entries[Index].Entity);
        }
        if (OverfullEffects.insert(Effect->Path).second) {
            PLANA_LOG_WARN(
                Particles,
                "{}: more than max_instances {} Once effects at a time; the oldest end early",
                Effect->Path,
                Effect->MaxInstances
            );
        }
    }
}

void ParticleSimulation::AdvanceFrame(ParticleInstances& Instances, f32 FrameDeltaSec) {
    Instances.FrameDeltaSec = std::max(FrameDeltaSec, 0.0f);
    ++Instances.FrameSerial;
    for (auto& [Id, Instance] : Instances.EntityInstances) {
        AdvanceInstance(Instance, Instances.FrameDeltaSec);
    }

    // Detached instances go once their last particle has ended (by time, so this works without graphics too).
    std::erase_if(Instances.EntityInstances, [](const std::pair<const core::Uuid, ParticleEffectInstance>& Entry) {
        const ParticleEffectInstance& Instance = Entry.second;
        return Instance.Detached && Instance.DetachedAgeSec >= GetLongestLifetimeSec(Instance);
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
    const auto Apply = [&ByKey](ParticleEffectInstance& Instance) {
        for (ParticleEmitterState& State : Instance.States) {
            const auto Found = ByKey.find(State.RenderKey);
            State.LiveParticles = (Found != ByKey.end()) ? Found->second : 0u;
        }
    };
    for (auto& [Id, Instance] : Instances.EntityInstances) {
        Apply(Instance);
    }
}

void ParticleSimulation::Clear(ParticleInstances& Instances) {
    Instances.EntityInstances.clear();
}

usize ParticleInstances::GetLiveParticleCount() const noexcept {
    usize Count = 0;
    for (const auto& [Id, Instance] : EntityInstances) {
        Count += Instance.GetLiveParticleCount();
    }
    return Count;
}

core::Json ParticleSimulation::Inspect(const ParticleInstances& Instances) const {
    core::Json Playing = core::Json::MakeArray();
    for (const auto& [Id, Instance] : Instances.EntityInstances) {
        Playing.PushBack(InspectInstance(Instance));
    }
    return core::Json{
        {"live_particles", Instances.GetLiveParticleCount()},
        {"frame_delta_sec", Instances.FrameDeltaSec},
        {"instances", std::move(Playing)},
        {"effects", Effects.Inspect()},
    };
}

u32 MakeParticleSpawnSeed(const ParticleEmitterState& State) noexcept {
    core::RandomStream Random = core::RandomStream::FromKeys({State.RenderKey, State.SpawnedTotal});
    return static_cast<u32>(Random.NextU64() >> 32U);
}

namespace {

using ParticlesSystemWorld = world::SystemWorld<
    world::Reads<world::FixedTime, world::GlobalTransformComponent, ParticleEffectComponent>,
    world::Writes<ParticleSimulation, ParticleInstances, ParticleEffectRuntimeComponent>,
    world::Sends<>,
    world::Takes<ParticleBurstRequest>>;

void StepParticles(ParticlesSystemWorld& World) {
    World.GetResource<ParticleSimulation>().Step(World);
}

using ParticleFrameSystemWorld = world::SystemWorld<world::Reads<world::FrameTime>, world::Writes<ParticleInstances>>;

// Particles are visual only (AGENTS.md rule `multiplayer-ready`): they advance per rendered frame in game time.
void AdvanceParticleFrame(ParticleFrameSystemWorld& World) {
    ParticleSimulation::AdvanceFrame(
        World.GetResource<ParticleInstances>(),
        static_cast<f32>(World.GetResource<world::FrameTime>().GameDeltaSec)
    );
}

}  // namespace

core::Result<void> AddParticleSystems(
    world::SystemScheduler& Systems,
    world::World& TargetWorld,
    ParticleSimulation& Particles
) {
    TargetWorld.SetService(Particles);
    TargetWorld.SetResource(ParticleInstances{});
    if (core::Result<void> Added = Systems.AddSystem(
            world::MakeSystem(
                {.Name = "particles.step", .Stage = world::SystemStage::Animation},
                &StepParticles,
                ParticlesWrite
            )
        );
        !Added) {
        return Added;
    }
    return Systems.AddSystem(
        world::MakeSystem(
            {.Name = "particles.frame", .Stage = world::SystemStage::FrameUpdate},
            &AdvanceParticleFrame,
            ParticlesWrite
        )
    );
}

}  // namespace plana::particles
