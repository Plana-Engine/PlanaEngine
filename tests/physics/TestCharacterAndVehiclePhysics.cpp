#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "TestGpu.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "plana/core/Log.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/physics/VehicleComponents.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/TuningStore.h"
#include "plana/world/World.h"

// Engine character, camera-rig and vehicle physics, run without any game rules: the vehicle scenes here are engine
// scenes, and the car is driven by writing its VehicleComponent inputs the way a game module would.

namespace {

constexpr std::string_view ShowcaseScene = PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json";

[[nodiscard]] plana::runtime::RuntimeConfig MakeHeadlessConfig(const char* InstanceName, std::string_view ScenePath) {
    plana::runtime::RuntimeConfig Config = plana::test::MakeHeadlessConfig(InstanceName, ScenePath);
    Config.WorkerThreads = 2;
    return Config;
}

// On-foot input for the 1,000-tick replay; the car's inputs are written by DriveShowcaseCoupe on the same ticks.
[[nodiscard]] std::vector<plana::platform::InputFrame> BuildDeterministic1000FrameScript() {
    using namespace plana;

    std::vector<platform::InputFrame> Script(1000);
    for (usize Index = 0; Index < Script.size(); ++Index) {
        platform::InputFrame& Frame = Script[Index];
        Frame.Tick = Index;
        Frame.DeltaSec = 1.0f / 60.0f;

        if (Index < 35u) {
            // Settle, look slightly right and jump on tick 10.
            Frame.LookDelta = core::Vec2{0.6f, -0.1f};
            if (Index == 10u) {
                Frame.SetKeyDown(platform::KeyCode::Space, true);
            }
        } else if (Index >= 120u && Index < 300u) {
            // Walk forward with a slight curve.
            Frame.MoveAxis = core::Vec2{0.2f, 1.0f};
        } else if (Index >= 795u && Index < 940u) {
            // Sprint and curve.
            Frame.MoveAxis = core::Vec2{0.35f, 1.0f};
            Frame.SetKeyDown(platform::KeyCode::LeftShift, true);
        } else if (Index >= 940u) {
            // Crouch to rest.
            Frame.SetKeyDown(platform::KeyCode::LeftControl, true);
        }
    }
    return Script;
}

// The car's inputs for one replay tick: full throttle, a handbrake drift, counter-steer, then braking to a stop.
void DriveShowcaseCoupe(plana::world::World& WorldRef, plana::world::EntityId Coupe, plana::usize Tick) {
    plana::physics::VehicleComponent& Vehicle = *WorldRef.TryGet<plana::physics::VehicleComponent>(Coupe);
    Vehicle.ThrottleInput = 0.0f;
    Vehicle.BrakeInput = 0.0f;
    Vehicle.SteerInput = 0.0f;
    Vehicle.HandbrakeInput = false;
    if (Tick < 60u) {
        return;
    }
    if (Tick < 360u) {
        Vehicle.ThrottleInput = 1.0f;
        if (Tick >= 220u && Tick < 260u) {
            Vehicle.SteerInput = -0.18f;
        }
    } else if (Tick < 470u) {
        Vehicle.ThrottleInput = 0.78f;
        Vehicle.SteerInput = 0.88f;
        Vehicle.HandbrakeInput = true;
    } else if (Tick < 540u) {
        Vehicle.ThrottleInput = 0.55f;
        Vehicle.SteerInput = -0.5f;
    } else if (Tick < 760u) {
        Vehicle.BrakeInput = 1.0f;
        Vehicle.HandbrakeInput = true;
    } else {
        Vehicle.HandbrakeInput = true;
        WorldRef.SendRequest(plana::physics::VehicleParkingBrakeRequest{.Target = WorldRef.MakeRef(Coupe)});
    }
}

}  // namespace

TEST_CASE(
    "1000-frame headless deterministic character + vehicle + collision replay (0.0 error)",
    "[physics][determinism][vehicle]"
) {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    const std::vector<platform::InputFrame> Script = BuildDeterministic1000FrameScript();
    REQUIRE(Script.size() == 1000u);

    const auto RunInstance = [&](const char* Name, runtime::Runtime& OutEngine) {
        runtime::RuntimeConfig Config = MakeHeadlessConfig(Name, ShowcaseScene);
        Config.RandomSeed = 0x504C414E415F4D34ULL;
        Config.WorkerThreads = 4;

        REQUIRE(OutEngine.Initialize(Config));
        world::World& WorldRef = OutEngine.GetWorld();
        const world::EntityId Coupe = WorldRef.FindEntityByName("TestCoupe");
        REQUIRE(Coupe.IsValid());
        for (usize Tick = 0; Tick < Script.size(); ++Tick) {
            DriveShowcaseCoupe(WorldRef, Coupe, Tick);
            OutEngine.GetPlatform().InjectInput(Script[Tick]);
            REQUIRE(OutEngine.StepFrame());
        }
    };

    runtime::Runtime EngineA;
    runtime::Runtime EngineB;
    RunInstance("plana-det-A", EngineA);
    RunInstance("plana-det-B", EngineB);

    const world::World& WorldA = EngineA.GetWorld();
    const world::World& WorldB = EngineB.GetWorld();
    const std::vector<world::EntityId> EntitiesA = WorldA.GetAliveEntitiesSorted();
    const std::vector<world::EntityId> EntitiesB = WorldB.GetAliveEntitiesSorted();
    REQUIRE(EntitiesA.size() == EntitiesB.size());

    // Sanity check that the scenario actually drove the car and walked the player.
    const world::EntityId CoupeA = WorldA.FindEntityByName("TestCoupe");
    const world::EntityId HeroA = WorldA.FindEntityByName("VrmHeroine");
    REQUIRE(CoupeA.IsValid());
    REQUIRE(HeroA.IsValid());
    CHECK(
        WorldA.TryGet<world::TransformComponent>(CoupeA)->Position.DistanceSquaredTo(
            core::WorldPosition64{-2.75, 0.66, -5.3}
        ) > 16.0
    );
    CHECK(
        WorldA.TryGet<world::TransformComponent>(HeroA)->Position.DistanceSquaredTo(
            core::WorldPosition64{-0.82, 0.0, 0.0}
        ) > 4.0
    );

    f64 MaxPositionError = 0.0;
    f32 MaxRotationError = 0.0f;
    f32 MaxVelocityError = 0.0f;

    for (usize Index = 0; Index < EntitiesA.size(); ++Index) {
        const world::EntityId EntityA = EntitiesA[Index];
        const world::EntityId EntityB = EntitiesB[Index];
        REQUIRE(EntityA == EntityB);

        const auto* TransformA = WorldA.TryGet<world::TransformComponent>(EntityA);
        const auto* TransformB = WorldB.TryGet<world::TransformComponent>(EntityB);
        REQUIRE((TransformA != nullptr) == (TransformB != nullptr));
        if (TransformA != nullptr && TransformB != nullptr) {
            MaxPositionError = std::max(MaxPositionError, std::abs(TransformA->Position.X - TransformB->Position.X));
            MaxPositionError = std::max(MaxPositionError, std::abs(TransformA->Position.Y - TransformB->Position.Y));
            MaxPositionError = std::max(MaxPositionError, std::abs(TransformA->Position.Z - TransformB->Position.Z));

            MaxRotationError = std::max(MaxRotationError, std::abs(TransformA->Rotation.w - TransformB->Rotation.w));
            MaxRotationError = std::max(MaxRotationError, std::abs(TransformA->Rotation.x - TransformB->Rotation.x));
            MaxRotationError = std::max(MaxRotationError, std::abs(TransformA->Rotation.y - TransformB->Rotation.y));
            MaxRotationError = std::max(MaxRotationError, std::abs(TransformA->Rotation.z - TransformB->Rotation.z));
        }

        const auto* RigidBodyA = WorldA.TryGet<physics::RigidBodyComponent>(EntityA);
        const auto* RigidBodyB = WorldB.TryGet<physics::RigidBodyComponent>(EntityB);
        if (RigidBodyA != nullptr && RigidBodyB != nullptr) {
            const core::Vec3 LinearDifference = glm::abs(RigidBodyA->LinearVelocity - RigidBodyB->LinearVelocity);
            const core::Vec3 AngularDifference =
                glm::abs(RigidBodyA->AngularVelocityRad - RigidBodyB->AngularVelocityRad);
            MaxVelocityError = std::max(
                {MaxVelocityError,
                 LinearDifference.x,
                 LinearDifference.y,
                 LinearDifference.z,
                 AngularDifference.x,
                 AngularDifference.y,
                 AngularDifference.z}
            );
        }

        const auto* VehicleA = WorldA.TryGet<physics::VehicleRuntimeComponent>(EntityA);
        const auto* VehicleB = WorldB.TryGet<physics::VehicleRuntimeComponent>(EntityB);
        if (VehicleA != nullptr && VehicleB != nullptr) {
            CHECK(VehicleA->SpeedKmh == VehicleB->SpeedKmh);
            CHECK(VehicleA->EngineRpm == VehicleB->EngineRpm);
            CHECK(VehicleA->CurrentGear == VehicleB->CurrentGear);
            for (usize WheelIndex = 0; WheelIndex < 4u; ++WheelIndex) {
                CHECK(VehicleA->Wheels[WheelIndex].SpinAngleRad == VehicleB->Wheels[WheelIndex].SpinAngleRad);
            }
        }

        const auto* CharacterA = WorldA.TryGet<physics::CharacterControllerRuntimeComponent>(EntityA);
        const auto* CharacterB = WorldB.TryGet<physics::CharacterControllerRuntimeComponent>(EntityB);
        if (CharacterA != nullptr && CharacterB != nullptr) {
            CHECK(CharacterA->State == CharacterB->State);
            CHECK(CharacterA->Velocity == CharacterB->Velocity);
            CHECK(CharacterA->HorizontalSpeedMps == CharacterB->HorizontalSpeedMps);
        }
    }

    CHECK(MaxPositionError == 0.0);
    CHECK(MaxRotationError == 0.0f);
    CHECK(MaxVelocityError == 0.0f);

    EngineA.Shutdown();
    EngineB.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("Vehicle and character scene physics debug draw renders without validation errors", "[physics][render]") {
    using namespace plana;

    runtime::RuntimeConfig Config = MakeHeadlessConfig("plana-physics-debug-draw", ShowcaseScene);
    Config.Graphics = runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.Window.Width = 320;
    Config.Window.Height = 240;

    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping physics debug draw render test");
    }

    REQUIRE(Engine.StepFrames(4) == 4ULL);

    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);

    // Enable physics debug draw live and verify debug lines submit cleanly without validation errors.
    std::string PatchError;
    REQUIRE(Engine.GetTuning().PatchFromJson(
        nlohmann::json{
            {"draw_physics_colliders", true},
            {"draw_physics_constraints", true},
        },
        PatchError
    ));
    render::ImageRgba8 DebugCaptured{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(DebugCaptured, true));
    CHECK(TargetRenderer->GetLastFrameStats().DebugLinesSubmitted > 20u);

    const rhi::ValidationStats Value = TargetRenderer->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);

    Engine.Shutdown();
}

TEST_CASE(
    "Physics lifecycle & edge-case guards: collider exclusion, seated character, gear clamp, re-init",
    "[physics][vehicle]"
) {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = plana::test::GetContentDirectory().string()}));
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    // 1. PhysicsWorld Initialize -> Shutdown -> Initialize cycle safety.
    physics::PhysicsWorld Physics;
    REQUIRE(Physics.Initialize(Jobs, &Assets));
    Physics.Shutdown();
    REQUIRE(Physics.Initialize(Jobs, &Assets));

    world::World World;
    physics::PhysicsWorld::RegisterComponents(World);
    Physics.BindWorldLifecycle(World);

    // Static ground floor.
    const world::EntityId Floor = World.CreateEntity("Floor");
    World.AddOrReplace<world::TransformComponent>(Floor).Position = core::WorldPosition64{0.0, -0.5, 0.0};
    auto& FloorCollider = World.AddOrReplace<physics::ColliderComponent>(Floor);
    FloorCollider.Shape = physics::ColliderShapeKind::Box;
    FloorCollider.HalfExtents = core::Vec3{200.0f, 0.5f, 200.0f};

    // Vehicle + Character that ALSO carries a redundant ColliderComponent (mutual-exclusion test).
    const world::EntityId Car = World.CreateEntity("TestCar");
    World.AddOrReplace<world::TransformComponent>(Car).Position = core::WorldPosition64{0.0, 0.70, 0.0};
    World.AddOrReplace<physics::VehicleComponent>(Car);

    const world::EntityId Driver = World.CreateEntity("TestDriver");
    World.AddOrReplace<world::TransformComponent>(Driver).Position = core::WorldPosition64{-1.6, 0.95, 0.0};
    auto& DriverCharacter = World.AddOrReplace<physics::CharacterControllerComponent>(Driver);
    // Redundant ColliderComponent on a CharacterController entity must NOT spawn a duplicate static
    // body or leak on vehicle enter/exit.
    auto& RedundantCollider = World.AddOrReplace<physics::ColliderComponent>(Driver);
    RedundantCollider.Shape = physics::ColliderShapeKind::Capsule;

    for (plana::i32 Tick = 0; Tick < 30; ++Tick) {
        Physics.SyncFromWorld(World, 1.0 / 60.0);
        Physics.Step(World, 1.0 / 60.0);
        Physics.SyncToWorld(World);
    }

    // Floor (1) + Vehicle chassis (1) + Character native inner body (1) = 3 total Jolt bodies (no
    // 4th leaked standalone collider!).
    CHECK(Physics.GetTotalBodyCount() == 3u);

    const core::WorldPosition64 OnFootDriverPosition = World.TryGet<world::TransformComponent>(Driver)->Position;
    physics::RaycastQuery CharacterRay{};
    CharacterRay.Origin = OnFootDriverPosition.Translated(core::Vec3{0.0f, 0.9f, -2.0f});
    CharacterRay.Direction = core::Vec3{0.0f, 0.0f, 1.0f};
    CharacterRay.MaxDistance = 5.0;
    CharacterRay.LayerMask = physics::LayerBit(physics::PhysicsLayer::Character);
    CHECK(Physics.RaycastClosest(CharacterRay).Entity == Driver);

    // Static TriggerSensor volume must fire IsTriggerOverlap contact with active Character inner
    // body!
    const world::EntityId ZoneTrigger = World.CreateEntity("ZoneTrigger");
    World.AddOrReplace<world::TransformComponent>(ZoneTrigger).Position =
        OnFootDriverPosition.Translated(core::Vec3{0.0f, 0.9f, 0.0f});
    auto& TriggerCollider = World.AddOrReplace<physics::ColliderComponent>(ZoneTrigger);
    TriggerCollider.Shape = physics::ColliderShapeKind::Box;
    TriggerCollider.HalfExtents = core::Vec3{1.0f, 1.0f, 1.0f};
    TriggerCollider.IsTrigger = true;

    Physics.SyncFromWorld(World, 1.0 / 60.0);
    Physics.Step(World, 1.0 / 60.0);
    Physics.SyncToWorld(World);
    bool SawCharacterTrigger = false;
    for (const physics::CollisionContactEvent& Contact : Physics.GetLastStepContacts()) {
        if (Contact.IsTriggerOverlap &&
            ((Contact.EntityA == Driver && Contact.EntityB == ZoneTrigger) ||
             (Contact.EntityA == ZoneTrigger && Contact.EntityB == Driver))) {
            SawCharacterTrigger = true;
        }
    }
    CHECK(SawCharacterTrigger);
    REQUIRE(World.DestroyEntity(ZoneTrigger));

    // Verify Inspect() reports live character state ("Grounded"), never "Unknown".
    const nlohmann::json PhysicsInspect = Physics.Inspect();
    REQUIRE(PhysicsInspect["tracked_characters"].get<u64>() == 1u);
    REQUIRE(PhysicsInspect["characters"].size() == 1u);
    CHECK(PhysicsInspect["characters"][0]["state"] == "Grounded");

    // 2. While ExternalControlActive is enabled (e.g. seated in vehicle), native inner body
    // switches to EmptyShape so Character-layer raycasts pass cleanly through without hitting
    // the hidden occupant.
    DriverCharacter.ExternalControlActive = true;
    Physics.SyncFromWorld(World, 1.0 / 60.0);
    Physics.Step(World, 1.0 / 60.0);
    Physics.SyncToWorld(World);
    const core::WorldPosition64 SeatedDriverPosition = World.TryGet<world::TransformComponent>(Driver)->Position;
    CharacterRay.Origin = SeatedDriverPosition.Translated(core::Vec3{0.0f, 0.5f, -3.0f});
    CHECK_FALSE(Physics.RaycastClosest(CharacterRay).Hit);

    auto* CarComponent = World.TryGet<physics::VehicleComponent>(Car);
    REQUIRE(CarComponent != nullptr);
    CarComponent->ThrottleInput = 1.0f;
    for (plana::i32 Tick = 0; Tick < 180; ++Tick) {
        Physics.SyncFromWorld(World, 1.0 / 60.0);
        Physics.Step(World, 1.0 / 60.0);
        Physics.SyncToWorld(World);
    }

    const auto* CarComponentBeforePatch = World.TryGet<physics::VehicleRuntimeComponent>(Car);
    REQUIRE(CarComponentBeforePatch != nullptr);
    CHECK(CarComponentBeforePatch->SpeedKmh > 40.0f);
    CHECK(CarComponentBeforePatch->CurrentGear >= 2);
    const f32 WheelOmegaBefore = CarComponentBeforePatch->Wheels[2].AngularVelocityRad;
    CHECK(std::abs(WheelOmegaBefore) > 5.0f);

    // 3. Live-patch sports_coupe down to a single forward gear while moving fast -> CurrentGear
    // must clamp safely to 1 and wheel angular velocity must survive constraint rebuild!
    physics::VehicleTuningParams SingleSpeed = Physics.GetVehicleTuning().GetProfile("sports_coupe");
    SingleSpeed.ForwardGearRatios = {2.20f};
    Physics.GetVehicleTuning().SetProfile("sports_coupe", SingleSpeed);

    Physics.SyncFromWorld(World, 1.0 / 60.0);
    Physics.Step(World, 1.0 / 60.0);
    Physics.SyncToWorld(World);

    const auto* CarComponentAfterPatch = World.TryGet<physics::VehicleRuntimeComponent>(Car);
    REQUIRE(CarComponentAfterPatch != nullptr);
    CHECK(CarComponentAfterPatch->CurrentGear == 1);
    CHECK(std::abs(CarComponentAfterPatch->Wheels[2].AngularVelocityRad) > 2.0f);

    REQUIRE(World.DestroyEntity(Driver));
    Physics.SyncFromWorld(World, 1.0 / 60.0);
    Physics.Step(World, 1.0 / 60.0);
    Physics.SyncToWorld(World);
    CHECK(Physics.GetTotalBodyCount() == 2u);

    // 4. Bidirectional WorldLifecycleSubscription safety: both subscriber-first and World-first
    // destruction orders must detach cleanly with zero dangling callbacks.
    {
        auto ScopedPhysics = std::make_unique<physics::PhysicsWorld>();
        ScopedPhysics->BindWorldLifecycle(World);
        ScopedPhysics.reset();
        const world::EntityId Ephemeral = World.CreateEntity("AfterPhysicsDeath");
        CHECK(World.DestroyEntity(Ephemeral));
    }
    {
        auto ScopedWorld = std::make_unique<world::World>();
        physics::PhysicsWorld OutlivingPhysics;
        OutlivingPhysics.BindWorldLifecycle(*ScopedWorld);
        ScopedWorld.reset();
    }

    Physics.Shutdown();
    Assets.Shutdown();
    Jobs.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("Parked vehicles settle onto 4 wheels and sleep without rattling or lateral creep", "[physics][vehicle]") {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeHeadlessConfig("plana-parked-vehicle-sleep", ShowcaseScene)));
    REQUIRE(Engine.StepFrames(120) == 120ULL);

    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId VehicleEntity = WorldRef.FindEntityByName("TestCoupe");
    REQUIRE(VehicleEntity.IsValid());

    const auto* Vehicle = WorldRef.TryGet<physics::VehicleRuntimeComponent>(VehicleEntity);
    const auto* RigidBody = WorldRef.TryGet<physics::RigidBodyComponent>(VehicleEntity);
    const auto* Transform = WorldRef.TryGet<world::TransformComponent>(VehicleEntity);
    REQUIRE(Vehicle != nullptr);
    REQUIRE(RigidBody != nullptr);
    REQUIRE(Transform != nullptr);

    CHECK(Vehicle->ParkingBrakeEngaged);
    CHECK(Vehicle->GroundedWheelCount == 4u);
    CHECK(glm::length(RigidBody->LinearVelocity) < 0.01f);
    CHECK(glm::length(RigidBody->AngularVelocityRad) < 0.01f);

    const core::WorldPosition64 SettledPosition = Transform->Position;
    REQUIRE(Engine.StepFrames(120) == 120ULL);

    CHECK(Vehicle->GroundedWheelCount == 4u);
    CHECK(glm::length(RigidBody->LinearVelocity) < 0.001f);
    CHECK(glm::length(RigidBody->AngularVelocityRad) < 0.001f);
    CHECK(Transform->Position.DistanceTo(SettledPosition) < 0.001);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
