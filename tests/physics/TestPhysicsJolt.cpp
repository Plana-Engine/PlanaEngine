#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <nlohmann/json.hpp>
#include <string>

#include "TestConsoleSilence.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/physics/SurfaceType.h"
#include "plana/physics/VehicleComponents.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

TEST_CASE("Jolt JPH_DOUBLE_PRECISION large-world collision, raycasts, sweeps, and SurfaceType", "[physics]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);

    plana::world::World SimWorld;
    plana::physics::PhysicsWorld::RegisterComponents(SimWorld);

    plana::physics::PhysicsWorld Physics;
    REQUIRE(Physics.Initialize(Jobs));
    REQUIRE(plana::physics::PhysicsWorld::IsDoublePrecision());
    Physics.BindWorldLifecycle(SimWorld);

    // Anchor test arena at 50 km open-world coordinates where float32 loses sub-centimeter
    // precision.
    const plana::core::WorldPosition64 BaseAnchor{50000.0, 100.0, -50000.0};

    // Static asphalt ground slab (top surface at Y = 100.0).
    const plana::world::EntityId Ground = SimWorld.CreateEntity("AsphaltFloor");
    {
        auto& Transform = SimWorld.AddOrReplace<plana::world::TransformComponent>(Ground);
        Transform.Position = plana::core::WorldPosition64{BaseAnchor.X, BaseAnchor.Y - 0.5, BaseAnchor.Z};
        auto& Column = SimWorld.AddOrReplace<plana::physics::ColliderComponent>(Ground);
        Column.Shape = plana::physics::ColliderShapeKind::Box;
        Column.HalfExtents = plana::core::Vec3{25.0f, 0.5f, 25.0f};
        Column.Surface = plana::physics::SurfaceType::Asphalt;
    }

    // Dynamic metal crate dropped from Y = 104.0 (half-height 0.5 -> should settle near Y = 100.5).
    const plana::world::EntityId Crate = SimWorld.CreateEntity("DroppedCrate");
    {
        auto& Transform = SimWorld.AddOrReplace<plana::world::TransformComponent>(Crate);
        Transform.Position = plana::core::WorldPosition64{BaseAnchor.X, BaseAnchor.Y + 4.0, BaseAnchor.Z};
        auto& RigidBody = SimWorld.AddOrReplace<plana::physics::RigidBodyComponent>(Crate);
        RigidBody.MotionKind = plana::physics::BodyMotionKind::Dynamic;
        RigidBody.MassKg = 40.0f;
        auto& Column = SimWorld.AddOrReplace<plana::physics::ColliderComponent>(Crate);
        Column.Shape = plana::physics::ColliderShapeKind::Box;
        Column.HalfExtents = plana::core::Vec3{0.5f, 0.5f, 0.5f};
        Column.Surface = plana::physics::SurfaceType::Metal;
    }

    constexpr plana::f64 DeltaSec = 1.0 / 60.0;
    bool ObservedImpactContact = false;
    for (plana::i32 Tick = 0; Tick < 180; ++Tick) {
        Physics.SyncFromWorld(SimWorld, DeltaSec);
        Physics.Step(SimWorld, DeltaSec);
        Physics.SyncToWorld(SimWorld);
        if (!Physics.GetLastStepContacts().empty()) {
            const auto& Ev = Physics.GetLastStepContacts().front();
            if ((Ev.SurfaceA == plana::physics::SurfaceType::Asphalt &&
                 Ev.SurfaceB == plana::physics::SurfaceType::Metal) ||
                (Ev.SurfaceB == plana::physics::SurfaceType::Asphalt &&
                 Ev.SurfaceA == plana::physics::SurfaceType::Metal)) {
                ObservedImpactContact = true;
            }
        }
    }

    REQUIRE(ObservedImpactContact);

    const auto* CrateTransform = SimWorld.TryGet<plana::world::TransformComponent>(Crate);
    REQUIRE(CrateTransform != nullptr);
    CHECK(CrateTransform->Position.X == Catch::Approx(BaseAnchor.X).margin(0.01));
    CHECK(CrateTransform->Position.Y == Catch::Approx(BaseAnchor.Y + 0.5).margin(0.02));
    CHECK(CrateTransform->Position.Z == Catch::Approx(BaseAnchor.Z).margin(0.01));

    // Downward raycast from Y = 110 hits top of crate first (Metal) at Y ~= 101.0.
    plana::physics::RaycastQuery RayQ{};
    RayQ.Origin = plana::core::WorldPosition64{BaseAnchor.X, BaseAnchor.Y + 10.0, BaseAnchor.Z};
    RayQ.Direction = plana::core::Vec3{0.0f, -1.0f, 0.0f};
    RayQ.MaxDistance = 20.0;

    const plana::physics::RaycastHit HitCrate = Physics.RaycastClosest(RayQ);
    REQUIRE(HitCrate.Hit);
    CHECK(HitCrate.Entity == Crate);
    CHECK(HitCrate.Surface == plana::physics::SurfaceType::Metal);
    CHECK(HitCrate.Position.Y == Catch::Approx(BaseAnchor.Y + 1.0).margin(0.03));

    // Ignoring the crate hits the Asphalt floor at Y = 100.0.
    RayQ.IgnoreEntity1 = Crate;
    const plana::physics::RaycastHit HitFloor = Physics.RaycastClosest(RayQ);
    REQUIRE(HitFloor.Hit);
    CHECK(HitFloor.Entity == Ground);
    CHECK(HitFloor.Surface == plana::physics::SurfaceType::Asphalt);
    CHECK(HitFloor.Position.Y == Catch::Approx(BaseAnchor.Y).margin(0.01));

    // Sphere sweep toward the crate detects collision prior to full travel.
    plana::physics::SphereSweepQuery SweepQ{};
    SweepQ.Start = plana::core::WorldPosition64{BaseAnchor.X - 3.0, BaseAnchor.Y + 0.5, BaseAnchor.Z};
    SweepQ.End = plana::core::WorldPosition64{BaseAnchor.X + 3.0, BaseAnchor.Y + 0.5, BaseAnchor.Z};
    SweepQ.Radius = 0.25f;
    const plana::physics::SweepHit SweepResult = Physics.SweepSphereClosest(SweepQ);
    REQUIRE(SweepResult.Hit);
    CHECK(SweepResult.Entity == Crate);
    CHECK(SweepResult.Fraction < 0.5);

    // Emit debug draw lines into DebugDrawBuffer and verify non-empty output.
    plana::physics::PhysicsDebugDrawSettings DebugSettings{};
    DebugSettings.DrawColliders = true;
    DebugSettings.DrawVelocities = true;
    Physics.EmitDebugDraw(SimWorld, SimWorld.GetDebugDraw(), BaseAnchor, DebugSettings);
    CHECK(SimWorld.GetDebugDraw().GetLineCount() >= 24);

    // Live patch SurfaceMaterialTable and Inspect JSON telemetry.
    std::string SurfError;
    REQUIRE(
        Physics.GetSurfaces().PatchFromJson(nlohmann::json{{"Asphalt", {{"tire_grip_multiplier", 1.25f}}}}, SurfError)
    );
    CHECK(Physics.GetSurfaces().Get(plana::physics::SurfaceType::Asphalt).TireGripMultiplier == Catch::Approx(1.25f));

    const nlohmann::json Inspected = Physics.Inspect();
    CHECK(Inspected["initialized"] == true);
    CHECK(Inspected["double_precision"] == true);
    CHECK(Inspected["total_bodies"] == 2);

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("Multi-instance PhysicsWorld concurrent isolation", "[physics][multiinstance]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::core::JobSystem JobsA;
    plana::core::JobSystem JobsB;
    JobsA.Initialize(2);
    JobsB.Initialize(2);

    plana::world::World WorldA;
    plana::world::World WorldB;
    plana::physics::PhysicsWorld::RegisterComponents(WorldA);
    plana::physics::PhysicsWorld::RegisterComponents(WorldB);

    plana::physics::PhysicsWorld PhysicsA;
    plana::physics::PhysicsWorld PhysicsB;
    REQUIRE(PhysicsA.Initialize(JobsA));
    REQUIRE(PhysicsB.Initialize(JobsB));
    PhysicsB.SetGravity(plana::core::Vec3{0.0f, 0.0f, 0.0f});

    const auto SpawnBall = [](plana::world::World& TargetWorld) {
        const plana::world::EntityId Ball = TargetWorld.CreateEntity("Ball");
        auto& Transform = TargetWorld.AddOrReplace<plana::world::TransformComponent>(Ball);
        Transform.Position = plana::core::WorldPosition64{0.0, 10.0, 0.0};
        auto& RigidBody = TargetWorld.AddOrReplace<plana::physics::RigidBodyComponent>(Ball);
        RigidBody.MotionKind = plana::physics::BodyMotionKind::Dynamic;
        auto& Column = TargetWorld.AddOrReplace<plana::physics::ColliderComponent>(Ball);
        Column.Shape = plana::physics::ColliderShapeKind::Sphere;
        Column.Radius = 0.5f;
        return Ball;
    };

    const plana::world::EntityId BallA = SpawnBall(WorldA);
    const plana::world::EntityId BallB = SpawnBall(WorldB);

    constexpr plana::f64 DeltaSec = 1.0 / 60.0;
    for (plana::i32 Tick = 0; Tick < 60; ++Tick) {
        PhysicsA.SyncFromWorld(WorldA, DeltaSec);
        PhysicsB.SyncFromWorld(WorldB, DeltaSec);
        PhysicsA.Step(WorldA, DeltaSec);
        PhysicsB.Step(WorldB, DeltaSec);
        PhysicsA.SyncToWorld(WorldA);
        PhysicsB.SyncToWorld(WorldB);
    }

    CHECK(WorldA.TryGet<plana::world::TransformComponent>(BallA)->Position.Y < 6.0);
    CHECK(WorldB.TryGet<plana::world::TransformComponent>(BallB)->Position.Y == Catch::Approx(10.0).margin(1e-5));

    PhysicsA.Shutdown();
    PhysicsB.Shutdown();
    JobsA.Shutdown();
    JobsB.Shutdown();
}

TEST_CASE(
    "4-wheel Jolt vehicle acceleration, visual wheel sync, handbrake drift, and live tuning",
    "[physics][vehicle]"
) {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR}));

    core::JobSystem Jobs;
    Jobs.Initialize(2);

    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);

    physics::PhysicsWorld Physics;
    REQUIRE(Physics.Initialize(Jobs));
    Physics.BindWorldLifecycle(SimWorld);

    std::string Error;
    REQUIRE(Physics.GetSurfaces().LoadFromFile(Vfs, "engine://config/physics_surfaces.json", Error));
    REQUIRE(Physics.GetVehicleTuning().LoadFromFile(Vfs, "engine://config/vehicle_tuning.json", Error));

    // Wide asphalt test pad.
    const world::EntityId Track = SimWorld.CreateEntity("AsphaltTrack");
    auto& TrackTransform = SimWorld.AddOrReplace<world::TransformComponent>(Track);
    TrackTransform.Position = core::WorldPosition64{0.0, -0.5, 0.0};
    auto& TrackCollider = SimWorld.AddOrReplace<physics::ColliderComponent>(Track);
    TrackCollider.Shape = physics::ColliderShapeKind::Box;
    TrackCollider.HalfExtents = core::Vec3{400.0f, 0.5f, 400.0f};
    TrackCollider.Surface = physics::SurfaceType::Asphalt;

    // 4-wheel sports coupe + 1 visual front-left wheel entity.
    const world::EntityId Coupe = SimWorld.CreateEntity("SportsCoupe");
    auto& CoupeTransform = SimWorld.AddOrReplace<world::TransformComponent>(Coupe);
    CoupeTransform.Position = core::WorldPosition64{0.0, 0.70, 0.0};
    SimWorld.AddOrReplace<physics::RigidBodyComponent>(Coupe).MotionKind = physics::BodyMotionKind::Dynamic;
    auto& Vehicle = SimWorld.AddOrReplace<physics::VehicleComponent>(Coupe);
    Vehicle.TuningProfile = "sports_coupe";

    const world::EntityId WheelFl = SimWorld.CreateEntity("WheelFL");
    SimWorld.AddOrReplace<world::TransformComponent>(WheelFl);
    auto& WheelVisual = SimWorld.AddOrReplace<physics::VehicleWheelVisualComponent>(WheelFl);
    WheelVisual.Vehicle = world::EntityRef{.Id = SimWorld.GetUuid(Coupe)};
    WheelVisual.WheelIndex = 0u;

    constexpr f64 DeltaSec = 1.0 / 60.0;

    // 1. Settle suspension on asphalt for 45 ticks.
    for (plana::i32 Tick = 0; Tick < 45; ++Tick) {
        Physics.SyncFromWorld(SimWorld, DeltaSec);
        Physics.Step(SimWorld, DeltaSec);
        Physics.SyncToWorld(SimWorld);
    }
    const auto* VehicleRunPtr = SimWorld.TryGet<physics::VehicleRuntimeComponent>(Coupe);
    REQUIRE(VehicleRunPtr != nullptr);
    const physics::VehicleRuntimeComponent& VehicleRun = *VehicleRunPtr;
    CHECK(VehicleRun.GroundedWheelCount == 4u);
    CHECK(VehicleRun.DominantSurface == physics::SurfaceType::Asphalt);
    CHECK(WheelVisual.Vehicle.Entity == Coupe);  // cache resolved from the saved Uuid

    // 2. Accelerate straight at full throttle -> verify zero-delay gear 1 launch!
    Vehicle.ThrottleInput = 1.0f;
    Physics.SyncFromWorld(SimWorld, DeltaSec);
    Physics.Step(SimWorld, DeltaSec);
    Physics.SyncToWorld(SimWorld);
    CHECK(VehicleRun.CurrentGear == 1);
    CHECK(VehicleRun.ForwardSpeedMps > 0.0f);

    for (plana::i32 Tick = 1; Tick < 150; ++Tick) {
        Physics.SyncFromWorld(SimWorld, DeltaSec);
        Physics.Step(SimWorld, DeltaSec);
        Physics.SyncToWorld(SimWorld);
    }
    const f32 SpeedBeforePatchKmh = VehicleRun.SpeedKmh;
    CHECK(SpeedBeforePatchKmh > 60.0f);
    CHECK(VehicleRun.CurrentGear >= 1);
    CHECK(VehicleRun.Wheels[0].AngularVelocityRad > 15.0f);
    CHECK(SimWorld.TryGet<world::TransformComponent>(Coupe)->Position.Z > 25.0);
    CHECK(
        SimWorld.TryGet<world::TransformComponent>(WheelFl)->Position.Z >
        SimWorld.TryGet<world::TransformComponent>(Coupe)->Position.Z
    );

    // 3. Zero-restart Live Tuning patch mid-drive (boost engine torque) without losing momentum!
    const f64 PositionZBeforePatch = SimWorld.TryGet<world::TransformComponent>(Coupe)->Position.Z;
    REQUIRE(Physics.GetVehicleTuning().PatchFromJson(nlohmann::json{{"max_engine_torque_nm", 900.0f}}, Error));
    Physics.SyncFromWorld(SimWorld, DeltaSec);
    Physics.Step(SimWorld, DeltaSec);
    Physics.SyncToWorld(SimWorld);
    CHECK(SimWorld.TryGet<world::TransformComponent>(Coupe)->Position.Z > PositionZBeforePatch);
    CHECK(VehicleRun.SpeedKmh >= SpeedBeforePatchKmh * 0.98f);

    // 4. Initiate high-speed cornering handbrake drift (SteerInput = +1.0 = Right = -X in RH +Z
    // forward) -> rear lateral slip rises cleanly without rollover and car turns toward -X!
    const f64 PositionXBeforeRightTurn = SimWorld.TryGet<world::TransformComponent>(Coupe)->Position.X;
    Vehicle.SteerInput = 1.0f;
    Vehicle.HandbrakeInput = true;
    Vehicle.ThrottleInput = 0.7f;
    bool ObservedDrift = false;
    for (plana::i32 Tick = 0; Tick < 60; ++Tick) {
        Physics.SyncFromWorld(SimWorld, DeltaSec);
        Physics.Step(SimWorld, DeltaSec);
        Physics.SyncToWorld(SimWorld);
        if (VehicleRun.IsDrifting) {
            ObservedDrift = true;
        }
        const core::Vec3 UpVector =
            SimWorld.TryGet<world::TransformComponent>(Coupe)->Rotation * core::Vec3{0.0f, 1.0f, 0.0f};
        CHECK(UpVector.y > 0.5f);  // Never flips/rolls over during aggressive drift
    }
    CHECK(ObservedDrift);
    CHECK(SimWorld.TryGet<world::TransformComponent>(Coupe)->Position.X < PositionXBeforeRightTurn - 1.0);

    // 5. Brake down and verify zero-delay transition into Reverse (-1) when pressing S!
    Vehicle.SteerInput = 0.0f;
    Vehicle.HandbrakeInput = false;
    Vehicle.ThrottleInput = 0.0f;
    Vehicle.BrakeInput = 1.0f;
    for (plana::i32 Tick = 0; Tick < 180; ++Tick) {
        Physics.SyncFromWorld(SimWorld, DeltaSec);
        Physics.Step(SimWorld, DeltaSec);
        Physics.SyncToWorld(SimWorld);
        if (VehicleRun.CurrentGear == -1 && VehicleRun.ForwardSpeedMps < -2.0f) {
            break;
        }
    }
    CHECK(VehicleRun.CurrentGear == -1);
    CHECK(VehicleRun.ForwardSpeedMps < -2.0f);

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("Character facing matches TransformComponent::GetForward (+Z forward convention)", "[physics][convention]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    core::JobSystem Jobs;
    Jobs.Initialize(2);

    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);

    physics::PhysicsWorld Physics;
    REQUIRE(Physics.Initialize(Jobs));
    Physics.BindWorldLifecycle(SimWorld);

    const world::EntityId Floor = SimWorld.CreateEntity("Floor");
    SimWorld.AddOrReplace<world::TransformComponent>(Floor).Position = core::WorldPosition64{0.0, -0.5, 0.0};
    auto& FloorCollider = SimWorld.AddOrReplace<physics::ColliderComponent>(Floor);
    FloorCollider.Shape = physics::ColliderShapeKind::Box;
    FloorCollider.HalfExtents = core::Vec3{200.0f, 0.5f, 200.0f};

    const world::EntityId Walker = SimWorld.CreateEntity("Walker");
    SimWorld.AddOrReplace<world::TransformComponent>(Walker).Position = core::WorldPosition64{0.0, 0.95, 0.0};
    SimWorld.AddOrReplace<physics::CharacterControllerComponent>(Walker);

    constexpr f64 DeltaSec = 1.0 / 60.0;
    const auto StepTicks = [&](plana::i32 Ticks) {
        for (plana::i32 Tick = 0; Tick < Ticks; ++Tick) {
            Physics.SyncFromWorld(SimWorld, DeltaSec);
            Physics.Step(SimWorld, DeltaSec);
            Physics.SyncToWorld(SimWorld);
        }
    };
    StepTicks(30);

    // Reference yaw 0 is +Z; +60 deg turns toward +X. Forward input must walk along that heading, the body must turn
    // to face it, and GetForward() must report the same direction (no -Z camera convention leaking into entities).
    const f32 Yaw = glm::radians(60.0f);
    const core::Vec3 ExpectedForward{std::sin(Yaw), 0.0f, std::cos(Yaw)};
    auto* Character = SimWorld.TryGet<physics::CharacterControllerComponent>(Walker);
    REQUIRE(Character != nullptr);
    Character->ReferenceYawRad = core::Radians{Yaw};
    Character->MoveInput = core::Vec2{0.0f, 1.0f};
    StepTicks(120);

    const core::Vec3 Velocity = SimWorld.TryGet<physics::CharacterControllerRuntimeComponent>(Walker)->Velocity;
    const core::Vec3 HorizontalVelocity{Velocity.x, 0.0f, Velocity.z};
    REQUIRE(glm::length(HorizontalVelocity) > 0.5f);
    CHECK(glm::dot(glm::normalize(HorizontalVelocity), ExpectedForward) > 0.99f);

    const auto* Transform = SimWorld.TryGet<world::TransformComponent>(Walker);
    REQUIRE(Transform != nullptr);
    CHECK(glm::dot(Transform->GetForward(), ExpectedForward) > 0.99f);

    // MoveInput.x = +1 walks to the character's right (-X at yaw 0), which is TransformComponent::GetRight().
    const core::Vec3 ExpectedRight{-std::cos(Yaw), 0.0f, std::sin(Yaw)};
    CHECK(glm::dot(Transform->GetRight(), ExpectedRight) > 0.99f);
    SimWorld.TryGet<physics::CharacterControllerComponent>(Walker)->MoveInput = core::Vec2{0.0f, 0.0f};
    StepTicks(90);
    SimWorld.TryGet<physics::CharacterControllerComponent>(Walker)->MoveInput = core::Vec2{1.0f, 0.0f};
    StepTicks(6);
    const core::Vec3 StrafeVelocity = SimWorld.TryGet<physics::CharacterControllerRuntimeComponent>(Walker)->Velocity;
    const core::Vec3 StrafeHorizontal{StrafeVelocity.x, 0.0f, StrafeVelocity.z};
    REQUIRE(glm::length(StrafeHorizontal) > 0.1f);
    CHECK(glm::dot(glm::normalize(StrafeHorizontal), ExpectedRight) > 0.95f);

    // A full reversal turns the body at the tuned speed at most, and still finishes facing the new direction.
    SimWorld.TryGet<physics::CharacterControllerComponent>(Walker)->MoveInput = core::Vec2{0.0f, 1.0f};
    StepTicks(120);
    SimWorld.TryGet<physics::CharacterControllerComponent>(Walker)->MoveInput = core::Vec2{0.0f, -1.0f};
    const f32 TurnSpeedDegPerSec = physics::CharacterTuningParams{}.TurnSpeedDegPerSec;
    const f32 MaxTickTurnRad = glm::radians(TurnSpeedDegPerSec) * static_cast<f32>(DeltaSec);
    for (plana::i32 Tick = 0; Tick < 120; ++Tick) {
        const core::Vec3 Before = SimWorld.TryGet<world::TransformComponent>(Walker)->GetForward();
        StepTicks(1);
        const core::Vec3 After = SimWorld.TryGet<world::TransformComponent>(Walker)->GetForward();
        CHECK(std::acos(std::clamp(glm::dot(Before, After), -1.0f, 1.0f)) < MaxTickTurnRad * 1.05f);
    }
    CHECK(glm::dot(SimWorld.TryGet<world::TransformComponent>(Walker)->GetForward(), ExpectedForward) < -0.99f);

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE(
    "Ground turn friction swings a walking character's velocity around without losing speed",
    "[physics][character]"
) {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    // Walks forward at full speed, then the input turns 90 degrees: returns the lowest horizontal speed during the
    // turn.
    const auto SlowestTurnSpeed = [](f32 TurnFrictionPerSec) {
        core::JobSystem Jobs;
        Jobs.Initialize(2);
        world::World SimWorld;
        physics::PhysicsWorld::RegisterComponents(SimWorld);
        physics::PhysicsWorld Physics;
        REQUIRE(Physics.Initialize(Jobs));
        Physics.BindWorldLifecycle(SimWorld);
        physics::CharacterTuningParams Tuning{};
        Tuning.WalkSpeedMps = 1.5f;
        Tuning.GroundAccelerationMps2 = 4.0f;
        Tuning.GroundDecelerationMps2 = 4.0f;
        Tuning.GroundTurnFrictionPerSec = TurnFrictionPerSec;
        Physics.GetCharacterTuning().SetProfile("turning", Tuning);

        const world::EntityId Floor = SimWorld.CreateEntity("Floor");
        SimWorld.AddOrReplace<world::TransformComponent>(Floor).Position = core::WorldPosition64{0.0, -0.5, 0.0};
        auto& FloorCollider = SimWorld.AddOrReplace<physics::ColliderComponent>(Floor);
        FloorCollider.Shape = physics::ColliderShapeKind::Box;
        FloorCollider.HalfExtents = core::Vec3{200.0f, 0.5f, 200.0f};
        const world::EntityId Walker = SimWorld.CreateEntity("Walker");
        SimWorld.AddOrReplace<world::TransformComponent>(Walker).Position = core::WorldPosition64{0.0, 0.95, 0.0};
        SimWorld.AddOrReplace<physics::CharacterControllerComponent>(Walker).TuningProfile = "turning";

        const auto StepTicks = [&](plana::i32 Ticks) {
            constexpr f64 TickSec = 1.0 / 60.0;
            for (plana::i32 Tick = 0; Tick < Ticks; ++Tick) {
                Physics.SyncFromWorld(SimWorld, TickSec);
                Physics.Step(SimWorld, TickSec);
                Physics.SyncToWorld(SimWorld);
            }
        };
        StepTicks(30);
        SimWorld.TryGet<physics::CharacterControllerComponent>(Walker)->MoveInput = core::Vec2{0.0f, 1.0f};
        StepTicks(120);
        SimWorld.TryGet<physics::CharacterControllerComponent>(Walker)->MoveInput = core::Vec2{1.0f, 0.0f};
        f32 Slowest = 100.0f;
        for (plana::i32 Tick = 0; Tick < 60; ++Tick) {
            StepTicks(1);
            const core::Vec3 Velocity = SimWorld.TryGet<physics::CharacterControllerRuntimeComponent>(Walker)->Velocity;
            Slowest = std::min(Slowest, glm::length(core::Vec2{Velocity.x, Velocity.z}));
        }
        Physics.Shutdown();
        Jobs.Shutdown();
        return Slowest;
    };

    // Accelerating straight at the new velocity cuts the corner: the speed dips to about 1/sqrt(2) of the walk.
    const f32 Plain = SlowestTurnSpeed(0.0f);
    const f32 Swung = SlowestTurnSpeed(8.0f);
    INFO("slowest speed without friction " << Plain << ", with " << Swung);
    CHECK(Plain < 1.5f * 0.8f);
    // Turning the velocity keeps all of it.
    CHECK(Swung > 1.5f * 0.98f);
}

TEST_CASE(
    "Physics carried state lives in components and survives a rebuild of the Jolt tracking tables",
    "[physics][ecs][state]"
) {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    core::JobSystem Jobs;
    Jobs.Initialize(2);

    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);

    physics::PhysicsWorld Physics;
    REQUIRE(Physics.Initialize(Jobs));
    Physics.BindWorldLifecycle(SimWorld);

    const world::EntityId Floor = SimWorld.CreateEntity("Floor");
    SimWorld.AddOrReplace<world::TransformComponent>(Floor).Position = core::WorldPosition64{0.0, -0.5, 0.0};
    auto& FloorCollider = SimWorld.AddOrReplace<physics::ColliderComponent>(Floor);
    FloorCollider.Shape = physics::ColliderShapeKind::Box;
    FloorCollider.HalfExtents = core::Vec3{200.0f, 0.5f, 200.0f};
    FloorCollider.Surface = physics::SurfaceType::Asphalt;

    const world::EntityId Walker = SimWorld.CreateEntity("Walker");
    SimWorld.AddOrReplace<world::TransformComponent>(Walker).Position = core::WorldPosition64{0.0, 0.95, 0.0};
    SimWorld.AddOrReplace<physics::CharacterControllerComponent>(Walker);

    const world::EntityId Coupe = SimWorld.CreateEntity("Coupe");
    SimWorld.AddOrReplace<world::TransformComponent>(Coupe).Position = core::WorldPosition64{40.0, 0.70, 0.0};
    SimWorld.AddOrReplace<physics::RigidBodyComponent>(Coupe).MotionKind = physics::BodyMotionKind::Dynamic;
    SimWorld.AddOrReplace<physics::VehicleComponent>(Coupe);

    constexpr f64 DeltaSec = 1.0 / 60.0;
    const auto StepTicks = [&](plana::i32 Ticks) {
        for (plana::i32 Tick = 0; Tick < Ticks; ++Tick) {
            Physics.SyncFromWorld(SimWorld, DeltaSec);
            Physics.Step(SimWorld, DeltaSec);
            Physics.SyncToWorld(SimWorld);
        }
    };
    const auto CharacterOf = [&]() -> physics::CharacterControllerComponent& {
        return *SimWorld.TryGet<physics::CharacterControllerComponent>(Walker);
    };
    const auto VehicleOf = [&]() -> physics::VehicleComponent& {
        return *SimWorld.TryGet<physics::VehicleComponent>(Coupe);
    };
    const auto CharacterRunOf = [&]() -> const physics::CharacterControllerRuntimeComponent& {
        return *SimWorld.TryGet<physics::CharacterControllerRuntimeComponent>(Walker);
    };
    const auto VehicleRunOf = [&]() -> const physics::VehicleRuntimeComponent& {
        return *SimWorld.TryGet<physics::VehicleRuntimeComponent>(Coupe);
    };
    StepTicks(45);
    REQUIRE(CharacterRunOf().IsGrounded);
    REQUIRE(VehicleRunOf().GroundedWheelCount == 4u);

    // Crouching blocks a jump, so the jump press stays buffered (JumpBufferTimerSec); the steering wheel is mid-turn.
    CharacterOf().CrouchHeld = true;
    VehicleOf().SteerInput = 1.0f;
    StepTicks(3);
    REQUIRE(CharacterRunOf().UsingCrouchShape);
    SimWorld.SendRequest(physics::CharacterJumpRequest{.Target = SimWorld.MakeRef(Walker)});
    StepTicks(1);
    CHECK(CharacterRunOf().JumpBufferTimerSec > 0.0f);
    CHECK(CharacterRunOf().CoyoteTimerSec > 0.0f);
    CHECK(CharacterRunOf().Velocity.y < 1.0f);
    const f32 SteerBeforeRebuild = VehicleRunOf().CurrentSteerInput;
    REQUIRE(SteerBeforeRebuild > 0.2f);
    REQUIRE(SteerBeforeRebuild < 0.95f);

    // Drop every Jolt record (as a scene reload or Fast Restart would) and rebuild from the world alone: standing up
    // on the next tick must fire the buffered jump, and steering must continue from where it was, not from zero.
    Physics.ResetSimulationState();
    CHECK(Physics.Inspect()["tracked_characters"].get<u64>() == 0u);
    CHECK(Physics.Inspect()["tracked_vehicles"].get<u64>() == 0u);
    CharacterOf().CrouchHeld = false;
    StepTicks(1);
    CHECK_FALSE(CharacterRunOf().UsingCrouchShape);
    CHECK(CharacterRunOf().Velocity.y > 2.0f);
    CHECK(CharacterRunOf().JumpBufferTimerSec == 0.0f);
    CHECK(VehicleRunOf().CurrentSteerInput > SteerBeforeRebuild);

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("A character rising past a ledge edge cannot jump again in the air", "[physics][character]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    core::JobSystem Jobs;
    Jobs.Initialize(2);

    constexpr f64 DeltaSec = 1.0 / 60.0;
    // Sweep the take-off point, so some running jumps brush the top edge of the 0.6 m ledge while still moving up.
    for (plana::i32 TakeOffStep = 0; TakeOffStep < 25; ++TakeOffStep) {
        world::World SimWorld;
        physics::PhysicsWorld::RegisterComponents(SimWorld);
        physics::PhysicsWorld Physics;
        REQUIRE(Physics.Initialize(Jobs));
        Physics.BindWorldLifecycle(SimWorld);

        const world::EntityId Floor = SimWorld.CreateEntity("Floor");
        SimWorld.AddOrReplace<world::TransformComponent>(Floor).Position = core::WorldPosition64{0.0, -0.5, 0.0};
        SimWorld.AddOrReplace<physics::ColliderComponent>(Floor).HalfExtents = core::Vec3{50.0f, 0.5f, 50.0f};
        const world::EntityId Ledge = SimWorld.CreateEntity("Ledge");
        SimWorld.AddOrReplace<world::TransformComponent>(Ledge).Position = core::WorldPosition64{0.0, 0.3, 5.0};
        SimWorld.AddOrReplace<physics::ColliderComponent>(Ledge).HalfExtents = core::Vec3{1.5f, 0.3f, 1.0f};

        const f64 TakeOffZ = 2.5 + (0.05 * static_cast<f64>(TakeOffStep));
        const world::EntityId Walker = SimWorld.CreateEntity("Walker");
        SimWorld.AddOrReplace<world::TransformComponent>(Walker).Position = core::WorldPosition64{0.0, 0.05, 1.0};
        SimWorld.AddOrReplace<physics::CharacterControllerComponent>(Walker);
        const auto CharacterOf = [&]() -> physics::CharacterControllerComponent& {
            return *SimWorld.TryGet<physics::CharacterControllerComponent>(Walker);
        };
        const auto CharacterRunOf = [&]() -> const physics::CharacterControllerRuntimeComponent& {
            return *SimWorld.TryGet<physics::CharacterControllerRuntimeComponent>(Walker);
        };
        const auto StepTick = [&]() {
            Physics.SyncFromWorld(SimWorld, DeltaSec);
            Physics.Step(SimWorld, DeltaSec);
            Physics.SyncToWorld(SimWorld);
        };
        for (plana::i32 Tick = 0; Tick < 20; ++Tick) {
            StepTick();
        }
        REQUIRE(CharacterRunOf().IsGrounded);

        for (plana::i32 Tick = 0; Tick < 120; ++Tick) {
            if (SimWorld.TryGet<world::TransformComponent>(Walker)->Position.Z >= TakeOffZ) {
                break;
            }
            CharacterOf().MoveInput = core::Vec2{0.0f, 1.0f};
            StepTick();
        }
        SimWorld.SendRequest(physics::CharacterJumpRequest{.Target = SimWorld.MakeRef(Walker)});
        StepTick();
        f32 PreviousRiseMps = CharacterRunOf().Velocity.y;
        REQUIRE(PreviousRiseMps > 2.0f);

        // Until the top of the jump, gravity alone changes the vertical speed, however often jump is pressed.
        INFO("take-off z " << TakeOffZ);
        for (plana::i32 Tick = 0; Tick < 60 && PreviousRiseMps > 0.3f; ++Tick) {
            CharacterOf().MoveInput = core::Vec2{0.0f, 1.0f};
            SimWorld.SendRequest(physics::CharacterJumpRequest{.Target = SimWorld.MakeRef(Walker)});
            StepTick();
            const f32 RiseMps = CharacterRunOf().Velocity.y;
            INFO("tick " << Tick << " rise " << PreviousRiseMps << " -> " << RiseMps);
            CHECK(RiseMps < PreviousRiseMps);
            CHECK_FALSE(CharacterRunOf().IsGrounded);
            PreviousRiseMps = RiseMps;
        }
        Physics.Shutdown();
    }
    Jobs.Shutdown();
}

TEST_CASE("A character's facing follows the animation's own turn as far as its tuning says", "[physics][character]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    // Walks forward, then the input turns 90 degrees right while the animation reports a slow turn of AnimationDeg
    // per tick: returns how far the body turned in the first ten ticks (degrees).
    static constexpr f64 TickSec = 1.0 / 60.0;
    const auto TurnAfterTenTicks = [](f32 Blend, f32 AnimationDeg) {
        core::JobSystem Jobs;
        Jobs.Initialize(2);
        world::World SimWorld;
        physics::PhysicsWorld::RegisterComponents(SimWorld);
        physics::PhysicsWorld Physics;
        REQUIRE(Physics.Initialize(Jobs));
        Physics.BindWorldLifecycle(SimWorld);
        physics::CharacterTuningParams Tuning{};
        Tuning.TurnSpeedDegPerSec = 540.0f;
        Tuning.TurnFollowsAnimationBlend = Blend;
        Physics.GetCharacterTuning().SetProfile("following", Tuning);

        const world::EntityId Floor = SimWorld.CreateEntity("Floor");
        SimWorld.AddOrReplace<world::TransformComponent>(Floor).Position = core::WorldPosition64{0.0, -0.5, 0.0};
        auto& FloorCollider = SimWorld.AddOrReplace<physics::ColliderComponent>(Floor);
        FloorCollider.Shape = physics::ColliderShapeKind::Box;
        FloorCollider.HalfExtents = core::Vec3{200.0f, 0.5f, 200.0f};
        const world::EntityId Walker = SimWorld.CreateEntity("Walker");
        SimWorld.AddOrReplace<world::TransformComponent>(Walker).Position = core::WorldPosition64{0.0, 0.95, 0.0};
        SimWorld.AddOrReplace<physics::CharacterControllerComponent>(Walker).TuningProfile = "following";

        const auto StepTicks = [&](plana::i32 Ticks, f32 TurnDeg, bool Report) {
            for (plana::i32 Tick = 0; Tick < Ticks; ++Tick) {
                if (Report) {
                    SimWorld.SendRequest(
                        physics::CharacterAnimationTurnRequest{
                            .Target = SimWorld.MakeRef(Walker),
                            .YawDeltaRad = glm::radians(TurnDeg),
                        }
                    );
                }
                Physics.SyncFromWorld(SimWorld, TickSec);
                Physics.Step(SimWorld, TickSec);
                Physics.SyncToWorld(SimWorld);
            }
        };
        StepTicks(30, 0.0f, false);
        SimWorld.TryGet<physics::CharacterControllerComponent>(Walker)->MoveInput = core::Vec2{0.0f, 1.0f};
        StepTicks(60, 0.0f, true);
        const core::Vec3 Before = SimWorld.TryGet<world::TransformComponent>(Walker)->GetForward();
        // Right is -X at yaw 0: the animation turns that way (negative yaw).
        SimWorld.TryGet<physics::CharacterControllerComponent>(Walker)->MoveInput = core::Vec2{1.0f, 0.0f};
        StepTicks(10, -AnimationDeg, true);
        const core::Vec3 After = SimWorld.TryGet<world::TransformComponent>(Walker)->GetForward();
        Physics.Shutdown();
        Jobs.Shutdown();
        return glm::degrees(std::acos(std::clamp(glm::dot(Before, After), -1.0f, 1.0f)));
    };

    // Blend 0: the capsule turns itself at its own pace whatever the animation reports (the same as no report).
    const f32 OwnDeg = TurnAfterTenTicks(0.0f, 1.0f);
    CHECK(OwnDeg > 45.0f);
    CHECK(TurnAfterTenTicks(0.0f, 0.0f) == Catch::Approx(OwnDeg).margin(0.01f));
    // Blend 1: exactly the animation's 1 degree per tick.
    CHECK(TurnAfterTenTicks(1.0f, 1.0f) == Catch::Approx(10.0f).margin(0.5f));
    // Halfway: between the two.
    const f32 HalfDeg = TurnAfterTenTicks(0.5f, 1.0f);
    CHECK(HalfDeg > 12.0f);
    CHECK(HalfDeg < OwnDeg - 2.0f);
    // The animation never carries the body past the input direction; an animation turning the other way (or not at
    // all) leaves only a slow turn toward the input, a tenth of the capsule's own pace.
    CHECK(TurnAfterTenTicks(1.0f, 20.0f) == Catch::Approx(90.0f).margin(1.0f));
    const f32 AwayDeg = TurnAfterTenTicks(1.0f, -5.0f);
    CHECK(AwayDeg > 0.5f);
    CHECK(AwayDeg < OwnDeg * 0.15f);
    CHECK(TurnAfterTenTicks(1.0f, 0.0f) == Catch::Approx(AwayDeg).margin(0.01f));
}
