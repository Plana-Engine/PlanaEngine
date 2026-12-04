#include "plana/world/ParticleSimulation.h"

#include <algorithm>
#include <cmath>
#include <nlohmann/json.hpp>
#include <numbers>
#include <utility>

#include "plana/core/Angle.h"
#include "plana/core/Random.h"
#include "plana/world/World.h"

namespace plana::world {

namespace {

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

// Where and along which axis one emission happens.
struct EmissionPlacement {
    core::WorldPosition64 Origin{0.0, 0.0, 0.0};
    core::Vec3 Axis{0.0f, 0.0f, 1.0f};
};

void SpawnParticles(ParticlePool& Pool, const EmissionPlacement& Placement, u32 Count, u64 WorldSeed, u64 SimTick) {
    const ParticleEmitterComponent& Settings = Pool.Settings;
    const usize Capacity = Settings.MaxParticles;
    if (Count == 0u || Pool.Particles.size() >= Capacity) {
        return;
    }
    const u32 Allowed = static_cast<u32>(std::min<usize>(Count, Capacity - Pool.Particles.size()));
    core::RandomStream Random =
        core::RandomStream::FromKeys({WorldSeed, SimTick, Pool.Emitter.High, Pool.Emitter.Low, Pool.SpawnedTotal});
    const f32 ConeHalfAngleRad = core::ToRadians(Settings.ConeAngleDeg).Value;
    const f32 LifetimeVariation = std::clamp(Settings.LifetimeVariationRatio, 0.0f, 1.0f);
    const f32 SpeedVariation = std::clamp(Settings.SpeedVariationRatio, 0.0f, 1.0f);
    for (u32 Index = 0; Index < Allowed; ++Index) {
        const core::Vec3 Direction = RandomConeDirection(Random, Placement.Axis, ConeHalfAngleRad);
        const core::Vec3 Offset = RandomPointInSphere(Random, Settings.SpawnRadiusM);
        const f32 SpeedScale = 1.0f + (SpeedVariation * ((Random.NextFloat01() * 2.0f) - 1.0f));
        const f32 LifetimeScale = 1.0f + (LifetimeVariation * ((Random.NextFloat01() * 2.0f) - 1.0f));
        Pool.Particles.push_back(
            Particle{
                .Position = Placement.Origin.Translated(Offset),
                .VelocityMps = Direction * (std::max(Settings.SpeedMps, 0.0f) * SpeedScale),
                .AgeSec = 0.0f,
                .LifetimeSec = std::max(Settings.LifetimeSec * LifetimeScale, 0.01f),
            }
        );
    }
    Pool.SpawnedTotal += Allowed;
}

void AdvanceParticles(ParticlePool& Pool, f32 DeltaSec) {
    const ParticleEmitterComponent& Settings = Pool.Settings;
    const f32 DragKeep = std::exp(-std::max(Settings.DragPerSec, 0.0f) * DeltaSec);
    for (Particle& Value : Pool.Particles) {
        Value.AgeSec += DeltaSec;
        Value.VelocityMps = (Value.VelocityMps + (Settings.AccelerationMps2 * DeltaSec)) * DragKeep;
        Value.Position = Value.Position.Translated(Value.VelocityMps * DeltaSec);
    }
    std::erase_if(Pool.Particles, [](const Particle& Value) {
        return Value.AgeSec >= Value.LifetimeSec;
    });
}

[[nodiscard]] EmissionPlacement PlacementAtEntity(const TransformComponent& Transform) {
    return EmissionPlacement{.Origin = Transform.Position, .Axis = Transform.GetForward()};
}

}  // namespace

void ParticleSimulation::RequestBurst(const ParticleBurstRequest& Request) {
    PendingBursts.push_back(Request);
}

void ParticleSimulation::Step(World& TargetWorld, f32 DeltaSec, u64 SimTick) {
    if (!(DeltaSec > 0.0f)) {
        return;
    }
    const u64 WorldSeed = TargetWorld.GetDeterministicSeed();

    // 1. Age and move what is alive (with the settings each pool last saw).
    for (auto& [Emitter, Pool] : Pools) {
        AdvanceParticles(Pool, DeltaSec);
        Pool.Detached = true;
    }

    // 2. Emit: continuous emission, then the requested bursts of each emitter in request order.
    std::vector<ParticleBurstRequest> Bursts = std::move(PendingBursts);
    PendingBursts.clear();
    TargetWorld.EachDeterministic<TransformComponent, ParticleEmitterComponent>([&](EntityId Entity,
                                                                                    const TransformComponent& Transform,
                                                                                    ParticleEmitterComponent& Emitter) {
        const core::Uuid Id = TargetWorld.GetUuid(Entity);
        ParticlePool& Pool = Pools[Id];
        Pool.Emitter = Id;
        Pool.Settings = Emitter;
        Pool.Settings.LiveParticles = 0;
        Pool.Detached = false;
        if (Emitter.Enabled && Emitter.SpawnRatePerSec > 0.0f) {
            Pool.SpawnCarry += Emitter.SpawnRatePerSec * DeltaSec;
            const f32 Whole = std::floor(Pool.SpawnCarry);
            Pool.SpawnCarry -= Whole;
            SpawnParticles(Pool, PlacementAtEntity(Transform), static_cast<u32>(Whole), WorldSeed, SimTick);
        } else {
            Pool.SpawnCarry = 0.0f;
        }
        for (const ParticleBurstRequest& Burst : Bursts) {
            if (Burst.Emitter != Id || !Emitter.Enabled) {
                continue;
            }
            EmissionPlacement Placement = PlacementAtEntity(Transform);
            if (Burst.HasPlacement) {
                Placement.Origin = Burst.Position;
                Placement.Axis = SafeDirection(Burst.Direction, Placement.Axis);
            }
            SpawnParticles(Pool, Placement, Burst.Count > 0u ? Burst.Count : Emitter.BurstCount, WorldSeed, SimTick);
        }
        Emitter.LiveParticles = static_cast<u32>(Pool.Particles.size());
    });

    // 3. Pools whose emitter is gone keep their particles until they die.
    std::erase_if(Pools, [](const std::pair<const core::Uuid, ParticlePool>& Entry) {
        return Entry.second.Detached && Entry.second.Particles.empty();
    });
}

void ParticleSimulation::Clear() {
    Pools.clear();
    PendingBursts.clear();
}

usize ParticleSimulation::GetLiveParticleCount() const noexcept {
    usize Count = 0;
    for (const auto& [Emitter, Pool] : Pools) {
        Count += Pool.Particles.size();
    }
    return Count;
}

nlohmann::json ParticleSimulation::Inspect() const {
    nlohmann::json Emitters = nlohmann::json::array();
    for (const auto& [Emitter, Pool] : Pools) {
        Emitters.push_back({
            {"emitter", Emitter.ToString()},
            {"live_particles", Pool.Particles.size()},
            {"spawned_total", Pool.SpawnedTotal},
            {"detached", Pool.Detached},
        });
    }
    return nlohmann::json{
        {"live_particles", GetLiveParticleCount()},
        {"pending_bursts", PendingBursts.size()},
        {"emitters", std::move(Emitters)},
    };
}

core::Vec4 EvaluateParticleColor(const ParticleEmitterComponent& Settings, const Particle& Value) noexcept {
    const f32 Age = std::clamp(Value.AgeSec / std::max(Value.LifetimeSec, 1e-4f), 0.0f, 1.0f);
    return glm::mix(Settings.StartColor, Settings.EndColor, Age);
}

f32 EvaluateParticleSizeM(const ParticleEmitterComponent& Settings, const Particle& Value) noexcept {
    const f32 Age = std::clamp(Value.AgeSec / std::max(Value.LifetimeSec, 1e-4f), 0.0f, 1.0f);
    return std::max(0.0f, Settings.StartSizeM + ((Settings.EndSizeM - Settings.StartSizeM) * Age));
}

}  // namespace plana::world
