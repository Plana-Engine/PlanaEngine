#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cmath>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestPhysicsSync.h"
#include "TestRecordedLog.h"
#include "TestRuntimeConfig.h"
#include "plana/core/JobPool.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/physics/SurfaceType.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/DebugDrawBuffer.h"
#include "plana/world/World.h"

TEST_CASE("Jolt JPH_DOUBLE_PRECISION large-world collision, raycasts, sweeps, and SurfaceType", "[physics]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::core::JobPool Jobs;
    Jobs.Initialize(2);

    plana::world::World SimWorld;
    plana::physics::PhysicsWorld::RegisterComponents(SimWorld);

    plana::physics::PhysicsWorld Physics;
    Physics.Initialize(Jobs);
    REQUIRE(plana::physics::PhysicsWorld::IsDoublePrecision());

    const plana::core::WorldPosition64 BaseAnchor{50000.0, 100.0, -50000.0};

    const plana::world::EntityId Ground = SimWorld.Spawn("AsphaltFloor");
    {
        plana::world::TransformComponent Transform{};
        Transform.Position = plana::core::WorldPosition64{BaseAnchor.X, BaseAnchor.Y - 0.5, BaseAnchor.Z};
        SimWorld.AddOrReplace<plana::world::TransformComponent>(Ground, Transform);
        auto& Column = SimWorld.AddOrReplace<plana::physics::ColliderComponent>(Ground);
        Column.Shape = plana::physics::ColliderShapeKind::Box;
        Column.HalfExtentsM = plana::core::Vec3{25.0f, 0.5f, 25.0f};
        Column.Surface = plana::physics::SurfaceType::Asphalt;
    }

    const plana::world::EntityId Crate = SimWorld.Spawn("DroppedCrate");
    {
        plana::world::TransformComponent Transform{};
        Transform.Position = plana::core::WorldPosition64{BaseAnchor.X, BaseAnchor.Y + 4.0, BaseAnchor.Z};
        SimWorld.AddOrReplace<plana::world::TransformComponent>(Crate, Transform);
        auto& RigidBody = SimWorld.AddOrReplace<plana::physics::RigidBodyComponent>(Crate);
        RigidBody.MotionKind = plana::physics::BodyMotionKind::Dynamic;
        RigidBody.MassKg = 40.0f;
        auto& Column = SimWorld.AddOrReplace<plana::physics::ColliderComponent>(Crate);
        Column.Shape = plana::physics::ColliderShapeKind::Box;
        Column.HalfExtentsM = plana::core::Vec3{0.5f, 0.5f, 0.5f};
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

    plana::physics::RaycastQuery RayQ{};
    RayQ.Origin = plana::core::WorldPosition64{BaseAnchor.X, BaseAnchor.Y + 10.0, BaseAnchor.Z};
    RayQ.Direction = plana::core::Vec3{0.0f, -1.0f, 0.0f};
    RayQ.MaxDistance = 20.0;

    const plana::physics::RaycastHit HitCrate = Physics.RaycastClosest(RayQ);
    REQUIRE(HitCrate.Hit);
    CHECK(HitCrate.Entity == Crate);
    CHECK(HitCrate.Surface == plana::physics::SurfaceType::Metal);
    CHECK(HitCrate.Position.Y == Catch::Approx(BaseAnchor.Y + 1.0).margin(0.03));

    RayQ.Filter.IgnoreEntities = std::span<const plana::world::EntityId>(&Crate, 1u);
    const plana::physics::RaycastHit HitFloor = Physics.RaycastClosest(RayQ);
    REQUIRE(HitFloor.Hit);
    CHECK(HitFloor.Entity == Ground);
    CHECK(HitFloor.Surface == plana::physics::SurfaceType::Asphalt);
    CHECK(HitFloor.Position.Y == Catch::Approx(BaseAnchor.Y).margin(0.01));

    plana::physics::SphereSweepQuery SweepQ{};
    SweepQ.Start = plana::core::WorldPosition64{BaseAnchor.X - 3.0, BaseAnchor.Y + 0.5, BaseAnchor.Z};
    SweepQ.End = plana::core::WorldPosition64{BaseAnchor.X + 3.0, BaseAnchor.Y + 0.5, BaseAnchor.Z};
    SweepQ.Radius = 0.25f;
    const plana::physics::SweepHit SweepResult = Physics.SweepSphereClosest(SweepQ);
    REQUIRE(SweepResult.Hit);
    CHECK(SweepResult.Entity == Crate);
    CHECK(SweepResult.Fraction < 0.5);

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

    REQUIRE(SimWorld.PatchTuning("surface_materials", plana::core::Json{{"asphalt_traction_scale", 1.25f}}));
    CHECK(
        SimWorld.GetTuning<plana::physics::SurfaceMaterialsTuningParams>()
            .Get(plana::physics::SurfaceType::Asphalt)
            .TractionScale == Catch::Approx(1.25f)
    );

    const plana::core::Json Inspected = Physics.Inspect(SimWorld);
    CHECK(Inspected["initialized"] == true);
    CHECK(Inspected["double_precision"] == true);
    CHECK(Inspected["total_bodies"] == 2);

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("Multi-instance PhysicsWorld concurrent isolation", "[physics][multiinstance]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::core::JobPool JobsA;
    plana::core::JobPool JobsB;
    JobsA.Initialize(2);
    JobsB.Initialize(2);

    plana::world::World WorldA;
    plana::world::World WorldB;
    plana::physics::PhysicsWorld::RegisterComponents(WorldA);
    plana::physics::PhysicsWorld::RegisterComponents(WorldB);

    plana::physics::PhysicsWorld PhysicsA;
    plana::physics::PhysicsWorld PhysicsB;
    PhysicsA.Initialize(JobsA);
    PhysicsB.Initialize(JobsB, nullptr, {.Gravity = plana::core::Vec3{0.0f, 0.0f, 0.0f}});

    const auto SpawnBall = [](plana::world::World& TargetWorld) {
        const plana::world::EntityId Ball = TargetWorld.Spawn("Ball");
        plana::world::TransformComponent Transform{};
        Transform.Position = plana::core::WorldPosition64{0.0, 10.0, 0.0};
        TargetWorld.AddOrReplace<plana::world::TransformComponent>(Ball, Transform);
        auto& RigidBody = TargetWorld.AddOrReplace<plana::physics::RigidBodyComponent>(Ball);
        RigidBody.MotionKind = plana::physics::BodyMotionKind::Dynamic;
        auto& Column = TargetWorld.AddOrReplace<plana::physics::ColliderComponent>(Ball);
        Column.Shape = plana::physics::ColliderShapeKind::Sphere;
        Column.RadiusM = 0.5f;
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

    CHECK(WorldA.Get<plana::world::TransformComponent>(BallA).Position.Y < 6.0);
    CHECK(WorldB.Get<plana::world::TransformComponent>(BallB).Position.Y == Catch::Approx(10.0).margin(1e-5));

    PhysicsA.Shutdown();
    PhysicsB.Shutdown();
    JobsA.Shutdown();
    JobsB.Shutdown();
}

TEST_CASE("Character facing matches TransformComponent::GetForward (-Z forward convention)", "[physics][convention]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::core::JobPool Jobs;
    Jobs.Initialize(2);

    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);

    physics::PhysicsWorld Physics;
    Physics.Initialize(Jobs);

    const world::EntityId Floor = SimWorld.Spawn("Floor");
    SimWorld.AddOrReplace<world::TransformComponent>(
        Floor,
        world::TransformComponent{.Position = plana::core::WorldPosition64{0.0, -0.5, 0.0}}
    );
    auto& FloorCollider = SimWorld.AddOrReplace<physics::ColliderComponent>(Floor);
    FloorCollider.Shape = physics::ColliderShapeKind::Box;
    FloorCollider.HalfExtentsM = plana::core::Vec3{200.0f, 0.5f, 200.0f};

    const world::EntityId Walker = SimWorld.Spawn("Walker");
    SimWorld.AddOrReplace<world::TransformComponent>(
        Walker,
        world::TransformComponent{.Position = plana::core::WorldPosition64{0.0, 0.95, 0.0}}
    );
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

    const f32 Yaw = glm::radians(60.0f);
    const core::Vec3 ExpectedForward{-std::sin(Yaw), 0.0f, -std::cos(Yaw)};
    CHECK(glm::dot(core::YawForward(Yaw), ExpectedForward) > 0.9999f);
    auto& MoveIntent = SimWorld.AddOrReplace<physics::CharacterMoveInputComponent>(Walker);
    MoveIntent.ReferenceYawRad = core::Radians{Yaw};
    MoveIntent.MoveInput = core::Vec2{0.0f, 1.0f};
    StepTicks(120);

    const plana::core::Vec3 Velocity = SimWorld.Get<physics::CharacterControllerRuntimeComponent>(Walker).VelocityMps;
    const plana::core::Vec3 HorizontalVelocity{Velocity.x, 0.0f, Velocity.z};
    REQUIRE(glm::length(HorizontalVelocity) > 0.5f);
    CHECK(glm::dot(glm::normalize(HorizontalVelocity), ExpectedForward) > 0.99f);

    const auto* Transform = SimWorld.TryGet<world::TransformComponent>(Walker);
    REQUIRE(Transform != nullptr);
    CHECK(glm::dot(Transform->GetForward(), ExpectedForward) > 0.99f);

    const plana::core::Vec3 ExpectedRight{std::cos(Yaw), 0.0f, -std::sin(Yaw)};
    CHECK(glm::dot(plana::core::YawRight(Yaw), ExpectedRight) > 0.9999f);
    CHECK(glm::dot(Transform->GetRight(), ExpectedRight) > 0.99f);
    SimWorld.GetOrAdd<physics::CharacterMoveInputComponent>(Walker).MoveInput = core::Vec2{0.0f, 0.0f};
    StepTicks(90);
    SimWorld.GetOrAdd<physics::CharacterMoveInputComponent>(Walker).MoveInput = core::Vec2{1.0f, 0.0f};
    StepTicks(6);
    const plana::core::Vec3 StrafeVelocity =
        SimWorld.Get<physics::CharacterControllerRuntimeComponent>(Walker).VelocityMps;
    const plana::core::Vec3 StrafeHorizontal{StrafeVelocity.x, 0.0f, StrafeVelocity.z};
    REQUIRE(glm::length(StrafeHorizontal) > 0.1f);
    CHECK(glm::dot(glm::normalize(StrafeHorizontal), ExpectedRight) > 0.95f);

    SimWorld.GetOrAdd<physics::CharacterMoveInputComponent>(Walker).MoveInput = core::Vec2{0.0f, 1.0f};
    StepTicks(120);
    SimWorld.GetOrAdd<physics::CharacterMoveInputComponent>(Walker).MoveInput = core::Vec2{0.0f, -1.0f};
    const f32 TurnSpeedDegPerSec = physics::CharacterControllerComponent{}.TurnSpeedDegPerSec;
    const f32 MaxTickTurnRad = glm::radians(TurnSpeedDegPerSec) * static_cast<f32>(DeltaSec);
    for (plana::i32 Tick = 0; Tick < 120; ++Tick) {
        const plana::core::Vec3 Before = SimWorld.Get<world::TransformComponent>(Walker).GetForward();
        StepTicks(1);
        const plana::core::Vec3 After = SimWorld.Get<world::TransformComponent>(Walker).GetForward();
        CHECK(std::acos(std::clamp(glm::dot(Before, After), -1.0f, 1.0f)) < MaxTickTurnRad * 1.05f);
    }
    CHECK(glm::dot(SimWorld.Get<world::TransformComponent>(Walker).GetForward(), ExpectedForward) < -0.99f);

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE(
    "Ground turn friction swings a walking character's velocity around without losing speed",
    "[physics][character]"
) {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const auto SlowestTurnSpeed = [](f32 TurnFrictionPerSec) {
        plana::core::JobPool Jobs;
        Jobs.Initialize(2);
        world::World SimWorld;
        physics::PhysicsWorld::RegisterComponents(SimWorld);
        physics::PhysicsWorld Physics;
        Physics.Initialize(Jobs);

        const world::EntityId Floor = SimWorld.Spawn("Floor");
        SimWorld.AddOrReplace<world::TransformComponent>(
            Floor,
            world::TransformComponent{.Position = plana::core::WorldPosition64{0.0, -0.5, 0.0}}
        );
        auto& FloorCollider = SimWorld.AddOrReplace<physics::ColliderComponent>(Floor);
        FloorCollider.Shape = physics::ColliderShapeKind::Box;
        FloorCollider.HalfExtentsM = plana::core::Vec3{200.0f, 0.5f, 200.0f};
        const world::EntityId Walker = SimWorld.Spawn("Walker");
        SimWorld.AddOrReplace<world::TransformComponent>(
            Walker,
            world::TransformComponent{.Position = core::WorldPosition64{0.0, 0.95, 0.0}}
        );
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
                SimWorld.Get<physics::CharacterControllerRuntimeComponent>(Walker).VelocityMps;
            Slowest = std::min(Slowest, glm::length(plana::core::Vec2{Velocity.x, Velocity.z}));
        }
        Physics.Shutdown();
        Jobs.Shutdown();
        return Slowest;
    };

    const f32 Plain = SlowestTurnSpeed(0.0f);
    const f32 Swung = SlowestTurnSpeed(8.0f);
    INFO("slowest speed without friction " << Plain << ", with " << Swung);
    CHECK(Plain < 1.5f * 0.8f);
    CHECK(Swung > 1.5f * 0.98f);
}

TEST_CASE(
    "Physics carried state lives in components and survives a rebuild of the Jolt tracking tables",
    "[physics][ecs][state]"
) {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::core::JobPool Jobs;
    Jobs.Initialize(2);

    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);

    physics::PhysicsWorld Physics;
    Physics.Initialize(Jobs);

    const world::EntityId Floor = SimWorld.Spawn("Floor");
    SimWorld.AddOrReplace<world::TransformComponent>(
        Floor,
        world::TransformComponent{.Position = plana::core::WorldPosition64{0.0, -0.5, 0.0}}
    );
    auto& FloorCollider = SimWorld.AddOrReplace<physics::ColliderComponent>(Floor);
    FloorCollider.Shape = physics::ColliderShapeKind::Box;
    FloorCollider.HalfExtentsM = plana::core::Vec3{200.0f, 0.5f, 200.0f};
    FloorCollider.Surface = physics::SurfaceType::Asphalt;

    const world::EntityId Walker = SimWorld.Spawn("Walker");
    SimWorld.AddOrReplace<world::TransformComponent>(
        Walker,
        world::TransformComponent{.Position = plana::core::WorldPosition64{0.0, 0.95, 0.0}}
    );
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
        return SimWorld.Get<physics::CharacterControllerRuntimeComponent>(Walker);
    };
    StepTicks(45);
    REQUIRE(CharacterRunOf().IsGrounded);

    CharacterOf().Crouch = true;
    StepTicks(3);
    REQUIRE(CharacterRunOf().UsingCrouchShape);
    SimWorld.SendRequest(physics::CharacterJumpRequest{.Target = SimWorld.MakeRef(Walker)});
    StepTicks(1);
    CHECK(CharacterRunOf().JumpBufferRemainingSec > 0.0f);
    CHECK(CharacterRunOf().CoyoteRemainingSec > 0.0f);
    CHECK(CharacterRunOf().VelocityMps.y < 1.0f);

    // Drop every Jolt record (as a scene reload or Fast Restart would) and rebuild from the world alone: standing up
    // on the next tick must fire the buffered jump.
    Physics.ResetSimulationState();
    CHECK(Physics.Inspect(SimWorld).Find("tracked_characters")->AsU64() == 0u);
    CharacterOf().Crouch = false;
    StepTicks(1);
    CHECK_FALSE(CharacterRunOf().UsingCrouchShape);
    CHECK(CharacterRunOf().VelocityMps.y > 2.0f);
    CHECK(CharacterRunOf().JumpBufferRemainingSec == 0.0f);

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("A character rising past a ledge edge cannot jump again in the air", "[physics][character]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::core::JobPool Jobs;
    Jobs.Initialize(2);

    constexpr f64 DeltaSec = 1.0 / 60.0;
    for (plana::i32 TakeOffStep = 0; TakeOffStep < 25; ++TakeOffStep) {
        world::World SimWorld;
        physics::PhysicsWorld::RegisterComponents(SimWorld);
        physics::PhysicsWorld Physics;
        Physics.Initialize(Jobs);

        const world::EntityId Floor = SimWorld.Spawn("Floor");
        SimWorld.AddOrReplace<world::TransformComponent>(
            Floor,
            world::TransformComponent{.Position = plana::core::WorldPosition64{0.0, -0.5, 0.0}}
        );
        SimWorld.AddOrReplace<physics::ColliderComponent>(Floor).HalfExtentsM = plana::core::Vec3{50.0f, 0.5f, 50.0f};
        const world::EntityId Ledge = SimWorld.Spawn("Ledge");
        SimWorld.AddOrReplace<world::TransformComponent>(
            Ledge,
            world::TransformComponent{.Position = plana::core::WorldPosition64{0.0, 0.3, 5.0}}
        );
        SimWorld.AddOrReplace<physics::ColliderComponent>(Ledge).HalfExtentsM = plana::core::Vec3{1.5f, 0.3f, 1.0f};

        const f64 TakeOffZ = 2.5 + (0.05 * static_cast<f64>(TakeOffStep));
        const world::EntityId Walker = SimWorld.Spawn("Walker");
        SimWorld.AddOrReplace<world::TransformComponent>(
            Walker,
            world::TransformComponent{.Position = plana::core::WorldPosition64{0.0, 0.05, 1.0}}
        );
        SimWorld.AddOrReplace<physics::CharacterControllerComponent>(Walker);
        const auto CharacterOf = [&]() -> physics::CharacterMoveInputComponent& {
            return SimWorld.GetOrAdd<physics::CharacterMoveInputComponent>(Walker);
        };
        const auto CharacterRunOf = [&]() -> const physics::CharacterControllerRuntimeComponent& {
            return SimWorld.Get<physics::CharacterControllerRuntimeComponent>(Walker);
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
            if (SimWorld.Get<world::TransformComponent>(Walker).Position.Z >= TakeOffZ) {
                break;
            }
            CharacterOf().MoveInput = plana::core::Vec2{0.0f, 1.0f};
            StepTick();
        }
        SimWorld.SendRequest(physics::CharacterJumpRequest{.Target = SimWorld.MakeRef(Walker)});
        StepTick();
        f32 PreviousRiseMps = CharacterRunOf().VelocityMps.y;
        REQUIRE(PreviousRiseMps > 2.0f);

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

TEST_CASE("Walking off a step is a step down, walking off a drop is a fall", "[physics][character]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::core::JobPool Jobs;
    Jobs.Initialize(2);

    constexpr f64 DeltaSec = 1.0 / 60.0;
    struct EdgeCase {
        f32 HeightM = 0.0f;
        bool StepsDown = false;
    };
    for (const EdgeCase Edge : {EdgeCase{.HeightM = 0.3f, .StepsDown = true}, EdgeCase{.HeightM = 2.0f}}) {
        INFO("edge height " << Edge.HeightM);
        world::World SimWorld;
        physics::PhysicsWorld::RegisterComponents(SimWorld);
        physics::PhysicsWorld Physics;
        Physics.Initialize(Jobs);

        const world::EntityId Floor = SimWorld.Spawn("Floor");
        SimWorld.AddOrReplace<world::TransformComponent>(
            Floor,
            world::TransformComponent{.Position = plana::core::WorldPosition64{0.0, -0.5, 0.0}}
        );
        SimWorld.AddOrReplace<physics::ColliderComponent>(Floor).HalfExtentsM = plana::core::Vec3{50.0f, 0.5f, 50.0f};
        const f32 HalfHeightM = Edge.HeightM * 0.5f;
        const world::EntityId Platform = SimWorld.Spawn("Platform");
        SimWorld.AddOrReplace<world::TransformComponent>(
            Platform,
            world::TransformComponent{.Position = plana::core::WorldPosition64{0.0, static_cast<f64>(HalfHeightM), 0.0}}
        );
        SimWorld.AddOrReplace<physics::ColliderComponent>(Platform).HalfExtentsM =
            plana::core::Vec3{1.0f, HalfHeightM, 1.0f};

        const world::EntityId Walker = SimWorld.Spawn("Walker");
        SimWorld.AddOrReplace<world::TransformComponent>(
            Walker,
            world::TransformComponent{
                .Position = plana::core::WorldPosition64{0.0, static_cast<f64>(Edge.HeightM) + 0.05, 0.0}
            }
        );
        SimWorld.AddOrReplace<physics::CharacterControllerComponent>(Walker);
        const auto CharacterRunOf = [&]() -> const physics::CharacterControllerRuntimeComponent& {
            return SimWorld.Get<physics::CharacterControllerRuntimeComponent>(Walker);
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

        bool LeftGround = false;
        for (plana::i32 Tick = 0; Tick < 90; ++Tick) {
            SimWorld.GetOrAdd<physics::CharacterMoveInputComponent>(Walker).MoveInput = plana::core::Vec2{0.0f, 1.0f};
            StepTick();
            const physics::CharacterControllerRuntimeComponent& CharacterRun = CharacterRunOf();
            LeftGround = LeftGround || !CharacterRun.IsGrounded;
        }
        CHECK(LeftGround != Edge.StepsDown);
        Physics.Shutdown();
    }
    Jobs.Shutdown();
}

TEST_CASE("A changed character field reaches that character only, while it runs", "[physics][character]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::core::JobPool Jobs;
    Jobs.Initialize(2);
    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);
    physics::PhysicsWorld Physics;
    Physics.Initialize(Jobs);

    const world::EntityId Floor = SimWorld.Spawn("Floor");
    SimWorld.AddOrReplace<world::TransformComponent>(
        Floor,
        world::TransformComponent{.Position = plana::core::WorldPosition64{0.0, -0.5, 0.0}}
    );
    SimWorld.AddOrReplace<physics::ColliderComponent>(Floor).HalfExtentsM = plana::core::Vec3{50.0f, 0.5f, 50.0f};
    const auto SpawnCharacter = [&](std::string_view Name, f64 X) {
        const world::EntityId Entity = SimWorld.Spawn(Name);
        SimWorld.AddOrReplace<world::TransformComponent>(
            Entity,
            world::TransformComponent{.Position = plana::core::WorldPosition64{X, 0.05, 0.0}}
        );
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

    auto* const Controller = SimWorld.TryGet<physics::CharacterControllerComponent>(Changed);
    Controller->StandingCylinderHalfHeightM -= 0.2f;
    Controller->JumpVelocityMps = 3.0f;
    StepTicks(2);
    CHECK(CapsuleTopM(-3.0) == Catch::Approx(TopBefore - 0.4).margin(0.02));
    CHECK(CapsuleTopM(3.0) == Catch::Approx(TopBefore).margin(0.02));

    SimWorld.SendRequest(physics::CharacterJumpRequest{.Target = SimWorld.MakeRef(Changed)});
    SimWorld.SendRequest(physics::CharacterJumpRequest{.Target = SimWorld.MakeRef(Other)});
    StepTicks(1);
    const auto UpSpeedMps = [&](world::EntityId Entity) {
        return SimWorld.Get<physics::CharacterControllerRuntimeComponent>(Entity).VelocityMps.y;
    };
    CHECK(UpSpeedMps(Changed) == Catch::Approx(3.0f).margin(0.3));
    CHECK(UpSpeedMps(Other) == Catch::Approx(5.4f).margin(0.3));

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("A jump with a takeoff delay leaves the ground once the push-off is over", "[physics][character]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::core::JobPool Jobs;
    Jobs.Initialize(2);
    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);
    physics::PhysicsWorld Physics;
    Physics.Initialize(Jobs);

    const world::EntityId Floor = SimWorld.Spawn("Floor");
    SimWorld.AddOrReplace<world::TransformComponent>(
        Floor,
        world::TransformComponent{.Position = plana::core::WorldPosition64{0.0, -0.5, 0.0}}
    );
    SimWorld.AddOrReplace<physics::ColliderComponent>(Floor).HalfExtentsM = plana::core::Vec3{50.0f, 0.5f, 50.0f};
    const world::EntityId Walker = SimWorld.Spawn("Walker");
    SimWorld.AddOrReplace<world::TransformComponent>(
        Walker,
        world::TransformComponent{.Position = plana::core::WorldPosition64{0.0, 0.05, 0.0}}
    );
    SimWorld.AddOrReplace<physics::CharacterControllerComponent>(Walker).JumpTakeoffDelaySec = 0.13f;
    const auto CharacterRunOf = [&]() -> const physics::CharacterControllerRuntimeComponent& {
        return SimWorld.Get<physics::CharacterControllerRuntimeComponent>(Walker);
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

    SimWorld.SendRequest(physics::CharacterJumpRequest{.Target = SimWorld.MakeRef(Walker)});
    for (plana::i32 Tick = 1; Tick <= 7; ++Tick) {
        if (Tick == 3) {
            SimWorld.SendRequest(physics::CharacterJumpRequest{.Target = SimWorld.MakeRef(Walker)});
        }
        StepTick();
        INFO("tick " << Tick);
        CHECK(CharacterRunOf().JumpTakeoffRemainingSec > 0.0f);
        CHECK(CharacterRunOf().VelocityMps.y < 0.5f);
    }
    StepTick();
    CHECK(CharacterRunOf().JumpTakeoffRemainingSec == 0.0f);
    CHECK(CharacterRunOf().VelocityMps.y > 2.0f);

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("A jump asked for before external control does not go off when the control ends", "[physics][character]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::core::JobPool Jobs;
    Jobs.Initialize(2);
    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);
    physics::PhysicsWorld Physics;
    Physics.Initialize(Jobs);

    const world::EntityId Floor = SimWorld.Spawn("Floor");
    SimWorld.AddOrReplace<world::TransformComponent>(
        Floor,
        world::TransformComponent{.Position = plana::core::WorldPosition64{0.0, -0.5, 0.0}}
    );
    SimWorld.AddOrReplace<physics::ColliderComponent>(Floor).HalfExtentsM = plana::core::Vec3{50.0f, 0.5f, 50.0f};
    const world::EntityId Walker = SimWorld.Spawn("Walker");
    SimWorld.AddOrReplace<world::TransformComponent>(
        Walker,
        world::TransformComponent{.Position = plana::core::WorldPosition64{0.0, 0.05, 0.0}}
    );
    SimWorld.AddOrReplace<physics::CharacterControllerComponent>(Walker).JumpTakeoffDelaySec = 0.13f;
    const auto CharacterRunOf = [&]() -> const physics::CharacterControllerRuntimeComponent& {
        return SimWorld.Get<physics::CharacterControllerRuntimeComponent>(Walker);
    };
    const auto StepTicks = [&](i32 Count) {
        for (i32 Tick = 0; Tick < Count; ++Tick) {
            plana::test::SyncPhysicsFromWorld(Physics, SimWorld, 1.0 / 60.0);
            plana::test::StepPhysics(Physics, SimWorld, 1.0 / 60.0);
            plana::test::SyncPhysicsToWorld(Physics, SimWorld);
        }
    };
    StepTicks(20);
    REQUIRE(CharacterRunOf().IsGrounded);

    SimWorld.SendRequest(physics::CharacterJumpRequest{.Target = SimWorld.MakeRef(Walker)});
    StepTicks(2);
    REQUIRE(CharacterRunOf().JumpTakeoffRemainingSec > 0.0f);
    SimWorld.AddOrReplace<physics::CharacterExternalControlComponent>(Walker);
    StepTicks(1);
    CHECK(CharacterRunOf().JumpTakeoffRemainingSec == 0.0f);
    SimWorld.Remove<physics::CharacterExternalControlComponent>(Walker);
    for (i32 Tick = 0; Tick < 30; ++Tick) {
        StepTicks(1);
        INFO("tick " << Tick);
        CHECK(CharacterRunOf().VelocityMps.y < 0.5f);
    }

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("A jump under a low ceiling falls at once instead of hanging on it", "[physics][character]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;
    constexpr f64 DeltaSec = 1.0 / 60.0;
    plana::core::JobPool Jobs;
    Jobs.Initialize(2);
    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);
    physics::PhysicsWorld Physics;
    Physics.Initialize(Jobs);

    for (const f64 CenterY : {-0.5, 2.9}) {
        const world::EntityId Slab = SimWorld.Spawn(CenterY < 0.0 ? "Floor" : "Ceiling");
        SimWorld.AddOrReplace<world::TransformComponent>(
            Slab,
            world::TransformComponent{.Position = plana::core::WorldPosition64{0.0, CenterY, 0.0}}
        );
        SimWorld.AddOrReplace<physics::ColliderComponent>(Slab).HalfExtentsM = plana::core::Vec3{50.0f, 0.5f, 50.0f};
    }
    const world::EntityId Walker = SimWorld.Spawn("Walker");
    SimWorld.AddOrReplace<world::TransformComponent>(
        Walker,
        world::TransformComponent{.Position = plana::core::WorldPosition64{0.0, 0.05, 0.0}}
    );
    // Without grace periods a jump asked for on the ground still jumps.
    auto& Character = SimWorld.AddOrReplace<physics::CharacterControllerComponent>(Walker);
    Character.CoyoteTimeSec = 0.0f;
    Character.JumpBufferTimeSec = 0.0f;
    const auto StepTick = [&]() -> const physics::CharacterControllerRuntimeComponent& {
        plana::test::SyncPhysicsFromWorld(Physics, SimWorld, DeltaSec);
        plana::test::StepPhysics(Physics, SimWorld, DeltaSec);
        plana::test::SyncPhysicsToWorld(Physics, SimWorld);
        return SimWorld.Get<physics::CharacterControllerRuntimeComponent>(Walker);
    };
    for (plana::i32 Tick = 0; Tick < 20; ++Tick) {
        StepTick();
    }
    REQUIRE(StepTick().IsGrounded);

    SimWorld.SendRequest(physics::CharacterJumpRequest{.Target = SimWorld.MakeRef(Walker)});
    REQUIRE(StepTick().VelocityMps.y > 2.0f);
    plana::i32 TicksAtCeiling = 0;
    f64 PreviousY = SimWorld.Get<world::TransformComponent>(Walker).Position.Y;
    plana::i32 AirTicks = 0;
    while (!StepTick().IsGrounded && AirTicks < 120) {
        const f64 PositionY = SimWorld.Get<world::TransformComponent>(Walker).Position.Y;
        TicksAtCeiling += PositionY > 0.3 && std::abs(PositionY - PreviousY) < 1e-3 ? 1 : 0;
        PreviousY = PositionY;
        ++AirTicks;
    }
    INFO("in the air for " << AirTicks << " ticks, " << TicksAtCeiling << " of them at the ceiling");
    CHECK(TicksAtCeiling <= 2);
    CHECK(AirTicks < 40);

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("A character's facing follows the animation's own turn as far as its tuning says", "[physics][character]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    static constexpr f64 TickSec = 1.0 / 60.0;
    const auto TurnAfterTenTicks = [](f32 Blend, f32 AnimationDeg) {
        plana::core::JobPool Jobs;
        Jobs.Initialize(2);
        world::World SimWorld;
        physics::PhysicsWorld::RegisterComponents(SimWorld);
        physics::PhysicsWorld Physics;
        Physics.Initialize(Jobs);

        const world::EntityId Floor = SimWorld.Spawn("Floor");
        SimWorld.AddOrReplace<world::TransformComponent>(
            Floor,
            world::TransformComponent{.Position = plana::core::WorldPosition64{0.0, -0.5, 0.0}}
        );
        auto& FloorCollider = SimWorld.AddOrReplace<physics::ColliderComponent>(Floor);
        FloorCollider.Shape = physics::ColliderShapeKind::Box;
        FloorCollider.HalfExtentsM = plana::core::Vec3{200.0f, 0.5f, 200.0f};
        const world::EntityId Walker = SimWorld.Spawn("Walker");
        SimWorld.AddOrReplace<world::TransformComponent>(
            Walker,
            world::TransformComponent{.Position = plana::core::WorldPosition64{0.0, 0.95, 0.0}}
        );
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
        const plana::core::Vec3 Before = SimWorld.Get<world::TransformComponent>(Walker).GetForward();
        SimWorld.GetOrAdd<physics::CharacterMoveInputComponent>(Walker).MoveInput = core::Vec2{1.0f, 0.0f};
        StepTicks(10, -AnimationDeg, true);
        const plana::core::Vec3 After = SimWorld.Get<world::TransformComponent>(Walker).GetForward();
        Physics.Shutdown();
        Jobs.Shutdown();
        return glm::degrees(std::acos(std::clamp(glm::dot(Before, After), -1.0f, 1.0f)));
    };

    const f32 OwnDeg = TurnAfterTenTicks(0.0f, 1.0f);
    CHECK(OwnDeg > 45.0f);
    CHECK(TurnAfterTenTicks(0.0f, 0.0f) == Catch::Approx(OwnDeg).margin(0.01f));
    CHECK(TurnAfterTenTicks(1.0f, 1.0f) == Catch::Approx(10.0f).margin(0.5f));
    const f32 HalfDeg = TurnAfterTenTicks(0.5f, 1.0f);
    CHECK(HalfDeg > 12.0f);
    CHECK(HalfDeg < OwnDeg - 2.0f);
    CHECK(TurnAfterTenTicks(1.0f, 20.0f) == Catch::Approx(90.0f).margin(1.0f));
    const f32 AwayDeg = TurnAfterTenTicks(1.0f, -5.0f);
    CHECK(AwayDeg > 0.5f);
    CHECK(AwayDeg < OwnDeg * 0.15f);
    CHECK(TurnAfterTenTicks(1.0f, 0.0f) == Catch::Approx(AwayDeg).margin(0.01f));
}

TEST_CASE("Physics owns what it moves: teleport and velocity go through requests", "[physics][write-owner]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::core::JobPool Jobs;
    Jobs.Initialize(2);

    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);

    physics::PhysicsWorld Physics;
    Physics.Initialize(Jobs, nullptr, {.Gravity = plana::core::Vec3{0.0f, 0.0f, 0.0f}});

    const auto SpawnBody = [&](const char* Name, physics::BodyMotionKind Motion, f64 X) {
        const world::EntityId Body = SimWorld.Spawn(Name);
        SimWorld.AddOrReplace<world::TransformComponent>(
            Body,
            world::TransformComponent{.Position = plana::core::WorldPosition64{X, 5.0, 0.0}}
        );
        auto& RigidBody = SimWorld.AddOrReplace<physics::RigidBodyComponent>(Body);
        RigidBody.MotionKind = Motion;
        RigidBody.LinearDampingPerSec = 0.0f;
        RigidBody.InitialLinearVelocityMps = plana::core::Vec3{0.0f, 0.0f, 2.0f};
        auto& Collider = SimWorld.AddOrReplace<physics::ColliderComponent>(Body);
        Collider.Shape = physics::ColliderShapeKind::Sphere;
        Collider.RadiusM = 0.25f;
        return Body;
    };
    const world::EntityId Ball = SpawnBody("Ball", physics::BodyMotionKind::Dynamic, 0.0);
    const world::EntityId Platform = SpawnBody("Platform", physics::BodyMotionKind::Kinematic, 10.0);
    const world::EntityId Walker = SimWorld.Spawn("Walker");
    SimWorld.AddOrReplace<world::TransformComponent>(
        Walker,
        world::TransformComponent{.Position = plana::core::WorldPosition64{-10.0, 0.0, 0.0}}
    );
    SimWorld.AddOrReplace<physics::CharacterControllerComponent>(Walker);

    CHECK(physics::TransformMovedByPhysics(SimWorld, Ball));
    CHECK_FALSE(physics::TransformMovedByPhysics(SimWorld, Platform));
    CHECK(physics::TransformMovedByPhysics(SimWorld, Walker));
    SimWorld.AddOrReplace<physics::CharacterExternalControlComponent>(Walker);
    CHECK_FALSE(physics::TransformMovedByPhysics(SimWorld, Walker));
    SimWorld.Remove<physics::CharacterExternalControlComponent>(Walker);

    constexpr f64 DeltaSec = 1.0 / 60.0;
    const auto StepTicks = [&](i32 Ticks) {
        for (i32 Tick = 0; Tick < Ticks; ++Tick) {
            plana::test::SyncPhysicsFromWorld(Physics, SimWorld, DeltaSec);
            plana::test::StepPhysics(Physics, SimWorld, DeltaSec);
            plana::test::SyncPhysicsToWorld(Physics, SimWorld);
        }
    };
    StepTicks(30);

    const auto* BallRun = SimWorld.TryGet<physics::RigidBodyRuntimeComponent>(Ball);
    REQUIRE(BallRun != nullptr);
    CHECK(BallRun->LinearVelocityMps.z == Catch::Approx(2.0f).margin(1e-3));
    CHECK(SimWorld.Get<world::TransformComponent>(Ball).Position.Z == Catch::Approx(1.0).margin(0.05));

    {
        auto Edited = SimWorld.Get<world::TransformComponent>(Ball);
        Edited.Position = plana::core::WorldPosition64{50.0, 5.0, 0.0};
        SimWorld.Set(Ball, Edited);
    }
    StepTicks(1);
    CHECK(SimWorld.Get<world::TransformComponent>(Ball).Position.X == Catch::Approx(0.0).margin(1e-3));

    SimWorld.SendRequest(
        physics::TeleportRequest{
            .Target = SimWorld.MakeRef(Ball),
            .Position = plana::core::WorldPosition64{3.0, 5.0, 0.0},
            .Rotation = plana::core::Quat{1.0f, 0.0f, 0.0f, 0.0f},
        }
    );
    StepTicks(1);
    CHECK(SimWorld.Get<world::TransformComponent>(Ball).Position.X == Catch::Approx(3.0).margin(1e-3));
    CHECK(SimWorld.Get<world::TransformComponent>(Ball).Position.Z == Catch::Approx(0.0).margin(1e-3));
    CHECK(BallRun->LinearVelocityMps.z == Catch::Approx(0.0f).margin(1e-3));

    SimWorld.SendRequest(
        physics::SetBodyVelocityRequest{
            .Target = SimWorld.MakeRef(Ball),
            .LinearVelocityMps = plana::core::Vec3{9.0f, 0.0f, 0.0f}
        }
    );
    SimWorld.SendRequest(
        physics::SetBodyVelocityRequest{
            .Target = SimWorld.MakeRef(Ball),
            .LinearVelocityMps = plana::core::Vec3{0.0f, 4.0f, 0.0f}
        }
    );
    StepTicks(1);
    CHECK(BallRun->LinearVelocityMps.x == Catch::Approx(0.0f).margin(1e-3));
    CHECK(BallRun->LinearVelocityMps.y == Catch::Approx(4.0f).margin(1e-3));

    {
        auto Edited = SimWorld.Get<world::TransformComponent>(Platform);
        Edited.Position = plana::core::WorldPosition64{10.0, 5.0, 1.0};
        SimWorld.Set(Platform, Edited);
    }
    StepTicks(1);
    CHECK(SimWorld.Get<world::TransformComponent>(Platform).Position.Z == Catch::Approx(1.0));
    CHECK(SimWorld.Get<physics::RigidBodyRuntimeComponent>(Platform).LinearVelocityMps.z > 1.0f);
    SimWorld.SendRequest(
        physics::TeleportRequest{
            .Target = SimWorld.MakeRef(Platform),
            .Position = plana::core::WorldPosition64{0.0, 0.0, 0.0}
        }
    );
    SimWorld.SendRequest(
        physics::SetBodyVelocityRequest{
            .Target = SimWorld.MakeRef(Platform),
            .LinearVelocityMps = plana::core::Vec3{0.0f, 7.0f, 0.0f}
        }
    );
    StepTicks(1);
    CHECK(SimWorld.Get<world::TransformComponent>(Platform).Position.X == Catch::Approx(10.0));
    CHECK(SimWorld.Get<physics::RigidBodyRuntimeComponent>(Platform).LinearVelocityMps.y < 1.0f);

    const plana::core::WorldPosition64 WalkerStart = SimWorld.Get<world::TransformComponent>(Walker).Position;
    {
        auto Edited = SimWorld.Get<world::TransformComponent>(Walker);
        Edited.Position = plana::core::WorldPosition64{-20.0, 0.0, 0.0};
        SimWorld.Set(Walker, Edited);
    }
    StepTicks(1);
    CHECK(SimWorld.Get<world::TransformComponent>(Walker).Position.X == Catch::Approx(WalkerStart.X).margin(1e-3));
    SimWorld.SendRequest(
        physics::TeleportRequest{
            .Target = SimWorld.MakeRef(Walker),
            .Position = plana::core::WorldPosition64{-20.0, 0.0, 0.0},
            .Rotation = plana::core::Quat{1.0f, 0.0f, 0.0f, 0.0f},
        }
    );
    StepTicks(1);
    CHECK(SimWorld.Get<world::TransformComponent>(Walker).Position.X == Catch::Approx(-20.0).margin(1e-3));

    {
        auto Edited = SimWorld.Get<world::TransformComponent>(Ball);
        Edited.Position = plana::core::WorldPosition64{6.0, 5.0, 0.0};
        SimWorld.Set(Ball, Edited);
    }
    physics::TeleportToEditedTransform(SimWorld, Ball);
    StepTicks(1);
    CHECK(SimWorld.Get<world::TransformComponent>(Ball).Position.X == Catch::Approx(6.0).margin(1e-3));

    std::vector<std::string> Warnings;
    const u64 Sink = plana::core::Logger::AddSink([&](const plana::core::LogRecord& Record) {
        if (Record.Level == plana::core::LogLevel::Warn) {
            Warnings.emplace_back(Record.Message);
        }
    });
    const auto Push = [&](world::EntityId Body) {
        SimWorld.SendRequest(
            physics::BodyImpulseRequest{
                .Target = SimWorld.MakeRef(Body),
                .ImpulseNs = plana::core::Vec3{100.0f, 0.0f, 0.0f}
            }
        );
        StepTicks(1);
    };
    Push(Ball);
    CHECK(BallRun->LinearVelocityMps.x > 1.0f);
    CHECK(Warnings.empty());
    Push(Walker);
    CHECK(Warnings.size() == 1u);
    Push(Platform);
    CHECK(Warnings.size() == 2u);
    plana::core::Logger::RemoveSink(Sink);

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("LockedAxes keeps a body from moving or turning along its locked world axes", "[physics]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::core::JobPool Jobs;
    Jobs.Initialize(2);

    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);

    physics::PhysicsWorld Physics;
    Physics.Initialize(Jobs);

    const auto SpawnBall = [&](const char* Name, f64 X) {
        const world::EntityId Ball = SimWorld.Spawn(Name);
        SimWorld.AddOrReplace<world::TransformComponent>(
            Ball,
            world::TransformComponent{.Position = plana::core::WorldPosition64{X, 10.0, 0.0}}
        );
        auto& RigidBody = SimWorld.AddOrReplace<physics::RigidBodyComponent>(Ball);
        RigidBody.LinearDampingPerSec = 0.0f;
        RigidBody.AngularDampingPerSec = 0.0f;
        RigidBody.InitialLinearVelocityMps = plana::core::Vec3{0.0f, 0.0f, 2.0f};
        RigidBody.InitialAngularVelocityRadPerSec = plana::core::Vec3{0.0f, 3.0f, 0.0f};
        auto& Collider = SimWorld.AddOrReplace<physics::ColliderComponent>(Ball);
        Collider.Shape = physics::ColliderShapeKind::Sphere;
        Collider.RadiusM = 0.25f;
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

    CHECK(SimWorld.Get<world::TransformComponent>(Free).Position.Y < 9.0);
    CHECK(SimWorld.Get<physics::RigidBodyRuntimeComponent>(Free).AngularVelocityRadPerSec.y > 1.0f);
    CHECK(SimWorld.Get<world::TransformComponent>(Locked).Position.Y == Catch::Approx(10.0).margin(1e-3));
    CHECK(SimWorld.Get<physics::RigidBodyRuntimeComponent>(Locked).AngularVelocityRadPerSec.y == Catch::Approx(0.0f));
    CHECK(SimWorld.Get<world::TransformComponent>(Locked).Position.Z == Catch::Approx(1.0).margin(0.05));

    SimWorld.AddOrReplace<physics::LockedAxesComponent>(Free).LockTranslationY = true;
    StepTicks(1);
    const f64 HeldY = SimWorld.Get<world::TransformComponent>(Free).Position.Y;
    StepTicks(10);
    CHECK(SimWorld.Get<world::TransformComponent>(Free).Position.Y == Catch::Approx(HeldY).margin(1e-3));

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("A body rebuilt for a new layer keeps its velocity and matches a body built fresh", "[physics]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::core::JobPool Jobs;
    Jobs.Initialize(2);

    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);

    physics::PhysicsWorld Physics;
    Physics.Initialize(Jobs);

    const auto SpawnBall = [&](const char* Name, const core::WorldPosition64& Position, core::StringId Layer) {
        const world::EntityId Ball = SimWorld.Spawn(Name);
        SimWorld.AddOrReplace<world::TransformComponent>(Ball, world::TransformComponent{.Position = Position});
        auto& RigidBody = SimWorld.AddOrReplace<physics::RigidBodyComponent>(Ball);
        RigidBody.LinearDampingPerSec = 0.4f;
        RigidBody.AngularDampingPerSec = 0.3f;
        RigidBody.AllowSleeping = false;
        auto& Collider = SimWorld.AddOrReplace<physics::ColliderComponent>(Ball);
        Collider.Shape = physics::ColliderShapeKind::Sphere;
        Collider.Layer = Layer;
        Collider.RadiusM = 0.25f;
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
        SpawnBall("Rebuilt", core::WorldPosition64{0.0, 10.0, 0.0}, physics::DefaultPhysicsLayer);
    SimWorld.TryGet<physics::RigidBodyComponent>(Rebuilt)->InitialLinearVelocityMps = core::Vec3{0.0f, 0.0f, 2.0f};
    StepTicks(1);
    CHECK(RuntimeOf(Rebuilt).LinearVelocityMps.z > 1.9f);

    SimWorld.SendRequest(
        physics::SetBodyVelocityRequest{
            .Target = SimWorld.MakeRef(Rebuilt),
            .LinearVelocityMps = core::Vec3{1.0f, 0.0f, -3.0f},
            .AngularVelocityRadPerSec = core::Vec3{0.5f, 2.0f, 0.0f},
        }
    );
    StepTicks(1);
    const u64 BodyIdBefore = BodyIdOf(Rebuilt);
    const physics::RigidBodyRuntimeComponent VelocityBefore = RuntimeOf(Rebuilt);
    REQUIRE(VelocityBefore.LinearVelocityMps.z < -2.5f);
    SimWorld.TryGet<physics::ColliderComponent>(Rebuilt)->Layer = physics::DebrisPhysicsLayer;

    const core::WorldPosition64 RebuiltStart = SimWorld.TryGet<world::TransformComponent>(Rebuilt)->Position;
    const core::WorldPosition64 FreshStart{RebuiltStart.X + 5.0, RebuiltStart.Y, RebuiltStart.Z};
    const world::EntityId Fresh = SpawnBall("Fresh", FreshStart, physics::DebrisPhysicsLayer);
    auto& FreshBody = *SimWorld.TryGet<physics::RigidBodyComponent>(Fresh);
    FreshBody.InitialLinearVelocityMps = VelocityBefore.LinearVelocityMps;
    FreshBody.InitialAngularVelocityRadPerSec = VelocityBefore.AngularVelocityRadPerSec;

    StepTicks(1);
    CHECK(BodyIdOf(Rebuilt) != BodyIdBefore);
    StepTicks(19);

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

TEST_CASE("Repeated static body sync follows collider edits, scaling and removal", "[physics]") {
    using namespace plana;
    const test::ScopedConsoleSilence Quiet;
    core::JobPool Jobs;
    Jobs.Initialize(2);
    world::World World;
    physics::PhysicsWorld::RegisterComponents(World);
    physics::PhysicsWorld Physics;
    Physics.Initialize(Jobs);
    const auto Entity = World.Spawn();
    auto Transform = World.AddOrReplace<world::TransformComponent>(Entity);
    auto& Collider = World.AddOrReplace<physics::ColliderComponent>(Entity);
    physics::RaycastQuery Ray{};
    Ray.Origin = {0.0, 10.0, 0.0};
    Ray.Direction = -core::Axis::Up;
    Ray.MaxDistance = 20.0;
    const auto SyncAndCast = [&]() {
        test::SyncPhysicsFromWorld(Physics, World, 0.0);
        return Physics.RaycastClosest(Ray);
    };
    REQUIRE(SyncAndCast().Hit);
    CHECK(SyncAndCast().Position.Y == Catch::Approx(0.5));
    Collider.HalfExtentsM.y = 1.0f;
    CHECK(SyncAndCast().Position.Y == Catch::Approx(1.0));
    Transform.Scale.y = 2.0f;
    World.Set(Entity, Transform);
    CHECK(SyncAndCast().Position.Y == Catch::Approx(2.0));
    Collider.Surface = physics::SurfaceType::Metal;
    CHECK(SyncAndCast().Surface == physics::SurfaceType::Metal);
    Collider.Enabled = false;
    CHECK_FALSE(SyncAndCast().Hit);
    Collider.Enabled = true;
    CHECK(SyncAndCast().Hit);
    World.Remove<physics::ColliderComponent>(Entity);
    CHECK_FALSE(SyncAndCast().Hit);
    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("Live body settings match newly applied settings without replaying initial velocity", "[physics]") {
    using namespace plana;
    const test::ScopedConsoleSilence Quiet;
    core::JobPool Jobs;
    Jobs.Initialize(2);
    world::World World;
    physics::PhysicsWorld::RegisterComponents(World);
    physics::PhysicsWorld Physics;
    Physics.Initialize(Jobs);
    const auto Entity = World.Spawn();
    World.AddOrReplace<world::TransformComponent>(Entity);
    World.AddOrReplace<physics::ColliderComponent>(Entity);
    auto& Body = World.AddOrReplace<physics::RigidBodyComponent>(Entity);
    Body.AllowSleeping = false;
    Body.GravityScale = 0.0f;
    Body.LinearDampingPerSec = 0.0f;
    Body.InitialLinearVelocityMps.x = 1.0f;
    const auto Step = [&]() {
        constexpr f64 DeltaSec = 0.01;
        test::SyncPhysicsFromWorld(Physics, World, DeltaSec);
        test::StepPhysics(Physics, World, DeltaSec);
        test::SyncPhysicsToWorld(Physics, World);
        return World.Get<physics::RigidBodyRuntimeComponent>(Entity).LinearVelocityMps;
    };
    CHECK(Step().x == Catch::Approx(1.0f));
    CHECK(Step().y == Catch::Approx(0.0f));
    Body.InitialLinearVelocityMps.x = 9.0f;
    Body.GravityScale = 1.0f;
    const core::Vec3 Moving = Step();
    CHECK(Moving.x == Catch::Approx(1.0f));
    CHECK(Moving.y < 0.0f);
    Body.GravityScale = 0.0f;
    CHECK(Step().y == Catch::Approx(Moving.y));
    Body.LinearDampingPerSec = 1.0f;
    CHECK(Step().x < Moving.x);
    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("The first step uses the initial velocity set last, also after the body was made", "[physics]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    plana::core::JobPool Jobs;
    Jobs.Initialize(2);
    plana::world::World World;
    plana::physics::PhysicsWorld::RegisterComponents(World);
    plana::physics::PhysicsWorld Physics;
    Physics.Initialize(Jobs);
    const auto Entity = World.Spawn();
    World.AddOrReplace<plana::world::TransformComponent>(Entity);
    World.AddOrReplace<plana::physics::ColliderComponent>(Entity);
    auto& Body = World.AddOrReplace<plana::physics::RigidBodyComponent>(Entity);
    Body.GravityScale = 0.0f;
    Body.LinearDampingPerSec = 0.0f;
    Body.InitialLinearVelocityMps.x = 1.0f;
    plana::test::SyncPhysicsFromWorld(Physics, World, 0.0);

    SECTION("only the velocity changes") {}
    SECTION("the body was of another kind meanwhile") {
        Body.MotionKind = plana::physics::BodyMotionKind::Kinematic;
        plana::test::SyncPhysicsFromWorld(Physics, World, 0.0);
        Body.MotionKind = plana::physics::BodyMotionKind::Dynamic;
    }
    Body.InitialLinearVelocityMps.x = 9.0f;
    constexpr plana::f64 DeltaSec = 0.01;
    plana::test::SyncPhysicsFromWorld(Physics, World, DeltaSec);
    plana::test::StepPhysics(Physics, World, DeltaSec);
    plana::test::SyncPhysicsToWorld(Physics, World);
    CHECK(World.Get<plana::physics::RigidBodyRuntimeComponent>(Entity).LinearVelocityMps.x == Catch::Approx(9.0f));
    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("A tilted cylinder collider is drawn around its own axis", "[physics][debug-draw]") {
    using namespace plana;

    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::core::JobPool Jobs;
    Jobs.Initialize(2);

    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);

    physics::PhysicsWorld Physics;
    Physics.Initialize(Jobs);

    // Pitch +90 tilts the cylinder's up axis onto world +Z.
    const core::WorldPosition64 Center{3.0, 2.0, -1.0};
    const world::EntityId Pipe = SimWorld.Spawn("Pipe");
    SimWorld.AddOrReplace<world::TransformComponent>(
        Pipe,
        world::TransformComponent{.Position = Center, .Rotation = core::QuatFromPitchYawRollDeg({90.0f, 0.0f, 0.0f})}
    );
    auto& Collider = SimWorld.AddOrReplace<physics::ColliderComponent>(Pipe);
    Collider.Shape = physics::ColliderShapeKind::Cylinder;
    Collider.RadiusM = 0.5f;
    Collider.CylinderHalfHeightM = 1.0f;
    plana::test::SyncPhysicsFromWorld(Physics, SimWorld, 1.0 / 60.0);

    physics::PhysicsDebugDrawSettings DebugSettings{};
    DebugSettings.DrawColliders = true;
    Physics.EmitDebugDraw(physics::PhysicsDebugDrawWorld(SimWorld), SimWorld.GetDebugDraw(), Center, DebugSettings);

    const std::span<const world::DebugLineCommand> Lines = SimWorld.GetDebugDraw().GetLines();
    REQUIRE(Lines.size() == usize{2} * 32u + 8u);
    i32 SideLines = 0;
    for (const world::DebugLineCommand& Line : Lines) {
        for (const core::WorldPosition64& End : {Line.Start, Line.End}) {
            const core::Vec3 FromCenter{End.OffsetFrom(Center)};
            CHECK(std::abs(FromCenter.z) == Catch::Approx(1.0f).margin(1e-4));
            CHECK(std::hypot(FromCenter.x, FromCenter.y) == Catch::Approx(0.5f).margin(1e-4));
        }
        const core::Vec3 Along{Line.End.OffsetFrom(Line.Start)};
        if (std::abs(Along.z) > 1.0f) {
            ++SideLines;
            CHECK(std::abs(Along.z) == Catch::Approx(2.0f).margin(1e-4));
            CHECK(std::hypot(Along.x, Along.y) == Catch::Approx(0.0f).margin(1e-4));
        }
    }
    CHECK(SideLines == 8);

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("A physics world steps with the largest contact limit a game can ask for", "[physics]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    plana::core::JobPool Jobs;
    Jobs.Initialize(2);
    plana::world::World SimWorld;
    plana::physics::PhysicsWorld::RegisterComponents(SimWorld);
    plana::physics::PhysicsWorld Physics;
    Physics.Initialize(Jobs, nullptr, {.MaxContactConstraints = 1048576});

    const plana::world::EntityId Floor = SimWorld.Spawn("Floor");
    SimWorld.AddOrReplace<plana::world::TransformComponent>(Floor);
    SimWorld.AddOrReplace<plana::physics::ColliderComponent>(Floor).HalfExtentsM = {0.5f, 0.5f, 0.5f};
    const plana::world::EntityId Box = SimWorld.Spawn("Box");
    SimWorld.AddOrReplace<plana::world::TransformComponent>(
        Box,
        plana::world::TransformComponent{.Position = {0.0, 1.2, 0.0}}
    );
    SimWorld.AddOrReplace<plana::physics::ColliderComponent>(Box).HalfExtentsM = {0.5f, 0.5f, 0.5f};
    SimWorld.AddOrReplace<plana::physics::RigidBodyComponent>(Box).MotionKind = plana::physics::BodyMotionKind::Dynamic;

    constexpr plana::f64 DeltaSec = 1.0 / 60.0;
    for (plana::i32 Tick = 0; Tick < 60; ++Tick) {
        plana::test::SyncPhysicsFromWorld(Physics, SimWorld, DeltaSec);
        plana::test::StepPhysics(Physics, SimWorld, DeltaSec);
        plana::test::SyncPhysicsToWorld(Physics, SimWorld);
    }
    CHECK(SimWorld.Get<plana::world::TransformComponent>(Box).Position.Y == Catch::Approx(1.0).margin(0.02));

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE("A velocity request changes only the velocity it names", "[physics]") {
    using namespace plana;

    const test::ScopedConsoleSilence Quiet;
    core::JobPool Jobs;
    Jobs.Initialize(2);
    world::World World;
    physics::PhysicsWorld::RegisterComponents(World);
    physics::PhysicsWorld Physics;
    Physics.Initialize(Jobs, nullptr, {.Gravity = core::Vec3{0.0f}});
    const world::EntityId Ball = World.Spawn("Ball");
    World.AddOrReplace<world::TransformComponent>(Ball);
    World.AddOrReplace<physics::ColliderComponent>(Ball);
    World.AddOrReplace<physics::RigidBodyComponent>(Ball).MotionKind = physics::BodyMotionKind::Dynamic;
    const auto Step = [&] {
        test::SyncPhysicsFromWorld(Physics, World, 1.0 / 60.0);
        test::StepPhysics(Physics, World, 1.0 / 60.0);
        test::SyncPhysicsToWorld(Physics, World);
    };
    Step();
    const auto Send = [&](physics::SetBodyVelocityRequest Request) {
        Request.Target = World.MakeRef(Ball);
        World.SendRequest(Request);
    };
    const auto& Run = World.Get<physics::RigidBodyRuntimeComponent>(Ball);

    Send({.AngularVelocityRadPerSec = core::Vec3{0.0f, 8.0f, 0.0f}});
    Step();
    REQUIRE(Run.AngularVelocityRadPerSec.y > 7.0f);
    Send({.LinearVelocityMps = core::Vec3{3.0f, 0.0f, 0.0f}});
    Step();
    CHECK(Run.LinearVelocityMps.x > 2.5f);
    CHECK(Run.AngularVelocityRadPerSec.y > 7.0f);

    Send({.LinearVelocityMps = core::Vec3{0.0f, 0.0f, 5.0f}});
    Send({.AngularVelocityRadPerSec = core::Vec3{0.0f}});
    Step();
    CHECK(Run.LinearVelocityMps.z > 4.5f);
    CHECK(Run.AngularVelocityRadPerSec.y == 0.0f);

    Physics.Shutdown();
    Jobs.Shutdown();
}

TEST_CASE(
    "A Transform written over a body that physics moves is named once, a teleport is not",
    "[physics][write-owner]"
) {
    using namespace plana;

    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-moved-body-test")));
    world::World& World = Engine.GetWorld();
    const auto SpawnBox = [&](const char* Name, core::WorldPosition64 Position, core::Vec3 HalfExtents) {
        const world::EntityId Entity = World.Spawn(Name);
        World.AddOrReplace<world::TransformComponent>(Entity, world::TransformComponent{.Position = Position});
        World.AddOrReplace<physics::ColliderComponent>(Entity).HalfExtentsM = HalfExtents;
        return Entity;
    };
    SpawnBox("Floor", {0.0, -0.5, 0.0}, {50.0f, 0.5f, 50.0f});
    const world::EntityId Crate = SpawnBox("Crate", {0.0, 0.6, 0.0}, {0.5f, 0.5f, 0.5f});
    World.AddOrReplace<physics::RigidBodyComponent>(Crate).MotionKind = physics::BodyMotionKind::Dynamic;
    const world::EntityId Hero = World.Spawn("Hero");
    World.AddOrReplace<world::TransformComponent>(Hero, world::TransformComponent{.Position = {10.0, 0.0, 0.0}});
    World.AddOrReplace<physics::CharacterControllerComponent>(Hero);
    World.AddOrReplace<physics::CharacterMoveInputComponent>(Hero).MoveInput = {0.0f, 1.0f};

    test::RecordedLog Log(core::LogCategory::Physics);
    REQUIRE(Engine.StepFrames(30) == 30ULL);
    for (const world::EntityId Entity : {Crate, Hero}) {
        World.SendRequest(physics::TeleportRequest{.Target = World.MakeRef(Entity), .Position = {0.0, 5.0, 20.0}});
        REQUIRE(Engine.StepFrames(5) == 5ULL);
    }
    CHECK_FALSE(Log.Logged("wrote the Transform", ""));

    for (const world::EntityId Entity : {Crate, Hero}) {
        for (i32 Tick = 0; Tick < 3; ++Tick) {
            auto Moved = World.Get<world::TransformComponent>(Entity);
            Moved.Position.X = 5.0;
            World.Set(Entity, Moved);
            REQUIRE(Engine.StepFrame());
        }
        CHECK(World.Get<world::TransformComponent>(Entity).Position.X < 1.0);
        CHECK(Log.Count(std::to_string(Entity.Pack64()), "TeleportRequest") == 1);
    }
}

TEST_CASE("A collider is mirrored with its model by a negative scale", "[physics]") {
    using namespace plana;

    const test::ScopedConsoleSilence Quiet;
    const auto Shape = GENERATE(physics::ColliderShapeKind::StaticTriangleMesh, physics::ColliderShapeKind::ConvexHull);
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-mirrored-collider-test")));
    world::World& World = Engine.GetWorld();
    const auto SpawnRamp = [&](f64 X, core::Vec3 Scale) {
        const world::EntityId Ramp = World.Spawn("Ramp");
        World.AddOrReplace<world::TransformComponent>(
            Ramp,
            world::TransformComponent{.Position = {X, 0.0, 0.0}, .Scale = Scale}
        );
        auto& Collider = World.AddOrReplace<physics::ColliderComponent>(Ramp);
        Collider.Shape = Shape;
        Collider.MeshAssetPath = core::MeshPath("engine://primitives/ramp");
        Collider.LocalOffsetM = {0.2f, 0.0f, 0.1f};
        Collider.LocalRotation = glm::angleAxis(0.5f, core::Axis::Up);
    };
    SpawnRamp(0.0, {1.0f, 1.0f, 1.0f});
    SpawnRamp(20.0, {-1.0f, 1.0f, 1.0f});
    SpawnRamp(40.0, {-1.0f, 1.0f, -1.0f});
    REQUIRE(Engine.StepFrame());
    const auto& Physics = *std::as_const(World).TryGetResource<physics::PhysicsWorld>();
    const auto HeightAt = [&](f64 X, f64 Z) {
        const physics::RaycastHit Hit =
            Physics.RaycastClosest(physics::RaycastQuery{.Origin = {X, 10.0, Z}, .MaxDistance = 20.0});
        REQUIRE(Hit.Hit);
        return Hit.Position.Y;
    };
    CHECK(std::abs(HeightAt(0.4, -0.1) - HeightAt(0.0, 0.3)) > 0.05);
    for (const auto& [X, Z] : {std::pair{0.4, -0.1}, std::pair{0.0, 0.3}, std::pair{0.2, 0.1}}) {
        CHECK(HeightAt(20.0 - X, Z) == Catch::Approx(HeightAt(X, Z)).margin(1e-3));
        CHECK(HeightAt(40.0 - X, -Z) == Catch::Approx(HeightAt(X, Z)).margin(1e-3));
    }
}
