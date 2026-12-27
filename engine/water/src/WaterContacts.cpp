#include <algorithm>
#include <optional>
#include <utility>

#include "WaterWriteKey.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/water/Water.h"
#include "plana/water/WaterContactComponents.h"
#include "plana/world/Components.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace plana::water {

const core::TypeDescriptor& WaterSplashComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<WaterSplashComponent>("What appears where a body drops into this water")
            .Field("Prefab", &WaterSplashComponent::Prefab)
            .Describe("Spawned at the surface; it must remove itself, as a ParticleEffect that plays once does")
            .Field("MinDropSpeedMps", &WaterSplashComponent::MinDropSpeedMps)
            .Describe("A body that falls slower than this makes waves only")
            .AtLeast(0.0)
            .Build();
    return Descriptor;
}

namespace {

using ContactsWorld = world::SystemWorld<
    world::Reads<
        RiverRuntimeComponent,
        StillWaterComponent,
        SeaComponent,
        SeaRuntimeComponent,
        SeaShoreRuntimeComponent,
        WaterSplashComponent,
        world::GlobalTransformComponent,
        physics::RigidBodyComponent,
        physics::RagdollRuntimeComponent,
        physics::CharacterControllerComponent,
        physics::CharacterControllerRuntimeComponent,
        physics::PhysicsWorld,
        world::FixedTime>,
    world::Writes<WaterContacts>,
    world::Sends<>,
    world::Takes<>>;

struct MovingBody {
    core::WorldPosition64 Center{};
    core::Vec3 VelocityMps{0.0f, 0.0f, 0.0f};
    f32 HalfWidthM = 0.0f;
    f32 HalfHeightM = 0.0f;
    bool Splashes = true;
};

[[nodiscard]] std::vector<MovingBody> FindMovingBodies(const ContactsWorld& World) {
    std::vector<MovingBody> Bodies;
    std::vector<physics::BodyBounds> Parts;
    const auto AddBodiesOf = [&](world::EntityId Entity) {
        World.GetResource<physics::PhysicsWorld>().FindBodyBounds(Entity, Parts);
        bool IsFirst = true;
        for (const physics::BodyBounds& Bounds : Parts) {
            Bodies.push_back({
                .Center = Bounds.Center,
                .VelocityMps = Bounds.LinearVelocityMps,
                .HalfWidthM = 0.5f * (Bounds.HalfExtentsM.x + Bounds.HalfExtentsM.z),
                .HalfHeightM = Bounds.HalfExtentsM.y,
                .Splashes = std::exchange(IsFirst, false),
            });
        }
    };
    World.Each<physics::RigidBodyComponent>([&](world::EntityId Entity, const physics::RigidBodyComponent& Body) {
        if (Body.MotionKind != physics::BodyMotionKind::Static) {
            AddBodiesOf(Entity);
        }
    });
    World.Each<physics::RagdollRuntimeComponent>([&](world::EntityId Entity,
                                                     const physics::RagdollRuntimeComponent& Ragdoll) {
        if (Ragdoll.IsPhysicsActive()) {
            AddBodiesOf(Entity);
        }
    });
    World.Each<
        physics::CharacterControllerComponent,
        physics::CharacterControllerRuntimeComponent,
        world::GlobalTransformComponent>([&](world::EntityId Entity,
                                             const physics::CharacterControllerComponent& Character,
                                             const physics::CharacterControllerRuntimeComponent& Motion,
                                             const world::GlobalTransformComponent& Feet) {
        if (const auto* const Ragdoll = World.TryGet<physics::RagdollRuntimeComponent>(Entity);
            Ragdoll != nullptr && Ragdoll->IsPhysicsActive()) {
            return;
        }
        const f32 HalfHeightM = Character.CapsuleRadiusM +
            (Motion.UsingCrouchShape ? Character.CrouchCylinderHalfHeightM : Character.StandingCylinderHalfHeightM);
        Bodies.push_back({
            .Center = Feet.Position.Translated(core::Vec3{0.0f, HalfHeightM, 0.0f}),
            .VelocityMps = Motion.VelocityMps,
            // Legs are thinner than the capsule around them.
            .HalfWidthM = 0.5f * Character.CapsuleRadiusM,
            .HalfHeightM = HalfHeightM,
        });
    });
    return Bodies;
}

void Splash(ContactsWorld& World, const MovingBody& Body, const WaterInfo& Water, f32 DeltaSec) {
    const auto* const Splash = World.TryGet<WaterSplashComponent>(Water.Water);
    const f64 BottomY = Body.Center.Y - static_cast<f64>(Body.HalfHeightM);
    const f64 BottomBeforeY = BottomY - static_cast<f64>(Body.VelocityMps.y * DeltaSec);
    if (!Body.Splashes || Splash == nullptr || !Splash->Prefab.IsSet() || BottomBeforeY < Water.Surface.Y ||
        -Body.VelocityMps.y < Splash->MinDropSpeedMps) {
        return;
    }
    World.GetCommands().SpawnPrefab(Splash->Prefab, {.Position = Water.Surface});
}

void RecordWaterContacts(ContactsWorld& World) {
    const world::FixedTime& Time = World.GetResource<world::FixedTime>();
    WaterStep Step{.Tick = Time.Tick, .DeltaSec = Time.DeltaSec};
    for (const MovingBody& Body : FindMovingBodies(World)) {
        const std::optional<WaterInfo> Water = FindWater(World, Body.Center);
        const f64 HalfHeightM = static_cast<f64>(Body.HalfHeightM);
        if (!Water || Body.Center.Y - HalfHeightM >= Water->Surface.Y ||
            Body.Center.Y + HalfHeightM <= Water->Surface.Y - static_cast<f64>(Body.HalfWidthM)) {
            continue;
        }
        Splash(World, Body, *Water, Time.DeltaSec);
        // What drifts with the water leaves it smooth.
        const core::Vec3 MovedM = (Body.VelocityMps - Water->VelocityMps) * Time.DeltaSec;
        constexpr f32 StillM = 0.0002f;
        if (glm::length(MovedM) < StillM) {
            continue;
        }
        Step.Contacts.push_back({
            .Center = Body.Center,
            .MovedM = MovedM,
            .WaterVelocityMps = Water->VelocityMps,
            .SurfaceY = Water->Surface.Y,
            .HalfWidthM = Body.HalfWidthM,
            .HalfHeightM = Body.HalfHeightM,
        });
    }

    std::vector<WaterStep>& Steps = World.GetResource<WaterContacts>().RecentSteps;
    if (Steps.size() == WaterContacts::MaxSteps) {
        Steps.erase(Steps.begin());
    }
    Steps.push_back(std::move(Step));
}

}  // namespace

core::Result<void> AddWaterContactSystems(world::SystemScheduler& Systems, world::World& TargetWorld) {
    TargetWorld.SetResource(WaterContacts{});
    return Systems.AddSystem(
        world::MakeSystem(
            {.Name = "water.record_contacts", .Stage = world::SystemStage::Animation},
            &RecordWaterContacts,
            WaterWrite
        )
    );
}

}  // namespace plana::water
