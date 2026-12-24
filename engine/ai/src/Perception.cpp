#include "plana/ai/Perception.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <span>
#include <vector>

#include "AiWriteKey.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

namespace plana::ai {

const core::TypeDescriptor& PerceptionComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<PerceptionComponent>("Lets the entity see and hear")
            .Field("SightRangeM", &PerceptionComponent::SightRangeM)
            .Describe("How far it sees")
            .AtLeast(0.0)
            .Field("SightHalfAngleDeg", &PerceptionComponent::SightHalfAngleDeg)
            .Describe("Half the width of its sight cone around its forward")
            .Field("EyeHeightM", &PerceptionComponent::EyeHeightM)
            .Describe("Height of its eyes and ears above the entity's origin")
            .Field("WallPassFraction", &PerceptionComponent::WallPassFraction)
            .Describe("How much of a noise gets through each collider in the way")
            .Range(0.0, 1.0)
            .Field("HearingThresholdFraction", &PerceptionComponent::HearingThresholdFraction)
            .Describe("The quietest noise it notices, as a fraction of the noise's loudness at its source")
            .Range(0.0, 1.0)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& PerceivableComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<PerceivableComponent>("Lets Perception entities see the entity")
            .Field("CenterHeightM", &PerceivableComponent::CenterHeightM)
            .Describe("Height above the entity's origin of the point an observer looks at")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& PerceptionRuntimeComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<PerceptionRuntimeComponent>("What the entity saw and heard this tick (runtime only)")
            .Field("Seen", &PerceptionRuntimeComponent::Seen)
            .Field("SeenPosition", &PerceptionRuntimeComponent::SeenPosition)
            .Field("HeardLevelFraction", &PerceptionRuntimeComponent::HeardLevelFraction)
            .Field("HeardSource", &PerceptionRuntimeComponent::HeardSource)
            .Field("HeardPosition", &PerceptionRuntimeComponent::HeardPosition)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& NoiseRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<NoiseRequest>("A noise NPCs with Perception may hear")
            .Field("Source", &NoiseRequest::Source)
            .Describe("What made it; may be empty")
            .Field("Position", &NoiseRequest::Position)
            .Describe("Where it was")
            .Field("RangeM", &NoiseRequest::RangeM)
            .Describe("How far away it can be heard")
            .AtLeast(0.0)
            .Build();
    return Descriptor;
}

void RegisterPerceptionTypes(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<PerceptionComponent>();
    TargetWorld.RegisterComponent<PerceivableComponent>();
    TargetWorld.RegisterComponent<PerceptionRuntimeComponent>();
    TargetWorld.RegisterRequest<NoiseRequest>();
}

namespace {

using PerceiveWorld = world::SystemWorld<
    world::Reads<PerceptionComponent, PerceivableComponent, world::GlobalTransformComponent, physics::PhysicsWorld>,
    world::Writes<PerceptionRuntimeComponent>,
    world::Sends<>,
    world::Takes<NoiseRequest>>;

struct Perceivable {
    world::EntityId Entity;
    core::WorldPosition64 Center;
    core::WorldPosition64 Origin;
};

class SightTargets {
public:
    explicit SightTargets(std::vector<Perceivable> InTargets)
        : Targets(std::move(InTargets)) {
        if (Targets.empty()) {
            return;
        }
        const auto Extent = [&](auto Coordinate) {
            const auto Bounds = std::ranges::minmax_element(Targets, {}, Coordinate);
            return Coordinate(*Bounds.max) - Coordinate(*Bounds.min);
        };
        const auto X = [](const Perceivable& Target) {
            return Target.Center.X;
        };
        const auto Z = [](const Perceivable& Target) {
            return Target.Center.Z;
        };
        if (Extent(Z) > Extent(X)) {
            Axis = &core::WorldPosition64::Z;
        }
        std::ranges::sort(Targets, {}, [&](const Perceivable& Target) {
            return Target.Center.*Axis;
        });
    }

    [[nodiscard]] std::span<const Perceivable> InRange(const core::WorldPosition64& Eye, f64 RangeM) const {
        if (RangeM <= 0.0) {
            return {};
        }
        const auto Offset = [&](const Perceivable& Target) {
            return Target.Center.*Axis - Eye.*Axis;
        };
        const auto First = std::ranges::lower_bound(Targets, -RangeM, {}, Offset);
        const auto Last = std::ranges::upper_bound(First, Targets.end(), RangeM, {}, Offset);
        return std::span{Targets}.subspan(
            static_cast<usize>(First - Targets.begin()),
            static_cast<usize>(Last - First)
        );
    }

private:
    std::vector<Perceivable> Targets;
    f64 core::WorldPosition64::* Axis = &core::WorldPosition64::X;
};

// Bodies of a crowd neither hide a target nor muffle a sound.
u32 WallLayers(const physics::PhysicsWorld& Physics) {
    return ~Physics.LayerMask({physics::CharacterPhysicsLayer});
}

bool IsClear(
    const physics::PhysicsWorld& Physics,
    const core::WorldPosition64& From,
    const core::Vec3& Direction,
    f64 Distance,
    world::EntityId Observer,
    world::EntityId Target
) {
    const std::array Ignore{Observer, Target};
    const physics::RaycastHit Hit = Physics.RaycastClosest({
        .Origin = From,
        .Direction = Direction,
        .MaxDistance = Distance,
        .Filter = {.LayerMask = WallLayers(Physics), .IgnoreEntities = Ignore},
    });
    return !Hit.Hit;
}

u32 CountWalls(
    const physics::PhysicsWorld& Physics,
    const core::WorldPosition64& From,
    const core::WorldPosition64& To,
    world::EntityId Listener,
    world::EntityId Source
) {
    const core::DVec3 Offset = To.OffsetFrom(From);
    const f64 Distance = glm::length(Offset);
    if (Distance <= 0.0) {
        return 0;
    }
    const std::array Ignore{Listener, Source};
    std::vector<world::EntityId> Walls;
    for (const physics::RaycastHit& Hit : Physics.RaycastAll({
             .Origin = From,
             .Direction = core::Vec3{Offset / Distance},
             .MaxDistance = Distance,
             .Filter = {.LayerMask = WallLayers(Physics), .IgnoreEntities = Ignore},
         })) {
        const bool StandsInside = Hit.Fraction <= 0.0f;
        if (!StandsInside && !std::ranges::contains(Walls, Hit.Entity)) {
            Walls.push_back(Hit.Entity);
        }
    }
    return static_cast<u32>(Walls.size());
}

core::WorldPosition64 Raised(const core::WorldPosition64& Position, f32 HeightM) {
    return core::WorldPosition64{Position.X, Position.Y + static_cast<f64>(HeightM), Position.Z};
}

void See(
    PerceiveWorld& World,
    world::EntityId Observer,
    const PerceptionComponent& Senses,
    const core::WorldPosition64& Eye,
    const core::Vec3& Forward,
    const SightTargets& Targets,
    PerceptionRuntimeComponent& Perception
) {
    const physics::PhysicsWorld& Physics = World.GetResource<physics::PhysicsWorld>();
    const f32 CosHalfAngle = std::cos(core::ToRadians(Senses.SightHalfAngleDeg).Value);
    f64 NearestM = static_cast<f64>(Senses.SightRangeM);
    world::EntityId Nearest{};
    core::WorldPosition64 NearestOrigin{};
    for (const Perceivable& Target : Targets.InRange(Eye, NearestM)) {
        if (Target.Entity == Observer) {
            continue;
        }
        const core::DVec3 Offset = Target.Center.OffsetFrom(Eye);
        const f64 Distance = glm::length(Offset);
        if (Distance > NearestM || Distance <= 0.0 ||
            (Distance == NearestM && Nearest.IsValid() && Target.Entity < Nearest)) {
            continue;
        }
        const core::Vec3 Direction{Offset / Distance};
        if (glm::dot(Direction, Forward) < CosHalfAngle) {
            continue;
        }
        if (!IsClear(Physics, Eye, Direction, Distance, Observer, Target.Entity)) {
            continue;
        }
        NearestM = Distance;
        Nearest = Target.Entity;
        NearestOrigin = Target.Origin;
    }
    Perception.Seen = Nearest.IsValid() ? World.MakeRef(Nearest) : world::EntityRef{};
    if (Nearest.IsValid()) {
        Perception.SeenPosition = NearestOrigin;
    }
}

void Hear(
    PerceiveWorld& World,
    world::EntityId Listener,
    const PerceptionComponent& Senses,
    const core::WorldPosition64& Ears,
    const std::vector<NoiseRequest>& Noises,
    PerceptionRuntimeComponent& Perception
) {
    const physics::PhysicsWorld& Physics = World.GetResource<physics::PhysicsWorld>();
    Perception.HeardLevelFraction = 0.0f;
    Perception.HeardSource = {};
    for (const NoiseRequest& Noise : Noises) {
        const auto IsLoudestSoFar = [&](f32 Level) {
            return Level > Perception.HeardLevelFraction && Level >= Senses.HearingThresholdFraction;
        };
        const f64 Distance = glm::length(Noise.Position.OffsetFrom(Ears));
        if (Noise.RangeM <= 0.0f || Distance >= static_cast<f64>(Noise.RangeM)) {
            continue;
        }
        const f32 LevelInTheOpen = 1.0f - static_cast<f32>(Distance / static_cast<f64>(Noise.RangeM));
        if (!IsLoudestSoFar(LevelInTheOpen)) {
            continue;
        }
        const world::EntityId Source = World.Resolve(Noise.Source);
        if (Source.IsValid() && Source == Listener) {
            continue;
        }
        const u32 Walls = CountWalls(Physics, Noise.Position, Ears, Listener, Source);
        const f32 Level = LevelInTheOpen * std::pow(Senses.WallPassFraction, static_cast<f32>(Walls));
        if (!IsLoudestSoFar(Level)) {
            continue;
        }
        Perception.HeardLevelFraction = Level;
        Perception.HeardSource = Noise.Source;
        Perception.HeardPosition = Noise.Position;
    }
}

void Perceive(PerceiveWorld& World) {
    const std::vector<NoiseRequest> Noises = World.TakeRequests<NoiseRequest>();
    std::vector<Perceivable> Targets;
    World.Each<PerceivableComponent, world::GlobalTransformComponent>(
        [&](world::EntityId Entity, const PerceivableComponent& Target, const world::GlobalTransformComponent& Place) {
            Targets.push_back(
                {.Entity = Entity, .Center = Raised(Place.Position, Target.CenterHeightM), .Origin = Place.Position}
            );
        }
    );
    const SightTargets Sight(std::move(Targets));
    World.Each<PerceptionComponent, PerceptionRuntimeComponent, world::GlobalTransformComponent>(
        [&](world::EntityId Entity,
            const PerceptionComponent& Senses,
            PerceptionRuntimeComponent& Perception,
            const world::GlobalTransformComponent& Place) {
            const core::WorldPosition64 Eye = Raised(Place.Position, Senses.EyeHeightM);
            See(World, Entity, Senses, Eye, Place.GetForward(), Sight, Perception);
            Hear(World, Entity, Senses, Eye, Noises, Perception);
        }
    );
}

}  // namespace

core::Result<void> AddPerceptionSystems(world::SystemScheduler& Systems) {
    return Systems.AddSystem(
        world::MakeSystem({.Name = "ai.perceive", .Stage = world::SystemStage::Gameplay}, &Perceive, AiWrite)
    );
}

}  // namespace plana::ai
