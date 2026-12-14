#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <string>

#include "TestConsoleSilence.h"
#include "TestPhysicsSync.h"
#include "plana/core/JobSystem.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/physics/SurfaceType.h"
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

    // Anchor test arena at 50 km open-world coordinates where float32 loses sub-centimeter
    // precision.
    const plana::core::WorldPosition64 BaseAnchor{50000.0, 100.0, -50000.0};

    // Static asphalt ground slab (top surface at Y = 100.0).
    const plana::world::EntityId Ground = SimWorld.Spawn("AsphaltFloor");
    {
        auto& Transform = SimWorld.AddOrReplace<plana::world::TransformComponent>(Ground);
        Transform.Position = plana::core::WorldPosition64{BaseAnchor.X, BaseAnchor.Y - 0.5, BaseAnchor.Z};
        auto& Column = SimWorld.AddOrReplace<plana::physics::ColliderComponent>(Ground);
        Column.Shape = plana::physics::ColliderShapeKind::Box;
        Column.HalfExtents = plana::core::Vec3{25.0f, 0.5f, 25.0f};
        Column.Surface = plana::physics::SurfaceType::Asphalt;
    }

    // Dynamic metal crate dropped from Y = 104.0 (half-height 0.5 -> should settle near Y = 100.5).
    const plana::world::EntityId Crate = SimWorld.Spawn("DroppedCrate");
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
        SimWorld.ClearMessages();
        plana::test::SyncPhysicsFromWorld(Physics, SimWorld, DeltaSec);
        plana::test::StepPhysics(Physics, SimWorld, DeltaSec);
        plana::test::SyncPhysicsToWorld(Physics, SimWorld);
        const auto Contacts = SimWorld.ReadMessages<plana::physics::CollisionMessage>();
        if (!Contacts.empty()) {
            const auto& Ev = Contacts.front();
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
    Physics.EmitDebugDraw(
        plana::physics::PhysicsDebugDrawWorld(SimWorld),
        SimWorld.GetDebugDraw(),
        BaseAnchor,
        DebugSettings
    );
    CHECK(SimWorld.GetDebugDraw().GetLineCount() >= 24);

    // Live patch the surface_materials tuning resource and Inspect JSON telemetry.
    REQUIRE(SimWorld.PatchTuning("surface_materials", plana::core::Json{{"asphalt_traction_scale", 1.25f}}));
    CHECK(
        SimWorld.GetTuning<plana::physics::SurfaceMaterialsTuningParams>()
            .Get(plana::physics::SurfaceType::Asphalt)
            .TractionScale == Catch::Approx(1.25f)
    );

    const plana::core::Json Inspected = Physics.Inspect();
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
    REQUIRE(PhysicsB.Initialize(JobsB, nullptr, {.Gravity = plana::core::Vec3{0.0f, 0.0f, 0.0f}}));

    const auto SpawnBall = [](plana::world::World& TargetWorld) {
        const plana::world::EntityId Ball = TargetWorld.Spawn("Ball");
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
        plana::test::SyncPhysicsFromWorld(PhysicsA, WorldA, DeltaSec);
        plana::test::SyncPhysicsFromWorld(PhysicsB, WorldB, DeltaSec);
        plana::test::StepPhysics(PhysicsA, WorldA, DeltaSec);
        plana::test::StepPhysics(PhysicsB, WorldB, DeltaSec);
        plana::test::SyncPhysicsToWorld(PhysicsA, WorldA);
        plana::test::SyncPhysicsToWorld(PhysicsB, WorldB);
    }

    CHECK(WorldA.TryGet<plana::world::TransformComponent>(BallA)->Position.Y < 6.0);
    CHECK(WorldB.TryGet<plana::world::TransformComponent>(BallB)->Position.Y == Catch::Approx(10.0).margin(1e-5));

    PhysicsA.Shutdown();
    PhysicsB.Shutdown();
    JobsA.Shutdown();
    JobsB.Shutdown();
}

TEST_CASE("Character facing matches TransformComponent::GetForward (-Z forward convention)", "[physics][convention]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);

    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);

    physics::PhysicsWorld Physics;
    REQUIRE(Physics.Initialize(Jobs));

    const world::EntityId Floor = SimWorld.Spawn("Floor");
    SimWorld.AddOrReplace<world::TransformComponent>(Floor).Position = plana::core::WorldPosition64{0.0, -0.5, 0.0};
    auto& FloorCollider = SimWorld.AddOrReplace<physics::ColliderComponent>(Floor);
    FloorCollider.Shape = physics::ColliderShapeKind::Box;
    FloorCollider.HalfExtents = plana::core::Vec3{200.0f, 0.5f, 200.0f};

    const world::EntityId Walker = SimWorld.Spawn("Walker");
    SimWorld.AddOrReplace<world::TransformComponent>(Walker).Position = plana::core::WorldPosition64{0.0, 0.95, 0.0};
    SimWorld.AddOrReplace<physics::CharacterControllerComponent>(Walker);

    constexpr f64 DeltaSec = 1.0 / 60.0;
    const auto StepTicks = [&](plana::i32 Ticks) {
        for (plana::i32 Tick = 0; Tick < Ticks; ++Tick) {
            plana::test::SyncPhysicsFromWorld(Physics, SimWorld, DeltaSec);
            plana::test::StepPhysics(Physics, SimWorld, DeltaSec);
            plana::test::SyncPhysicsToWorld(Physics, SimWorld);
        }
    };
    StepTicks(30);

    // Reference yaw 0 is -Z (plana::core::Axis::Forward); +60 deg turns left, toward -X. Forward input must walk along
    // that heading, the body must turn to face it, and GetForward() must report the same direction.
    const f32 Yaw = glm::radians(60.0f);
    const core::Vec3 ExpectedForward{-std::sin(Yaw), 0.0f, -std::cos(Yaw)};
    CHECK(glm::dot(core::YawForward(Yaw), ExpectedForward) > 0.9999f);
    auto& MoveIntent = SimWorld.AddOrReplace<physics::CharacterMoveInputComponent>(Walker);
    MoveIntent.ReferenceYawRad = core::Radians{Yaw};
    MoveIntent.MoveInput = core::Vec2{0.0f, 1.0f};
    StepTicks(120);

    const plana::core::Vec3 Velocity =
        SimWorld.TryGet<physics::CharacterControllerRuntimeComponent>(Walker)->VelocityMps;
    const plana::core::Vec3 HorizontalVelocity{Velocity.x, 0.0f, Velocity.z};
    REQUIRE(glm::length(HorizontalVelocity) > 0.5f);
    CHECK(glm::dot(glm::normalize(HorizontalVelocity), ExpectedForward) > 0.99f);

    const auto* Transform = SimWorld.TryGet<world::TransformComponent>(Walker);
    REQUIRE(Transform != nullptr);
    CHECK(glm::dot(Transform->GetForward(), ExpectedForward) > 0.99f);

    // MoveInput.x = +1 walks to the character's right (+X at yaw 0), which is TransformComponent::GetRight().
    const plana::core::Vec3 ExpectedRight{std::cos(Yaw), 0.0f, -std::sin(Yaw)};
    CHECK(glm::dot(plana::core::YawRight(Yaw), ExpectedRight) > 0.9999f);
    CHECK(glm::dot(Transform->GetRight(), ExpectedRight) > 0.99f);
    SimWorld.GetOrAdd<physics::CharacterMoveInputComponent>(Walker).MoveInput = core::Vec2{0.0f, 0.0f};
    StepTicks(90);
    SimWorld.GetOrAdd<physics::CharacterMoveInputComponent>(Walker).MoveInput = core::Vec2{1.0f, 0.0f};
    StepTicks(6);
    const plana::core::Vec3 StrafeVelocity =
        SimWorld.TryGet<physics::CharacterControllerRuntimeComponent>(Walker)->VelocityMps;
    const plana::core::Vec3 StrafeHorizontal{StrafeVelocity.x, 0.0f, StrafeVelocity.z};
    REQUIRE(glm::length(StrafeHorizontal) > 0.1f);
    CHECK(glm::dot(glm::normalize(StrafeHorizontal), ExpectedRight) > 0.95f);

    // A full reversal turns the body at the tuned speed at most, and still finishes facing the new direction.
    SimWorld.GetOrAdd<physics::CharacterMoveInputComponent>(Walker).MoveInput = core::Vec2{0.0f, 1.0f};
    StepTicks(120);
    SimWorld.GetOrAdd<physics::CharacterMoveInputComponent>(Walker).MoveInput = core::Vec2{0.0f, -1.0f};
    const f32 TurnSpeedDegPerSec = physics::CharacterControllerComponent{}.TurnSpeedDegPerSec;
    const f32 MaxTickTurnRad = glm::radians(TurnSpeedDegPerSec) * static_cast<f32>(DeltaSec);
    for (plana::i32 Tick = 0; Tick < 120; ++Tick) {
        const plana::core::Vec3 Before = SimWorld.TryGet<world::TransformComponent>(Walker)->GetForward();
        StepTicks(1);
        const plana::core::Vec3 After = SimWorld.TryGet<world::TransformComponent>(Walker)->GetForward();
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
        plana::core::JobSystem Jobs;
        Jobs.Initialize(2);
        world::World SimWorld;
        physics::PhysicsWorld::RegisterComponents(SimWorld);
        physics::PhysicsWorld Physics;
        REQUIRE(Physics.Initialize(Jobs));

        const world::EntityId Floor = SimWorld.Spawn("Floor");
        SimWorld.AddOrReplace<world::TransformComponent>(Floor).Position = plana::core::WorldPosition64{0.0, -0.5, 0.0};
        auto& FloorCollider = SimWorld.AddOrReplace<physics::ColliderComponent>(Floor);
        FloorCollider.Shape = physics::ColliderShapeKind::Box;
        FloorCollider.HalfExtents = plana::core::Vec3{200.0f, 0.5f, 200.0f};
        const world::EntityId Walker = SimWorld.Spawn("Walker");
        SimWorld.AddOrReplace<world::TransformComponent>(Walker).Position = core::WorldPosition64{0.0, 0.95, 0.0};
        auto& Character = SimWorld.AddOrReplace<physics::CharacterControllerComponent>(Walker);
        Character.GroundAccelerationMps2 = 4.0f;
        Character.GroundDecelerationMps2 = 4.0f;
        Character.GroundTurnFrictionPerSec = TurnFrictionPerSec;
        SimWorld.AddOrReplace<physics::CharacterMoveInputComponent>(Walker).MoveSpeedMps = 1.5f;

        const auto StepTicks = [&](plana::i32 Ticks) {
            constexpr f64 TickSec = 1.0 / 60.0;
            for (plana::i32 Tick = 0; Tick < Ticks; ++Tick) {
                plana::test::SyncPhysicsFromWorld(Physics, SimWorld, TickSec);
                plana::test::StepPhysics(Physics, SimWorld, TickSec);
                plana::test::SyncPhysicsToWorld(Physics, SimWorld);
            }
        };
        StepTicks(30);
        SimWorld.GetOrAdd<physics::CharacterMoveInputComponent>(Walker).MoveInput = core::Vec2{0.0f, 1.0f};
        StepTicks(120);
        SimWorld.GetOrAdd<physics::CharacterMoveInputComponent>(Walker).MoveInput = core::Vec2{1.0f, 0.0f};
        f32 Slowest = 100.0f;
        for (plana::i32 Tick = 0; Tick < 60; ++Tick) {
            StepTicks(1);
            const plana::core::Vec3 Velocity =
                SimWorld.TryGet<physics::CharacterControllerRuntimeComponent>(Walker)->VelocityMps;
            Slowest = std::min(Slowest, glm::length(plana::core::Vec2{Velocity.x, Velocity.z}));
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

    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);

    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);

    physics::PhysicsWorld Physics;
    REQUIRE(Physics.Initialize(Jobs));

    const world::EntityId Floor = SimWorld.Spawn("Floor");
    SimWorld.AddOrReplace<world::TransformComponent>(Floor).Position = plana::core::WorldPosition64{0.0, -0.5, 0.0};
    auto& FloorCollider = SimWorld.AddOrReplace<physics::ColliderComponent>(Floor);
    FloorCollider.Shape = physics::ColliderShapeKind::Box;
    FloorCollider.HalfExtents = plana::core::Vec3{200.0f, 0.5f, 200.0f};
    FloorCollider.Surface = physics::SurfaceType::Asphalt;

    const world::EntityId Walker = SimWorld.Spawn("Walker");
    SimWorld.AddOrReplace<world::TransformComponent>(Walker).Position = plana::core::WorldPosition64{0.0, 0.95, 0.0};
    SimWorld.AddOrReplace<physics::CharacterControllerComponent>(Walker);

    constexpr f64 DeltaSec = 1.0 / 60.0;
    const auto StepTicks = [&](plana::i32 Ticks) {
        for (plana::i32 Tick = 0; Tick < Ticks; ++Tick) {
            plana::test::SyncPhysicsFromWorld(Physics, SimWorld, DeltaSec);
            plana::test::StepPhysics(Physics, SimWorld, DeltaSec);
            plana::test::SyncPhysicsToWorld(Physics, SimWorld);
        }
    };
    const auto CharacterOf = [&]() -> physics::CharacterMoveInputComponent& {
        return SimWorld.GetOrAdd<physics::CharacterMoveInputComponent>(Walker);
    };
    const auto CharacterRunOf = [&]() -> const physics::CharacterControllerRuntimeComponent& {
        return *SimWorld.TryGet<physics::CharacterControllerRuntimeComponent>(Walker);
    };
    StepTicks(45);
    REQUIRE(CharacterRunOf().IsGrounded);

    // Crouching blocks a jump, so the jump press stays buffered (JumpBufferTimerSec).
    CharacterOf().Crouch = true;
    StepTicks(3);
    REQUIRE(CharacterRunOf().UsingCrouchShape);
    SimWorld.SendRequest(physics::CharacterJumpRequest{.Target = SimWorld.MakeRef(Walker)});
    StepTicks(1);
    CHECK(CharacterRunOf().JumpBufferTimerSec > 0.0f);
    CHECK(CharacterRunOf().CoyoteTimerSec > 0.0f);
    CHECK(CharacterRunOf().VelocityMps.y < 1.0f);

    // Drop every Jolt record (as a scene reload or Fast Restart would) and rebuild from the world alone: standing up
    // on the next tick must fire the buffered jump.
    Physics.ResetSimulationState();
    CHECK(Physics.Inspect().Find("tracked_characters")->AsU64() == 0u);
    CharacterOf().Crouch = false;
    StepTicks(1);
    CHECK_FALSE(CharacterRunOf().UsingCrouchShape);
    CHECK(CharacterRunOf().VelocityMps.y > 2.0f);
    CHECK(CharacterRunOf().JumpBufferTimerSec == 0.0f);

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("A character rising past a ledge edge cannot jump again in the air", "[physics][character]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);

    constexpr f64 DeltaSec = 1.0 / 60.0;
    // Sweep the take-off point, so some running jumps brush the top edge of the 0.6 m ledge while still moving up.
    for (plana::i32 TakeOffStep = 0; TakeOffStep < 25; ++TakeOffStep) {
        world::World SimWorld;
        physics::PhysicsWorld::RegisterComponents(SimWorld);
        physics::PhysicsWorld Physics;
        REQUIRE(Physics.Initialize(Jobs));

        const world::EntityId Floor = SimWorld.Spawn("Floor");
        SimWorld.AddOrReplace<world::TransformComponent>(Floor).Position = plana::core::WorldPosition64{0.0, -0.5, 0.0};
        SimWorld.AddOrReplace<physics::ColliderComponent>(Floor).HalfExtents = plana::core::Vec3{50.0f, 0.5f, 50.0f};
        const world::EntityId Ledge = SimWorld.Spawn("Ledge");
        SimWorld.AddOrReplace<world::TransformComponent>(Ledge).Position = plana::core::WorldPosition64{0.0, 0.3, 5.0};
        SimWorld.AddOrReplace<physics::ColliderComponent>(Ledge).HalfExtents = plana::core::Vec3{1.5f, 0.3f, 1.0f};

        const f64 TakeOffZ = 2.5 + (0.05 * static_cast<f64>(TakeOffStep));
        const world::EntityId Walker = SimWorld.Spawn("Walker");
        SimWorld.AddOrReplace<world::TransformComponent>(Walker).Position =
            plana::core::WorldPosition64{0.0, 0.05, 1.0};
        SimWorld.AddOrReplace<physics::CharacterControllerComponent>(Walker);
        const auto CharacterOf = [&]() -> physics::CharacterMoveInputComponent& {
            return SimWorld.GetOrAdd<physics::CharacterMoveInputComponent>(Walker);
        };
        const auto CharacterRunOf = [&]() -> const physics::CharacterControllerRuntimeComponent& {
            return *SimWorld.TryGet<physics::CharacterControllerRuntimeComponent>(Walker);
        };
        const auto StepTick = [&]() {
            plana::test::SyncPhysicsFromWorld(Physics, SimWorld, DeltaSec);
            plana::test::StepPhysics(Physics, SimWorld, DeltaSec);
            plana::test::SyncPhysicsToWorld(Physics, SimWorld);
        };
        for (plana::i32 Tick = 0; Tick < 20; ++Tick) {
            StepTick();
        }
        REQUIRE(CharacterRunOf().IsGrounded);

        for (plana::i32 Tick = 0; Tick < 120; ++Tick) {
            if (SimWorld.TryGet<world::TransformComponent>(Walker)->Position.Z >= TakeOffZ) {
                break;
            }
            CharacterOf().MoveInput = plana::core::Vec2{0.0f, 1.0f};
            StepTick();
        }
        SimWorld.SendRequest(physics::CharacterJumpRequest{.Target = SimWorld.MakeRef(Walker)});
        StepTick();
        f32 PreviousRiseMps = CharacterRunOf().VelocityMps.y;
        REQUIRE(PreviousRiseMps > 2.0f);

        // Until the top of the jump, gravity alone changes the vertical speed, however often jump is pressed.
        INFO("take-off z " << TakeOffZ);
        for (plana::i32 Tick = 0; Tick < 60 && PreviousRiseMps > 0.3f; ++Tick) {
            CharacterOf().MoveInput = plana::core::Vec2{0.0f, 1.0f};
            SimWorld.SendRequest(physics::CharacterJumpRequest{.Target = SimWorld.MakeRef(Walker)});
            StepTick();
            const f32 RiseMps = CharacterRunOf().VelocityMps.y;
            INFO("tick " << Tick << " rise " << PreviousRiseMps << " -> " << RiseMps);
            CHECK(RiseMps < PreviousRiseMps);
            CHECK_FALSE(CharacterRunOf().IsGrounded);
            PreviousRiseMps = RiseMps;
        }
        Physics.Shutdown();
    }
    Jobs.Shutdown();
}

TEST_CASE("A changed character field reaches that character only, while it runs", "[physics][character]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);
    physics::PhysicsWorld Physics;
    REQUIRE(Physics.Initialize(Jobs));

    const world::EntityId Floor = SimWorld.Spawn("Floor");
    SimWorld.AddOrReplace<world::TransformComponent>(Floor).Position = plana::core::WorldPosition64{0.0, -0.5, 0.0};
    SimWorld.AddOrReplace<physics::ColliderComponent>(Floor).HalfExtents = plana::core::Vec3{50.0f, 0.5f, 50.0f};
    const auto SpawnCharacter = [&](std::string_view Name, f64 X) {
        const world::EntityId Entity = SimWorld.Spawn(Name);
        SimWorld.AddOrReplace<world::TransformComponent>(Entity).Position = plana::core::WorldPosition64{X, 0.05, 0.0};
        SimWorld.AddOrReplace<physics::CharacterControllerComponent>(Entity);
        return Entity;
    };
    const world::EntityId Changed = SpawnCharacter("Changed", -3.0);
    const world::EntityId Other = SpawnCharacter("Other", 3.0);
    const auto StepTicks = [&](i32 Ticks) {
        constexpr f64 TickSec = 1.0 / 60.0;
        for (i32 Tick = 0; Tick < Ticks; ++Tick) {
            plana::test::SyncPhysicsFromWorld(Physics, SimWorld, TickSec);
            plana::test::StepPhysics(Physics, SimWorld, TickSec);
            plana::test::SyncPhysicsToWorld(Physics, SimWorld);
        }
    };
    // The top of the capsule of the character at X: a ray straight down from well above it.
    const auto CapsuleTopM = [&](f64 X) {
        const physics::RaycastHit Hit = Physics.RaycastClosest(
            physics::RaycastQuery{
                .Origin = plana::core::WorldPosition64{X, 5.0, 0.0},
                .Direction = plana::core::Vec3{0.0f, -1.0f, 0.0f},
                .MaxDistance = 10.0,
            }
        );
        REQUIRE(Hit.Hit);
        return Hit.Position.Y;
    };
    StepTicks(20);
    const f64 TopBefore = CapsuleTopM(-3.0);
    CHECK(TopBefore == Catch::Approx(1.8).margin(0.05));

    // 0.2 m less half height is 0.4 m less capsule; the jump speed is read from the same component.
    auto* const Controller = SimWorld.TryGet<physics::CharacterControllerComponent>(Changed);
    Controller->StandingCapsuleHalfHeightM -= 0.2f;
    Controller->JumpVelocityMps = 3.0f;
    StepTicks(2);
    CHECK(CapsuleTopM(-3.0) == Catch::Approx(TopBefore - 0.4).margin(0.02));
    CHECK(CapsuleTopM(3.0) == Catch::Approx(TopBefore).margin(0.02));

    SimWorld.SendRequest(physics::CharacterJumpRequest{.Target = SimWorld.MakeRef(Changed)});
    SimWorld.SendRequest(physics::CharacterJumpRequest{.Target = SimWorld.MakeRef(Other)});
    StepTicks(1);
    const auto UpSpeedMps = [&](world::EntityId Entity) {
        return SimWorld.TryGet<physics::CharacterControllerRuntimeComponent>(Entity)->VelocityMps.y;
    };
    CHECK(UpSpeedMps(Changed) == Catch::Approx(3.0f).margin(0.3));
    CHECK(UpSpeedMps(Other) == Catch::Approx(5.4f).margin(0.3));

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("A jump with a takeoff delay leaves the ground once the push-off is over", "[physics][character]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);
    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);
    physics::PhysicsWorld Physics;
    REQUIRE(Physics.Initialize(Jobs));

    const world::EntityId Floor = SimWorld.Spawn("Floor");
    SimWorld.AddOrReplace<world::TransformComponent>(Floor).Position = plana::core::WorldPosition64{0.0, -0.5, 0.0};
    SimWorld.AddOrReplace<physics::ColliderComponent>(Floor).HalfExtents = plana::core::Vec3{50.0f, 0.5f, 50.0f};
    const world::EntityId Walker = SimWorld.Spawn("Walker");
    SimWorld.AddOrReplace<world::TransformComponent>(Walker).Position = plana::core::WorldPosition64{0.0, 0.05, 0.0};
    SimWorld.AddOrReplace<physics::CharacterControllerComponent>(Walker).JumpTakeoffDelaySec = 0.13f;
    const auto CharacterRunOf = [&]() -> const physics::CharacterControllerRuntimeComponent& {
        return *SimWorld.TryGet<physics::CharacterControllerRuntimeComponent>(Walker);
    };
    constexpr f64 DeltaSec = 1.0 / 60.0;
    const auto StepTick = [&]() {
        plana::test::SyncPhysicsFromWorld(Physics, SimWorld, DeltaSec);
        plana::test::StepPhysics(Physics, SimWorld, DeltaSec);
        plana::test::SyncPhysicsToWorld(Physics, SimWorld);
    };
    for (plana::i32 Tick = 0; Tick < 20; ++Tick) {
        StepTick();
    }
    REQUIRE(CharacterRunOf().IsGrounded);

    // 0.13 s is 8 ticks (7.8 rounded up): the character stays on the ground through the first 7, pressing again
    // changes nothing, and it rises on the 8th.
    SimWorld.SendRequest(physics::CharacterJumpRequest{.Target = SimWorld.MakeRef(Walker)});
    for (plana::i32 Tick = 1; Tick <= 7; ++Tick) {
        if (Tick == 3) {
            SimWorld.SendRequest(physics::CharacterJumpRequest{.Target = SimWorld.MakeRef(Walker)});
        }
        StepTick();
        INFO("tick " << Tick);
        CHECK(CharacterRunOf().JumpTakeoffTimerSec > 0.0f);
        CHECK(CharacterRunOf().VelocityMps.y < 0.5f);
    }
    StepTick();
    CHECK(CharacterRunOf().JumpTakeoffTimerSec == 0.0f);
    CHECK(CharacterRunOf().VelocityMps.y > 2.0f);

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("A character's facing follows the animation's own turn as far as its tuning says", "[physics][character]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    // Walks forward, then the input turns 90 degrees right while the animation reports a slow turn of AnimationDeg
    // per tick: returns how far the body turned in the first ten ticks (degrees).
    static constexpr f64 TickSec = 1.0 / 60.0;
    const auto TurnAfterTenTicks = [](f32 Blend, f32 AnimationDeg) {
        plana::core::JobSystem Jobs;
        Jobs.Initialize(2);
        world::World SimWorld;
        physics::PhysicsWorld::RegisterComponents(SimWorld);
        physics::PhysicsWorld Physics;
        REQUIRE(Physics.Initialize(Jobs));

        const world::EntityId Floor = SimWorld.Spawn("Floor");
        SimWorld.AddOrReplace<world::TransformComponent>(Floor).Position = plana::core::WorldPosition64{0.0, -0.5, 0.0};
        auto& FloorCollider = SimWorld.AddOrReplace<physics::ColliderComponent>(Floor);
        FloorCollider.Shape = physics::ColliderShapeKind::Box;
        FloorCollider.HalfExtents = plana::core::Vec3{200.0f, 0.5f, 200.0f};
        const world::EntityId Walker = SimWorld.Spawn("Walker");
        SimWorld.AddOrReplace<world::TransformComponent>(Walker).Position =
            plana::core::WorldPosition64{0.0, 0.95, 0.0};
        auto& Character = SimWorld.AddOrReplace<physics::CharacterControllerComponent>(Walker);
        Character.TurnSpeedDegPerSec = 540.0f;
        Character.TurnFollowsAnimationBlend = Blend;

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
                plana::test::SyncPhysicsFromWorld(Physics, SimWorld, TickSec);
                plana::test::StepPhysics(Physics, SimWorld, TickSec);
                plana::test::SyncPhysicsToWorld(Physics, SimWorld);
            }
        };
        StepTicks(30, 0.0f, false);
        SimWorld.GetOrAdd<physics::CharacterMoveInputComponent>(Walker).MoveInput = core::Vec2{0.0f, 1.0f};
        StepTicks(60, 0.0f, true);
        const plana::core::Vec3 Before = SimWorld.TryGet<world::TransformComponent>(Walker)->GetForward();
        // Right is -X at yaw 0: the animation turns that way (negative yaw).
        SimWorld.GetOrAdd<physics::CharacterMoveInputComponent>(Walker).MoveInput = core::Vec2{1.0f, 0.0f};
        StepTicks(10, -AnimationDeg, true);
        const plana::core::Vec3 After = SimWorld.TryGet<world::TransformComponent>(Walker)->GetForward();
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

TEST_CASE("Physics owns what it moves: teleport and velocity go through requests", "[physics][write-owner]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);

    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);

    physics::PhysicsWorld Physics;
    REQUIRE(Physics.Initialize(Jobs, nullptr, {.Gravity = plana::core::Vec3{0.0f, 0.0f, 0.0f}}));

    const auto SpawnBody = [&](const char* Name, physics::BodyMotionKind Motion, f64 X) {
        const world::EntityId Body = SimWorld.Spawn(Name);
        SimWorld.AddOrReplace<world::TransformComponent>(Body).Position = plana::core::WorldPosition64{X, 5.0, 0.0};
        auto& RigidBody = SimWorld.AddOrReplace<physics::RigidBodyComponent>(Body);
        RigidBody.MotionKind = Motion;
        RigidBody.LinearDamping = 0.0f;
        RigidBody.InitialLinearVelocityMps = plana::core::Vec3{0.0f, 0.0f, 2.0f};
        auto& Collider = SimWorld.AddOrReplace<physics::ColliderComponent>(Body);
        Collider.Shape = physics::ColliderShapeKind::Sphere;
        Collider.Radius = 0.25f;
        return Body;
    };
    const world::EntityId Ball = SpawnBody("Ball", physics::BodyMotionKind::Dynamic, 0.0);
    const world::EntityId Platform = SpawnBody("Platform", physics::BodyMotionKind::Kinematic, 10.0);
    const world::EntityId Walker = SimWorld.Spawn("Walker");
    SimWorld.AddOrReplace<world::TransformComponent>(Walker).Position = plana::core::WorldPosition64{-10.0, 0.0, 0.0};
    SimWorld.AddOrReplace<physics::CharacterControllerComponent>(Walker);

    CHECK(physics::TransformMovedByPhysics(SimWorld, Ball));
    CHECK_FALSE(physics::TransformMovedByPhysics(SimWorld, Platform));
    CHECK(physics::TransformMovedByPhysics(SimWorld, Walker));
    SimWorld.AddOrReplace<physics::CharacterExternalControlComponent>(Walker);
    CHECK_FALSE(physics::TransformMovedByPhysics(SimWorld, Walker));
    REQUIRE(SimWorld.Remove<physics::CharacterExternalControlComponent>(Walker));

    constexpr f64 DeltaSec = 1.0 / 60.0;
    const auto StepTicks = [&](i32 Ticks) {
        for (i32 Tick = 0; Tick < Ticks; ++Tick) {
            plana::test::SyncPhysicsFromWorld(Physics, SimWorld, DeltaSec);
            plana::test::StepPhysics(Physics, SimWorld, DeltaSec);
            plana::test::SyncPhysicsToWorld(Physics, SimWorld);
        }
    };
    StepTicks(30);

    // The ball starts with its initial velocity; RigidBodyRuntime reports it, the authored value stays.
    const auto* BallRun = SimWorld.TryGet<physics::RigidBodyRuntimeComponent>(Ball);
    REQUIRE(BallRun != nullptr);
    CHECK(BallRun->LinearVelocityMps.z == Catch::Approx(2.0f).margin(1e-3));
    CHECK(SimWorld.TryGet<world::TransformComponent>(Ball)->Position.Z == Catch::Approx(1.0).margin(0.05));

    // Writing a dynamic body's Transform does not move it: physics writes it back.
    SimWorld.TryGet<world::TransformComponent>(Ball)->Position = plana::core::WorldPosition64{50.0, 5.0, 0.0};
    StepTicks(1);
    CHECK(SimWorld.TryGet<world::TransformComponent>(Ball)->Position.X == Catch::Approx(0.0).margin(1e-3));

    // A TeleportRequest moves it and stops it.
    SimWorld.SendRequest(
        physics::TeleportRequest{
            .Target = SimWorld.MakeRef(Ball),
            .Position = plana::core::WorldPosition64{3.0, 5.0, 0.0},
            .Rotation = plana::core::Quat{1.0f, 0.0f, 0.0f, 0.0f},
        }
    );
    StepTicks(1);
    CHECK(SimWorld.TryGet<world::TransformComponent>(Ball)->Position.X == Catch::Approx(3.0).margin(1e-3));
    CHECK(SimWorld.TryGet<world::TransformComponent>(Ball)->Position.Z == Catch::Approx(0.0).margin(1e-3));
    CHECK(BallRun->LinearVelocityMps.z == Catch::Approx(0.0f).margin(1e-3));

    // A SetVelocityRequest sets the velocity; the last one of a tick wins.
    SimWorld.SendRequest(
        physics::SetVelocityRequest{
            .Target = SimWorld.MakeRef(Ball),
            .LinearVelocityMps = plana::core::Vec3{9.0f, 0.0f, 0.0f}
        }
    );
    SimWorld.SendRequest(
        physics::SetVelocityRequest{
            .Target = SimWorld.MakeRef(Ball),
            .LinearVelocityMps = plana::core::Vec3{0.0f, 4.0f, 0.0f}
        }
    );
    StepTicks(1);
    CHECK(BallRun->LinearVelocityMps.x == Catch::Approx(0.0f).margin(1e-3));
    CHECK(BallRun->LinearVelocityMps.y == Catch::Approx(4.0f).margin(1e-3));

    // A kinematic body follows the Transform its owner writes; physics does not write it back.
    SimWorld.TryGet<world::TransformComponent>(Platform)->Position = plana::core::WorldPosition64{10.0, 5.0, 1.0};
    StepTicks(1);
    CHECK(SimWorld.TryGet<world::TransformComponent>(Platform)->Position.Z == Catch::Approx(1.0));
    CHECK(SimWorld.TryGet<physics::RigidBodyRuntimeComponent>(Platform)->LinearVelocityMps.z > 1.0f);
    // Neither request applies to it.
    SimWorld.SendRequest(
        physics::TeleportRequest{
            .Target = SimWorld.MakeRef(Platform),
            .Position = plana::core::WorldPosition64{0.0, 0.0, 0.0}
        }
    );
    SimWorld.SendRequest(
        physics::SetVelocityRequest{
            .Target = SimWorld.MakeRef(Platform),
            .LinearVelocityMps = plana::core::Vec3{0.0f, 7.0f, 0.0f}
        }
    );
    StepTicks(1);
    CHECK(SimWorld.TryGet<world::TransformComponent>(Platform)->Position.X == Catch::Approx(10.0));
    CHECK(SimWorld.TryGet<physics::RigidBodyRuntimeComponent>(Platform)->LinearVelocityMps.y < 1.0f);

    // A character: a Transform write is overwritten, a TeleportRequest moves it.
    const plana::core::WorldPosition64 WalkerStart = SimWorld.TryGet<world::TransformComponent>(Walker)->Position;
    SimWorld.TryGet<world::TransformComponent>(Walker)->Position = plana::core::WorldPosition64{-20.0, 0.0, 0.0};
    StepTicks(1);
    CHECK(SimWorld.TryGet<world::TransformComponent>(Walker)->Position.X == Catch::Approx(WalkerStart.X).margin(1e-3));
    SimWorld.SendRequest(
        physics::TeleportRequest{
            .Target = SimWorld.MakeRef(Walker),
            .Position = plana::core::WorldPosition64{-20.0, 0.0, 0.0},
            .Rotation = plana::core::Quat{1.0f, 0.0f, 0.0f, 0.0f},
        }
    );
    StepTicks(1);
    CHECK(SimWorld.TryGet<world::TransformComponent>(Walker)->Position.X == Catch::Approx(-20.0).margin(1e-3));

    // An editing tool's Transform write is followed through FollowEditedTransform.
    SimWorld.TryGet<world::TransformComponent>(Ball)->Position = plana::core::WorldPosition64{6.0, 5.0, 0.0};
    physics::FollowEditedTransform(SimWorld, Ball);
    StepTicks(1);
    CHECK(SimWorld.TryGet<world::TransformComponent>(Ball)->Position.X == Catch::Approx(6.0).margin(1e-3));

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("LockedAxes keeps a body from moving or turning along its locked world axes", "[physics]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);

    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);

    physics::PhysicsWorld Physics;
    REQUIRE(Physics.Initialize(Jobs));

    const auto SpawnBall = [&](const char* Name, f64 X) {
        const world::EntityId Ball = SimWorld.Spawn(Name);
        SimWorld.AddOrReplace<world::TransformComponent>(Ball).Position = plana::core::WorldPosition64{X, 10.0, 0.0};
        auto& RigidBody = SimWorld.AddOrReplace<physics::RigidBodyComponent>(Ball);
        RigidBody.LinearDamping = 0.0f;
        RigidBody.AngularDamping = 0.0f;
        RigidBody.InitialLinearVelocityMps = plana::core::Vec3{0.0f, 0.0f, 2.0f};
        RigidBody.InitialAngularVelocityRadPerSec = plana::core::Vec3{0.0f, 3.0f, 0.0f};
        auto& Collider = SimWorld.AddOrReplace<physics::ColliderComponent>(Ball);
        Collider.Shape = physics::ColliderShapeKind::Sphere;
        Collider.Radius = 0.25f;
        return Ball;
    };
    const world::EntityId Free = SpawnBall("Free", 0.0);
    const world::EntityId Locked = SpawnBall("Locked", 5.0);
    auto& Axes = SimWorld.AddOrReplace<physics::LockedAxesComponent>(Locked);
    Axes.LockTranslationY = true;
    Axes.LockRotationY = true;

    constexpr f64 DeltaSec = 1.0 / 60.0;
    const auto StepTicks = [&](i32 Ticks) {
        for (i32 Tick = 0; Tick < Ticks; ++Tick) {
            plana::test::SyncPhysicsFromWorld(Physics, SimWorld, DeltaSec);
            plana::test::StepPhysics(Physics, SimWorld, DeltaSec);
            plana::test::SyncPhysicsToWorld(Physics, SimWorld);
        }
    };
    StepTicks(30);

    // Without LockedAxes the ball falls and spins; with Y locked it stays at its height and does not turn about Y,
    // while it still moves along the free Z axis.
    CHECK(SimWorld.TryGet<world::TransformComponent>(Free)->Position.Y < 9.0);
    CHECK(SimWorld.TryGet<physics::RigidBodyRuntimeComponent>(Free)->AngularVelocityRadPerSec.y > 1.0f);
    CHECK(SimWorld.TryGet<world::TransformComponent>(Locked)->Position.Y == Catch::Approx(10.0).margin(1e-3));
    CHECK(
        SimWorld.TryGet<physics::RigidBodyRuntimeComponent>(Locked)->AngularVelocityRadPerSec.y == Catch::Approx(0.0f)
    );
    CHECK(SimWorld.TryGet<world::TransformComponent>(Locked)->Position.Z == Catch::Approx(1.0).margin(0.05));

    // Adding LockedAxes to a live body locks it from the next step on.
    SimWorld.AddOrReplace<physics::LockedAxesComponent>(Free).LockTranslationY = true;
    StepTicks(1);
    const f64 HeldY = SimWorld.TryGet<world::TransformComponent>(Free)->Position.Y;
    StepTicks(10);
    CHECK(SimWorld.TryGet<world::TransformComponent>(Free)->Position.Y == Catch::Approx(HeldY).margin(1e-3));

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("A body rebuilt for a new layer keeps its velocity and matches a body built fresh", "[physics]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);

    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);

    physics::PhysicsWorld Physics;
    REQUIRE(Physics.Initialize(Jobs));

    // Y translation and X rotation locked, so the balls float and differ from a body built without LockedAxes.
    const auto SpawnBall = [&](const char* Name, const core::WorldPosition64& Position, physics::PhysicsLayer Layer) {
        const world::EntityId Ball = SimWorld.Spawn(Name);
        SimWorld.AddOrReplace<world::TransformComponent>(Ball).Position = Position;
        auto& RigidBody = SimWorld.AddOrReplace<physics::RigidBodyComponent>(Ball);
        RigidBody.Layer = Layer;
        RigidBody.LinearDamping = 0.4f;
        RigidBody.AngularDamping = 0.3f;
        RigidBody.AllowSleeping = false;
        auto& Collider = SimWorld.AddOrReplace<physics::ColliderComponent>(Ball);
        Collider.Shape = physics::ColliderShapeKind::Sphere;
        Collider.Radius = 0.25f;
        auto& Axes = SimWorld.AddOrReplace<physics::LockedAxesComponent>(Ball);
        Axes.LockTranslationY = true;
        Axes.LockRotationX = true;
        return Ball;
    };
    constexpr f64 DeltaSec = 1.0 / 60.0;
    const auto StepTicks = [&](i32 Ticks) {
        for (i32 Tick = 0; Tick < Ticks; ++Tick) {
            plana::test::SyncPhysicsFromWorld(Physics, SimWorld, DeltaSec);
            plana::test::StepPhysics(Physics, SimWorld, DeltaSec);
            plana::test::SyncPhysicsToWorld(Physics, SimWorld);
        }
    };
    const auto BodyIdOf = [&](world::EntityId Entity) {
        return Physics.InspectEntity(SimWorld, Entity).Find("rigid_body")->Find("jolt_body_id")->AsU64().value_or(0u);
    };
    const auto RuntimeOf = [&](world::EntityId Entity) {
        return *SimWorld.TryGet<physics::RigidBodyRuntimeComponent>(Entity);
    };

    const world::EntityId Rebuilt =
        SpawnBall("Rebuilt", core::WorldPosition64{0.0, 10.0, 0.0}, physics::PhysicsLayer::DynamicProp);
    SimWorld.TryGet<physics::RigidBodyComponent>(Rebuilt)->InitialLinearVelocityMps = core::Vec3{0.0f, 0.0f, 2.0f};
    StepTicks(1);
    CHECK(RuntimeOf(Rebuilt).LinearVelocityMps.z > 1.9f);

    // A velocity other than the initial one, then a layer change, which rebuilds the body.
    SimWorld.SendRequest(
        physics::SetVelocityRequest{
            .Target = SimWorld.MakeRef(Rebuilt),
            .LinearVelocityMps = core::Vec3{1.0f, 0.0f, -3.0f},
            .AngularVelocityRadPerSec = core::Vec3{0.5f, 2.0f, 0.0f},
        }
    );
    StepTicks(1);
    const u64 BodyIdBefore = BodyIdOf(Rebuilt);
    const physics::RigidBodyRuntimeComponent VelocityBefore = RuntimeOf(Rebuilt);
    REQUIRE(VelocityBefore.LinearVelocityMps.z < -2.5f);
    SimWorld.TryGet<physics::RigidBodyComponent>(Rebuilt)->Layer = physics::PhysicsLayer::Debris;

    // The same body built fresh on the new layer, 5 m to the side, starting at the velocity the rebuilt one had.
    const core::WorldPosition64 RebuiltStart = SimWorld.TryGet<world::TransformComponent>(Rebuilt)->Position;
    const core::WorldPosition64 FreshStart{RebuiltStart.X + 5.0, RebuiltStart.Y, RebuiltStart.Z};
    const world::EntityId Fresh = SpawnBall("Fresh", FreshStart, physics::PhysicsLayer::Debris);
    auto& FreshBody = *SimWorld.TryGet<physics::RigidBodyComponent>(Fresh);
    FreshBody.InitialLinearVelocityMps = VelocityBefore.LinearVelocityMps;
    FreshBody.InitialAngularVelocityRadPerSec = VelocityBefore.AngularVelocityRadPerSec;

    StepTicks(1);
    CHECK(BodyIdOf(Rebuilt) != BodyIdBefore);
    StepTicks(19);

    // Damping and locked axes act on both alike, so the two still move and turn the same.
    const physics::RigidBodyRuntimeComponent RebuiltRun = RuntimeOf(Rebuilt);
    const physics::RigidBodyRuntimeComponent FreshRun = RuntimeOf(Fresh);
    for (i32 Axis = 0; Axis < 3; ++Axis) {
        CHECK(RebuiltRun.LinearVelocityMps[Axis] == Catch::Approx(FreshRun.LinearVelocityMps[Axis]).margin(1e-4));
        CHECK(
            RebuiltRun.AngularVelocityRadPerSec[Axis] ==
            Catch::Approx(FreshRun.AngularVelocityRadPerSec[Axis]).margin(1e-4)
        );
    }
    CHECK(RebuiltRun.AngularVelocityRadPerSec.x == Catch::Approx(0.0f));
    const core::WorldPosition64 RebuiltEnd = SimWorld.TryGet<world::TransformComponent>(Rebuilt)->Position;
    const core::WorldPosition64 FreshEnd = SimWorld.TryGet<world::TransformComponent>(Fresh)->Position;
    CHECK(RebuiltEnd.X - RebuiltStart.X == Catch::Approx(FreshEnd.X - FreshStart.X).margin(1e-4));
    CHECK(RebuiltEnd.Y == Catch::Approx(RebuiltStart.Y).margin(1e-3));
    CHECK(RebuiltEnd.Z - RebuiltStart.Z == Catch::Approx(FreshEnd.Z - FreshStart.Z).margin(1e-4));

    Physics.Shutdown();
    Jobs.Shutdown();
}
