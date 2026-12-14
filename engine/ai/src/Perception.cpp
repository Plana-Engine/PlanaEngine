#include "plana/ai/Perception.h"

#include <cmath>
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
        core::TypeBuilder<PerceptionComponent>("Perception", "Lets the entity see and hear")
            .Field("SightRangeM", &PerceptionComponent::SightRangeM, core::FieldFlags::Default, "How far it sees")
            .AtLeast(0.0)
            .Field(
                "SightHalfAngleDeg",
                &PerceptionComponent::SightHalfAngleDeg,
                core::FieldFlags::Default,
                "Half the width of its sight cone around its forward"
            )
            .Field(
                "EyeHeightM",
                &PerceptionComponent::EyeHeightM,
                core::FieldFlags::Default,
                "Height of its eyes and ears above the entity's origin"
            )
            .Field(
                "WallPassFraction",
                &PerceptionComponent::WallPassFraction,
                core::FieldFlags::Default,
                "How much of a noise gets through each collider in the way"
            )
            .Range(0.0, 1.0)
            .Field(
                "HearingThresholdFraction",
                &PerceptionComponent::HearingThresholdFraction,
                core::FieldFlags::Default,
                "The quietest noise it notices, as a fraction of the noise's loudness at its source"
            )
            .Range(0.0, 1.0)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& PerceivableComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<PerceivableComponent>("Perceivable", "Lets Perception entities see the entity")
            .Field(
                "CenterHeightM",
                &PerceivableComponent::CenterHeightM,
                core::FieldFlags::Default,
                "Height above the entity's origin of the point an observer looks at"
            )
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& PerceptionRuntimeComponent::DescribeType() {
    constexpr core::FieldFlags Telemetry = core::FieldFlags::Inspectable;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<PerceptionRuntimeComponent>(
            "PerceptionRuntime",
            "What the entity saw and heard this tick (runtime only)"
        )
            .MarkRuntimeOnly()
            .Field("Seen", &PerceptionRuntimeComponent::Seen, Telemetry)
            .Field("SeenPosition", &PerceptionRuntimeComponent::SeenPosition, Telemetry)
            .Field("HeardLevelFraction", &PerceptionRuntimeComponent::HeardLevelFraction, Telemetry)
            .Field("HeardSource", &PerceptionRuntimeComponent::HeardSource, Telemetry)
            .Field("HeardPosition", &PerceptionRuntimeComponent::HeardPosition, Telemetry)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& NoiseRequest::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<NoiseRequest>("NoiseRequest", "A noise NPCs with Perception may hear")
            .Field("Source", &NoiseRequest::Source, core::FieldFlags::Default, "What made it; may be empty")
            .Field("Position", &NoiseRequest::Position, core::FieldFlags::Default, "Where it was")
            .Field("RangeM", &NoiseRequest::RangeM, core::FieldFlags::Default, "How far away it can be heard")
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

// Whether a ray from From to To meets no collider but those of the two entities.
bool IsClear(
    const physics::PhysicsWorld& Physics,
    const core::WorldPosition64& From,
    const core::WorldPosition64& To,
    world::EntityId Observer,
    world::EntityId Target
) {
    const core::DVec3 Offset = To.ToDVec3() - From.ToDVec3();
    const f64 Distance = glm::length(Offset);
    if (Distance <= 0.0) {
        return true;
    }
    const physics::RaycastHit Hit = Physics.RaycastClosest({
        .Origin = From,
        .Direction = core::Vec3{Offset / Distance},
        .MaxDistance = Distance,
        .IgnoreEntity1 = Observer,
        .IgnoreEntity2 = Target,
    });
    return !Hit.Hit;
}

// How many colliders (other than those of the two entities) a ray from From to To passes through.
u32 CountWalls(
    const physics::PhysicsWorld& Physics,
    const core::WorldPosition64& From,
    const core::WorldPosition64& To,
    world::EntityId Listener,
    world::EntityId Source
) {
    const core::DVec3 Offset = To.ToDVec3() - From.ToDVec3();
    const f64 Distance = glm::length(Offset);
    if (Distance <= 0.0) {
        return 0;
    }
    std::vector<world::EntityId> Walls;
    for (const physics::RaycastHit& Hit : Physics.RaycastAll({
             .Origin = From,
             .Direction = core::Vec3{Offset / Distance},
             .MaxDistance = Distance,
             .IgnoreEntity1 = Listener,
             .IgnoreEntity2 = Source,
         })) {
        if (std::ranges::find(Walls, Hit.Entity) == Walls.end()) {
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
    const std::vector<Perceivable>& Targets,
    PerceptionRuntimeComponent& Perception
) {
    const physics::PhysicsWorld& Physics = World.GetResource<physics::PhysicsWorld>();
    const f32 CosHalfAngle = std::cos(core::ToRadians(Senses.SightHalfAngleDeg).Value);
    f64 NearestM = static_cast<f64>(Senses.SightRangeM);
    world::EntityId Nearest{};
    core::WorldPosition64 NearestOrigin{};
    for (const Perceivable& Target : Targets) {
        if (Target.Entity == Observer) {
            continue;
        }
        const core::DVec3 Offset = Target.Center.ToDVec3() - Eye.ToDVec3();
        const f64 Distance = glm::length(Offset);
        if (Distance > NearestM || Distance <= 0.0) {
            continue;
        }
        if (glm::dot(core::Vec3{Offset / Distance}, Forward) < CosHalfAngle) {
            continue;
        }
        if (!IsClear(Physics, Eye, Target.Center, Observer, Target.Entity)) {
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
        const world::EntityId Source = World.Resolve(Noise.Source);
        if (Source.IsValid() && Source == Listener) {
            continue;
        }
        const f64 Distance = glm::length(Noise.Position.ToDVec3() - Ears.ToDVec3());
        if (Noise.RangeM <= 0.0f || Distance >= static_cast<f64>(Noise.RangeM)) {
            continue;
        }
        f32 Level = 1.0f - static_cast<f32>(Distance / static_cast<f64>(Noise.RangeM));
        if (Level <= Perception.HeardLevelFraction || Level < Senses.HearingThresholdFraction) {
            continue;
        }
        const u32 Walls = CountWalls(Physics, Noise.Position, Ears, Listener, Source);
        Level *= std::pow(Senses.WallPassFraction, static_cast<f32>(Walls));
        if (Level <= Perception.HeardLevelFraction || Level < Senses.HearingThresholdFraction) {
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
    World.Each<PerceptionComponent, PerceptionRuntimeComponent, world::GlobalTransformComponent>(
        [&](world::EntityId Entity,
            const PerceptionComponent& Senses,
            PerceptionRuntimeComponent& Perception,
            const world::GlobalTransformComponent& Place) {
            const core::WorldPosition64 Eye = Raised(Place.Position, Senses.EyeHeightM);
            See(World, Entity, Senses, Eye, Place.GetForward(), Targets, Perception);
            Hear(World, Entity, Senses, Eye, Noises, Perception);
        }
    );
}

}  // namespace

core::Result<void> AddPerceptionSystems(world::SystemScheduler& Systems) {
    return Systems.AddSystem(
        world::MakeSystem({.Name = "ai.perceive", .Stage = world::SystemStage::PostPhysics}, &Perceive, AiWrite)
    );
}

}  // namespace plana::ai
