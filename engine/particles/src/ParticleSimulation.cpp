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
#include "plana/core/Uuid.h"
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
            .Field("Enabled", &ParticleEffectComponent::Enabled)
            .Describe("Effect is emitting")
            .Field("EffectPath", &ParticleEffectComponent::EffectPath)
            .Describe("Content path of the .particle.json effect file")
            .Field("Once", &ParticleEffectComponent::Once)
            .Describe("Plays the effect once (a burst, then each emitter's duration) and despawns the entity")
            .Field("Repeat", &ParticleEffectComponent::Repeat)
            .Describe(
                "With Once: plays the effect again, the same way, once its last particle has died, instead of "
                "despawning the entity (previews)"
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
            .MarkRuntimeOnly()
            .Field("PlayedSec", &ParticleEffectRuntimeComponent::PlayedSec)
            .Describe("Seconds the Once effect has played")
            .Build();
    return Description;
}

void ParticleSimulation::RegisterComponents(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<ParticleEffectComponent>();
    TargetWorld.RegisterComponent<ParticleEffectRuntimeComponent>();
    TargetWorld.RegisterRequest<ParticleBurstRequest>();
}

const core::TypeDescriptor& ParticleBurstRequest::DescribeType() {
    static const core::TypeDescriptor Description = core::TypeBuilder<ParticleBurstRequest>(
                                                        "ParticleBurstRequest",
                                                        "One burst of every emitter of the ParticleEffect on an entity"
    )
                                                        .Field("Effect", &ParticleBurstRequest::Effect)
                                                        .Describe("Entity with a ParticleEffect")
                                                        .Build();
    return Description;
}

namespace {

void AddSpawn(ParticleEmitterState& State, u32 Count) {
    State.FrameSpawnCount += Count;
    State.SpawnedTotal += Count;
}

void EmitRepeatedBursts(const ParticleEmitterDescription& Emitter, ParticleEmitterState& State, f32 FrameDeltaSec) {
    if (State.NextBurstInSec <= 0.0f) {
        const f64 OverdueSec = -static_cast<f64>(State.NextBurstInSec);
        const f64 IntervalSec = static_cast<f64>(Emitter.BurstIntervalSec);
        const f64 DueBursts = std::floor(OverdueSec / IntervalSec) + 1.0;
        const f64 DueParticles =
            std::min(DueBursts * static_cast<f64>(Emitter.BurstCount), static_cast<f64>(Emitter.MaxParticles));
        AddSpawn(State, static_cast<u32>(DueParticles));
        State.NextBurstInSec = static_cast<f32>(IntervalSec - std::fmod(OverdueSec, IntervalSec));
    }
    State.NextBurstInSec -= FrameDeltaSec;
}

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

void EmitBursts(ParticleEffectInstance& Instance) {
    for (; Instance.PendingBursts > 0u; --Instance.PendingBursts) {
        for (usize Index = 0; Index < Instance.Emitters.size(); ++Index) {
            AddSpawn(Instance.States[Index], Instance.Emitters[Index].BurstCount);
            Instance.States[Index].NextBurstInSec = Instance.Emitters[Index].BurstIntervalSec;
        }
    }
}

[[nodiscard]] f32 GetLongestLifetimeSec(const ParticleEffectInstance& Instance) noexcept {
    f32 Longest = 0.0f;
    for (const ParticleEmitterDescription& Emitter : Instance.Emitters) {
        Longest = std::max({Longest, Emitter.LifetimeSec.Min, Emitter.LifetimeSec.Max});
    }
    return Longest;
}

[[nodiscard]] f32 GetOnceEmissionEndSec(const ParticleEffectInstance& Instance) noexcept {
    f32 EndSec = 0.0f;
    for (const ParticleEmitterDescription& Emitter : Instance.Emitters) {
        if ((Emitter.SpawnRatePerSec > 0.0f) || (Emitter.BurstIntervalSec > 0.0f)) {
            EndSec = std::max(EndSec, Emitter.DurationSec);
        }
    }
    return EndSec;
}

// Plays the instance again from its start: a Once effect bursts again and every emitter spawns from count 0, so with
// the same seeds (MakeParticleSpawnSeed) it spawns the same particles.
void RestartInstance(ParticleEffectInstance& Instance) {
    Instance.AgeSec = 0.0f;
    Instance.PendingBursts = Instance.Once ? 1u : 0u;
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

bool ParticleSimulation::RefreshInstance(ParticleEffectInstance& Instance) {
    if (!Instance.EffectPath.IsSet()) {
        return false;
    }
    std::shared_ptr<const ParticleEffectDescription> Current = Effects.Get(Instance.EffectPath.GetPath());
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

void ParticleSimulation::Step(ParticleStepWorld TargetWorld) {
    ParticleInstances& Instances = TargetWorld.GetResource<ParticleInstances>();
    for (auto& [Id, Instance] : Instances.EntityInstances) {
        Instance.Detached = true;
    }
    const world::FixedTime& Time = TargetWorld.GetResource<world::FixedTime>();
    const f32 TickSec = Time.DeltaSec;
    const std::vector<ParticleBurstRequest> Bursts = TargetWorld.TakeRequests<ParticleBurstRequest>();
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
            if (RefreshInstance(Instance)) {
                Runtime.PlayedSec = 0.0f;
            }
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
            if (Component.Repeat && (Instance.Source != nullptr) &&
                (Runtime.PlayedSec >= GetOnceEmissionEndSec(Instance) + GetLongestLifetimeSec(Instance))) {
                RestartInstance(Instance);
                Runtime.PlayedSec = 0.0f;
            }
            if ((Instance.Source == nullptr) ||
                (!Component.Repeat && (Runtime.PlayedSec >= GetOnceEmissionEndSec(Instance)))) {
                TargetWorld.GetCommands().Despawn(Entity);
            } else {
                Playing[Instance.Source.get()].push_back({.Entity = Entity, .Id = Id, .PlayedSec = Runtime.PlayedSec});
            }
            Runtime.PlayedSec += TickSec;
        }
    );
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

u32 MakeParticleSpawnSeed(const ParticleEffectInstance& Instance, usize EmitterIndex) noexcept {
    core::RandomStream Random = core::RandomStream::FromKeys({
        Instance.Id.High,
        Instance.Id.Low,
        core::HashString64(Instance.Emitters[EmitterIndex].Name),
        Instance.States[EmitterIndex].SpawnedTotal,
    });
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
