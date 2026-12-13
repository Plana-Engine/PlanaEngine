#include "plana/particles/ParticleSimulation.h"

#include <algorithm>
#include <cmath>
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
            .Field("Enabled", &ParticleEffectComponent::Enabled, core::FieldFlags::Default, "Effect is emitting")
            .Field(
                "EffectPath",
                &ParticleEffectComponent::EffectPath,
                core::FieldFlags::Default,
                "Content path of the .particle.json effect file"
            )
            .Build();
    return Description;
}

void ParticleSimulation::RegisterComponents(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<ParticleEffectComponent>();
    TargetWorld.RegisterRequest<ParticlePlayRequest>();
    TargetWorld.RegisterRequest<ParticleBurstRequest>();
}

const core::TypeDescriptor& ParticlePlayRequest::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<ParticlePlayRequest>(
            "ParticlePlayRequest",
            "Plays a .particle.json effect once at a world position"
        )
            .Field("EffectPath", &ParticlePlayRequest::EffectPath, core::FieldFlags::Default, "Effect file path")
            .Field("Position", &ParticlePlayRequest::Position, core::FieldFlags::Default, "World position")
            .Field(
                "Direction",
                &ParticlePlayRequest::Direction,
                core::FieldFlags::Default,
                "Effect forward direction; zero = world forward (-Z)"
            )
            .Build();
    return Description;
}

const core::TypeDescriptor& ParticleBurstRequest::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<ParticleBurstRequest>(
            "ParticleBurstRequest",
            "One burst of every emitter of the ParticleEffect on an entity"
        )
            .Field("Effect", &ParticleBurstRequest::Effect, core::FieldFlags::Default, "Entity with a ParticleEffect")
            .Build();
    return Description;
}

namespace {

// High word of the generated Ids of played effects ("PARTICLE"); entity Uuids are random version-4 values.
constexpr u64 PlayedInstanceIdHigh = 0x5041525449434C45ULL;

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

// Continuous emission and repeated bursts of every emitter over FrameDeltaSec (played effects only inside each
// emitter's duration).
void EmitContinuous(ParticleEffectInstance& Instance, f32 FrameDeltaSec) {
    for (usize Index = 0; Index < Instance.Emitters.size(); ++Index) {
        const ParticleEmitterDescription& Emitter = Instance.Emitters[Index];
        ParticleEmitterState& State = Instance.States[Index];
        const bool Emitting =
            Instance.Enabled && !Instance.Detached && (Instance.OnEntity || (Instance.AgeSec < Emitter.DurationSec));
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

// Requested bursts (Play, Burst); each one also restarts the emitter's burst interval.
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

// A played effect has ended once its last emission over time plus the longest lifetime has passed.
[[nodiscard]] bool HasPlayedEffectEnded(const ParticleEffectInstance& Instance) noexcept {
    if (Instance.PendingBursts > 0u) {
        return false;
    }
    f32 EndSec = 0.0f;
    for (const ParticleEmitterDescription& Emitter : Instance.Emitters) {
        const bool EmitsOverTime = (Emitter.SpawnRatePerSec > 0.0f) || (Emitter.BurstIntervalSec > 0.0f);
        const f32 LastSpawnSec = EmitsOverTime ? Emitter.DurationSec : 0.0f;
        const f32 LongestLifetimeSec = std::max(Emitter.LifetimeSec.Min, Emitter.LifetimeSec.Max);
        EndSec = std::max(EndSec, LastSpawnSec + LongestLifetimeSec);
    }
    return Instance.AgeSec >= EndSec;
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
    core::Json Result = {
        {"effect_path", Instance.EffectPath.GetPath()},
        {"live_particles", Instance.GetLiveParticleCount()},
        {"spawned_total", Instance.GetSpawnedTotal()},
        {"age_sec", Instance.AgeSec},
        {"emitters", std::move(Emitters)},
    };
    if (Instance.OnEntity) {
        Result["entity_uuid"] = Instance.Id.ToString();
        Result["detached"] = Instance.Detached;
    }
    return Result;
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

// Resolves the instance's emitters from Source. Emitter states (and so the particles on the GPU) are kept when the
// emitter names are the same (a hot reload that changes values), otherwise the instance starts over.
void ParticleSimulation::ResolveInstance(
    ParticleEffectInstance& Instance,
    std::shared_ptr<const ParticleEffectDescription> Source
) {
    std::vector<std::string> Unknown;
    std::vector<ParticleEmitterDescription> Emitters = Source->ResolveEmitters(Instance.Overrides, &Unknown);
    for (const std::string& Name : Unknown) {
        PLANA_LOG_WARN(World, "Effect '{}' has no parameter '{}' of that kind", Instance.EffectPath.GetPath(), Name);
    }
    const bool SameEmitters = std::ranges::equal(
        Emitters,
        Instance.Emitters,
        [](const ParticleEmitterDescription& Left, const ParticleEmitterDescription& Right) {
            return Left.Name == Right.Name;
        }
    );
    if (!SameEmitters) {
        Instance.States.assign(Emitters.size(), ParticleEmitterState{});
        for (ParticleEmitterState& State : Instance.States) {
            State.RenderKey = ++RenderKeyTotal;
        }
    }
    Instance.Emitters = std::move(Emitters);
    Instance.Source = std::move(Source);
}

// Picks up a reloaded file of the instance's effect.
void ParticleSimulation::RefreshInstance(ParticleEffectInstance& Instance) {
    if (!Instance.EffectPath.IsSet()) {
        return;
    }
    std::shared_ptr<const ParticleEffectDescription> Current = Effects.Get(Instance.EffectPath.GetPath());
    if (Current != nullptr && Current != Instance.Source) {
        ResolveInstance(Instance, std::move(Current));
    }
}

void ParticleSimulation::Step(ParticleStepWorld TargetWorld) {
    ParticleInstances& Instances = TargetWorld.GetResource<ParticleInstances>();
    for (auto& [Id, Instance] : Instances.EntityInstances) {
        Instance.Detached = true;
    }
    for (ParticleEffectInstance& Instance : Instances.PlayedInstances) {
        RefreshInstance(Instance);
    }

    // Effects on entities: follow the entity and take the requested bursts while enabled.
    const std::vector<ParticleBurstRequest> Bursts = TargetWorld.TakeRequests<ParticleBurstRequest>();
    // Components are only read: nothing particles do changes the simulation state.
    TargetWorld.Each<world::GlobalTransformComponent, ParticleEffectComponent>(
        [&](world::EntityId Entity,
            const world::GlobalTransformComponent& Transform,
            const ParticleEffectComponent& Component) {
            const core::Uuid Id = TargetWorld.GetUuid(Entity);
            ParticleEffectInstance& Instance = Instances.EntityInstances[Id];
            if (Instance.EffectPath != Component.EffectPath) {
                Instance = ParticleEffectInstance{.Id = Id, .EffectPath = Component.EffectPath, .OnEntity = true};
            }
            Instance.Detached = false;
            Instance.DetachedAgeSec = 0.0f;
            Instance.Enabled = Component.Enabled;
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
        }
    );

    // Effects played this tick: one burst of every emitter on the next frame, continuous emission from then on.
    for (ParticlePlayRequest& Request : TargetWorld.TakeRequests<ParticlePlayRequest>()) {
        if (!Request.EffectPath.IsSet()) {
            continue;
        }
        std::shared_ptr<const ParticleEffectDescription> Source = Effects.Get(Request.EffectPath.GetPath());
        if (Source == nullptr) {
            continue;
        }
        ParticleEffectInstance Instance{
            .Id = core::Uuid{PlayedInstanceIdHigh, ++PlayedTotal},
            .EffectPath = std::move(Request.EffectPath),
            .Overrides = std::move(Request.Parameters),
            .Origin = Request.Position,
            .Axis = core::SafeNormalize(Request.Direction, core::Axis::Forward),
            .PendingBursts = 1u,
        };
        ResolveInstance(Instance, std::move(Source));
        Instances.PlayedInstances.push_back(std::move(Instance));
    }
}

void ParticleSimulation::AdvanceFrame(ParticleInstances& Instances, f32 FrameDeltaSec) {
    Instances.FrameDeltaSec = std::max(FrameDeltaSec, 0.0f);
    ++Instances.FrameSerial;
    for (auto& [Id, Instance] : Instances.EntityInstances) {
        AdvanceInstance(Instance, Instances.FrameDeltaSec);
    }
    for (ParticleEffectInstance& Instance : Instances.PlayedInstances) {
        AdvanceInstance(Instance, Instances.FrameDeltaSec);
    }

    // Detached instances and finished played effects go once their last particle has ended (by time, so this works
    // without graphics too).
    std::erase_if(Instances.EntityInstances, [](const std::pair<const core::Uuid, ParticleEffectInstance>& Entry) {
        const ParticleEffectInstance& Instance = Entry.second;
        return Instance.Detached && Instance.DetachedAgeSec >= GetLongestLifetimeSec(Instance);
    });
    std::erase_if(Instances.PlayedInstances, [](const ParticleEffectInstance& Instance) {
        return HasPlayedEffectEnded(Instance);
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
    for (ParticleEffectInstance& Instance : Instances.PlayedInstances) {
        Apply(Instance);
    }
}

void ParticleSimulation::Clear(ParticleInstances& Instances) {
    Instances.EntityInstances.clear();
    Instances.PlayedInstances.clear();
}

usize ParticleInstances::GetLiveParticleCount() const noexcept {
    usize Count = 0;
    for (const auto& [Id, Instance] : EntityInstances) {
        Count += Instance.GetLiveParticleCount();
    }
    for (const ParticleEffectInstance& Instance : PlayedInstances) {
        Count += Instance.GetLiveParticleCount();
    }
    return Count;
}

core::Json ParticleSimulation::Inspect(const ParticleInstances& Instances) const {
    core::Json Played = core::Json::MakeArray();
    for (const auto& [Id, Instance] : Instances.EntityInstances) {
        Played.PushBack(InspectInstance(Instance));
    }
    for (const ParticleEffectInstance& Instance : Instances.PlayedInstances) {
        Played.PushBack(InspectInstance(Instance));
    }
    return core::Json{
        {"live_particles", Instances.GetLiveParticleCount()},
        {"frame_delta_sec", Instances.FrameDeltaSec},
        {"instances", std::move(Played)},
        {"effects", Effects.Inspect()},
    };
}

u32 MakeParticleSpawnSeed(const ParticleEmitterState& State) noexcept {
    core::RandomStream Random = core::RandomStream::FromKeys({State.RenderKey, State.SpawnedTotal});
    return static_cast<u32>(Random.NextU64() >> 32U);
}

namespace {

using ParticlesSystemWorld = world::SystemWorld<
    world::Reads<world::GlobalTransformComponent, ParticleEffectComponent>,
    world::Writes<ParticleSimulation, ParticleInstances>,
    world::Sends<>,
    world::Takes<ParticlePlayRequest, ParticleBurstRequest>>;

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
