#include "plana/world/ParticleSimulation.h"

#include <algorithm>
#include <cmath>
#include <nlohmann/json.hpp>
#include <numbers>
#include <utility>

#include "plana/core/Angle.h"
#include "plana/core/Log.h"
#include "plana/core/Random.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::world {

namespace {

// High word of the generated Ids of played effects ("PARTICLE"); entity Uuids are random version-4 values.
constexpr u64 PlayedInstanceIdHigh = 0x5041525449434C45ULL;

// Random direction inside the cone of half-angle ConeHalfAngleRad around Axis (uniform over the cone's solid angle).
[[nodiscard]] core::Vec3 RandomConeDirection(core::RandomStream& Random, const core::Vec3& Axis, f32 ConeHalfAngleRad) {
    const f32 CosHalfAngle = std::cos(std::clamp(ConeHalfAngleRad, 0.0f, std::numbers::pi_v<f32>));
    const f32 CosTheta = 1.0f - (Random.NextFloat01() * (1.0f - CosHalfAngle));
    const f32 SinTheta = std::sqrt(std::max(0.0f, 1.0f - (CosTheta * CosTheta)));
    const f32 Phi = Random.NextFloat01() * 2.0f * std::numbers::pi_v<f32>;
    // Orthonormal basis around Axis.
    const core::Vec3 Helper = (std::abs(Axis.y) < 0.99f) ? core::Vec3{0.0f, 1.0f, 0.0f} : core::Vec3{1.0f, 0.0f, 0.0f};
    const core::Vec3 Tangent = glm::normalize(glm::cross(Helper, Axis));
    const core::Vec3 Bitangent = glm::cross(Axis, Tangent);
    return (Axis * CosTheta) + (Tangent * (SinTheta * std::cos(Phi))) + (Bitangent * (SinTheta * std::sin(Phi)));
}

// Random point inside a sphere of RadiusM (uniform over the volume).
[[nodiscard]] core::Vec3 RandomPointInSphere(core::RandomStream& Random, f32 RadiusM) {
    if (!(RadiusM > 0.0f)) {
        return core::Vec3{0.0f, 0.0f, 0.0f};
    }
    const core::Vec3 Direction = RandomConeDirection(Random, core::Vec3{0.0f, 1.0f, 0.0f}, std::numbers::pi_v<f32>);
    return Direction * (RadiusM * std::cbrt(Random.NextFloat01()));
}

[[nodiscard]] core::Vec3 SafeDirection(const core::Vec3& Direction, const core::Vec3& Fallback) noexcept {
    const f32 LengthSquared = glm::dot(Direction, Direction);
    return (LengthSquared > 1e-8f) ? (Direction / std::sqrt(LengthSquared)) : Fallback;
}

[[nodiscard]] f32 Draw(core::RandomStream& Random, const ParticleRange& Range) {
    return (Range.Max > Range.Min) ? Random.NextFloatInRange(Range.Min, Range.Max) : Range.Min;
}

void SpawnParticles(ParticleEffectInstance& Instance, usize EmitterIndex, u32 Count, u64 WorldSeed, u64 SimTick) {
    const ParticleEmitterDescription& Emitter = Instance.Emitters[EmitterIndex];
    ParticleEmitterPool& Pool = Instance.Pools[EmitterIndex];
    const usize Capacity = Emitter.MaxParticles;
    if (Count == 0u || Pool.Particles.size() >= Capacity) {
        return;
    }
    const u32 Allowed = static_cast<u32>(std::min<usize>(Count, Capacity - Pool.Particles.size()));
    core::RandomStream Random = core::RandomStream::FromKeys(
        {WorldSeed, SimTick, Instance.Id.High, Instance.Id.Low, static_cast<u64>(EmitterIndex), Pool.SpawnedTotal}
    );
    const f32 ConeHalfAngleRad = core::ToRadians(Emitter.ConeAngleDeg).Value;
    for (u32 Index = 0; Index < Allowed; ++Index) {
        const core::Vec3 Direction = RandomConeDirection(Random, Instance.Axis, ConeHalfAngleRad);
        const core::Vec3 Offset = RandomPointInSphere(Random, Emitter.SpawnSphereRadiusM);
        const f32 SpeedMps = std::max(Draw(Random, Emitter.SpeedMps), 0.0f);
        const f32 LifetimeSec = std::max(Draw(Random, Emitter.LifetimeSec), 0.01f);
        const f32 SizeM = std::max(Draw(Random, Emitter.SizeM), 0.0f);
        const f32 ColorBlend = Random.NextFloat01();
        Pool.Particles.push_back(
            Particle{
                .Position = Instance.Origin.Translated(Offset),
                .VelocityMps = Direction * SpeedMps,
                .AgeSec = 0.0f,
                .LifetimeSec = LifetimeSec,
                .SizeM = SizeM,
                .Color = glm::mix(Emitter.Color.Min, Emitter.Color.Max, ColorBlend),
            }
        );
    }
    Pool.SpawnedTotal += Allowed;
}

// Continuous emission of every emitter over DeltaSec (only emitters still inside their duration when Played).
void EmitContinuous(ParticleEffectInstance& Instance, f32 DeltaSec, u64 WorldSeed, u64 SimTick) {
    for (usize Index = 0; Index < Instance.Emitters.size(); ++Index) {
        const ParticleEmitterDescription& Emitter = Instance.Emitters[Index];
        ParticleEmitterPool& Pool = Instance.Pools[Index];
        const bool Emitting = Instance.OnEntity || (Instance.AgeSec < Emitter.DurationSec);
        if (!Emitting || !(Emitter.SpawnRatePerSec > 0.0f)) {
            Pool.SpawnCarry = 0.0f;
            continue;
        }
        Pool.SpawnCarry += Emitter.SpawnRatePerSec * DeltaSec;
        const f32 Whole = std::floor(Pool.SpawnCarry);
        Pool.SpawnCarry -= Whole;
        SpawnParticles(Instance, Index, static_cast<u32>(Whole), WorldSeed, SimTick);
    }
}

void EmitBursts(ParticleEffectInstance& Instance, u64 WorldSeed, u64 SimTick) {
    for (usize Index = 0; Index < Instance.Emitters.size(); ++Index) {
        SpawnParticles(Instance, Index, Instance.Emitters[Index].BurstCount, WorldSeed, SimTick);
    }
}

void AdvanceParticles(ParticleEffectInstance& Instance, f32 DeltaSec) {
    for (usize Index = 0; Index < Instance.Pools.size(); ++Index) {
        const ParticleEmitterDescription& Emitter = Instance.Emitters[Index];
        const f32 DragKeep = std::exp(-std::max(Emitter.DragPerSec, 0.0f) * DeltaSec);
        std::vector<Particle>& Particles = Instance.Pools[Index].Particles;
        for (Particle& Value : Particles) {
            Value.AgeSec += DeltaSec;
            Value.VelocityMps = (Value.VelocityMps + (Emitter.AccelerationMps2 * DeltaSec)) * DragKeep;
            Value.Position = Value.Position.Translated(Value.VelocityMps * DeltaSec);
        }
        std::erase_if(Particles, [](const Particle& Value) {
            return Value.AgeSec >= Value.LifetimeSec;
        });
    }
    Instance.AgeSec += DeltaSec;
}

// Resolves the instance's emitters from Source. Pools are kept when the emitter names are the same (a hot reload that
// changes values), otherwise the instance starts over.
void ResolveInstance(ParticleEffectInstance& Instance, std::shared_ptr<const ParticleEffectDescription> Source) {
    std::vector<std::string> Unknown;
    std::vector<ParticleEmitterDescription> Emitters = Source->ResolveEmitters(Instance.Overrides, &Unknown);
    for (const std::string& Name : Unknown) {
        PLANA_LOG_WARN("Particles", "Effect '{}' has no parameter '{}' of that kind", Instance.EffectPath, Name);
    }
    const bool SameEmitters = std::ranges::equal(
        Emitters,
        Instance.Emitters,
        [](const ParticleEmitterDescription& Left, const ParticleEmitterDescription& Right) {
            return Left.Name == Right.Name;
        }
    );
    if (!SameEmitters) {
        Instance.Pools.assign(Emitters.size(), ParticleEmitterPool{});
    }
    Instance.Emitters = std::move(Emitters);
    Instance.Source = std::move(Source);
}

// Picks up a reloaded file of the instance's effect.
void RefreshInstance(ParticleEffectInstance& Instance, ParticleEffectLibrary& Effects) {
    if (Instance.EffectPath.empty()) {
        return;
    }
    std::shared_ptr<const ParticleEffectDescription> Current = Effects.Get(Instance.EffectPath);
    if (Current != nullptr && Current != Instance.Source) {
        ResolveInstance(Instance, std::move(Current));
    }
}

[[nodiscard]] nlohmann::json InspectInstance(const ParticleEffectInstance& Instance) {
    nlohmann::json Emitters = nlohmann::json::array();
    for (usize Index = 0; Index < Instance.Emitters.size(); ++Index) {
        Emitters.push_back({
            {"name", Instance.Emitters[Index].Name},
            {"live_particles", Instance.Pools[Index].Particles.size()},
            {"spawned_total", Instance.Pools[Index].SpawnedTotal},
        });
    }
    nlohmann::json Result = {
        {"effect_path", Instance.EffectPath},
        {"live_particles", Instance.GetLiveParticleCount()},
        {"emitters", std::move(Emitters)},
    };
    if (Instance.OnEntity) {
        Result["entity_uuid"] = Instance.Id.ToString();
        Result["detached"] = Instance.Detached;
    } else {
        Result["age_sec"] = Instance.AgeSec;
    }
    return Result;
}

}  // namespace

usize ParticleEffectInstance::GetLiveParticleCount() const noexcept {
    usize Count = 0;
    for (const ParticleEmitterPool& Pool : Pools) {
        Count += Pool.Particles.size();
    }
    return Count;
}

void ParticleSimulation::RequestBurst(const core::Uuid& EffectEntity) {
    PendingBursts.push_back(EffectEntity);
}

void ParticleSimulation::RequestPlay(ParticlePlayRequest Request) {
    PendingPlays.push_back(std::move(Request));
}

void ParticleSimulation::Step(World& TargetWorld, f32 DeltaSec, u64 SimTick) {
    if (!(DeltaSec > 0.0f)) {
        return;
    }
    const u64 WorldSeed = TargetWorld.GetDeterministicSeed();

    // 1. Age and move what is alive (with the emitters each instance last resolved).
    for (auto& [Id, Instance] : EntityInstances) {
        AdvanceParticles(Instance, DeltaSec);
        Instance.Detached = true;
    }
    for (ParticleEffectInstance& Instance : PlayedInstances) {
        AdvanceParticles(Instance, DeltaSec);
        RefreshInstance(Instance, Effects);
        EmitContinuous(Instance, DeltaSec, WorldSeed, SimTick);
    }

    // 2. Effects on entities: follow the entity, emit continuously while enabled, then the requested bursts.
    const std::vector<core::Uuid> Bursts = std::exchange(PendingBursts, {});
    TargetWorld.EachDeterministic<TransformComponent, ParticleEffectComponent>(
        [&](EntityId Entity, const TransformComponent& Transform, ParticleEffectComponent& Component) {
            const core::Uuid Id = TargetWorld.GetUuid(Entity);
            ParticleEffectInstance& Instance = EntityInstances[Id];
            if (Instance.EffectPath != Component.EffectPath) {
                Instance = ParticleEffectInstance{.Id = Id, .EffectPath = Component.EffectPath, .OnEntity = true};
            }
            Instance.Detached = false;
            Instance.Origin = Transform.Position;
            Instance.Axis = Transform.GetForward();
            RefreshInstance(Instance, Effects);
            if (Component.Enabled && Instance.Source != nullptr) {
                EmitContinuous(Instance, DeltaSec, WorldSeed, SimTick);
                for (const core::Uuid& Burst : Bursts) {
                    if (Burst == Id) {
                        EmitBursts(Instance, WorldSeed, SimTick);
                    }
                }
            }
            Component.LiveParticles = static_cast<u32>(Instance.GetLiveParticleCount());
        }
    );

    // 3. Effects played this step: one burst of every emitter now, continuous emission from the next step.
    for (ParticlePlayRequest& Request : std::exchange(PendingPlays, {})) {
        std::shared_ptr<const ParticleEffectDescription> Source = Effects.Get(Request.EffectPath);
        if (Source == nullptr) {
            continue;
        }
        ParticleEffectInstance Instance{
            .Id = core::Uuid{PlayedInstanceIdHigh, ++PlayedTotal},
            .EffectPath = std::move(Request.EffectPath),
            .Overrides = std::move(Request.Parameters),
            .Origin = Request.Position,
            .Axis = SafeDirection(Request.Direction, core::Vec3{0.0f, 0.0f, 1.0f}),
        };
        ResolveInstance(Instance, std::move(Source));
        EmitBursts(Instance, WorldSeed, SimTick);
        PlayedInstances.push_back(std::move(Instance));
    }

    // 4. Detached instances and finished played effects go once their last particle has died.
    std::erase_if(EntityInstances, [](const std::pair<const core::Uuid, ParticleEffectInstance>& Entry) {
        return Entry.second.Detached && Entry.second.GetLiveParticleCount() == 0u;
    });
    std::erase_if(PlayedInstances, [](const ParticleEffectInstance& Instance) {
        if (Instance.GetLiveParticleCount() > 0u) {
            return false;
        }
        return std::ranges::all_of(Instance.Emitters, [&Instance](const ParticleEmitterDescription& Emitter) {
            return Instance.AgeSec >= Emitter.DurationSec || !(Emitter.SpawnRatePerSec > 0.0f);
        });
    });
}

void ParticleSimulation::Clear() {
    EntityInstances.clear();
    PlayedInstances.clear();
    PendingBursts.clear();
    PendingPlays.clear();
}

usize ParticleSimulation::GetLiveParticleCount() const noexcept {
    usize Count = 0;
    for (const auto& [Id, Instance] : EntityInstances) {
        Count += Instance.GetLiveParticleCount();
    }
    for (const ParticleEffectInstance& Instance : PlayedInstances) {
        Count += Instance.GetLiveParticleCount();
    }
    return Count;
}

nlohmann::json ParticleSimulation::Inspect() const {
    nlohmann::json Instances = nlohmann::json::array();
    for (const auto& [Id, Instance] : EntityInstances) {
        Instances.push_back(InspectInstance(Instance));
    }
    for (const ParticleEffectInstance& Instance : PlayedInstances) {
        Instances.push_back(InspectInstance(Instance));
    }
    return nlohmann::json{
        {"live_particles", GetLiveParticleCount()},
        {"pending_bursts", PendingBursts.size()},
        {"pending_plays", PendingPlays.size()},
        {"instances", std::move(Instances)},
        {"effects", Effects.Inspect()},
    };
}

core::Vec4 EvaluateParticleColor(const ParticleEmitterDescription& Emitter, const Particle& Value) noexcept {
    const f32 LifeFraction = std::clamp(Value.AgeSec / std::max(Value.LifetimeSec, 1e-4f), 0.0f, 1.0f);
    return Value.Color * Emitter.ColorOverLife.Evaluate(LifeFraction);
}

f32 EvaluateParticleSizeM(const ParticleEmitterDescription& Emitter, const Particle& Value) noexcept {
    const f32 LifeFraction = std::clamp(Value.AgeSec / std::max(Value.LifetimeSec, 1e-4f), 0.0f, 1.0f);
    return std::max(0.0f, Value.SizeM * Emitter.SizeOverLife.Evaluate(LifeFraction));
}

}  // namespace plana::world
