#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <nlohmann/json.hpp>
#include <string>

#include "plana/core/JobSystem.h"
#include "plana/core/Log.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/physics/SurfaceType.h"
#include "plana/physics/VehicleComponents.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

TEST_CASE("Jolt JPH_DOUBLE_PRECISION large-world collision, raycasts, sweeps, and SurfaceType",
          "[physics][m4]") {
    const bool PrevConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);

    plana::core::JobSystem Jobs;
    Jobs.Initialize(2);

    plana::world::World SimWorld;
    plana::physics::PhysicsWorld::RegisterComponents(SimWorld);

    plana::physics::PhysicsWorld Phys;
    REQUIRE(Phys.Initialize(Jobs));
    REQUIRE(plana::physics::PhysicsWorld::IsDoublePrecision());
    Phys.BindWorldLifecycle(SimWorld);

    // Anchor test arena at 50 km open-world coordinates where float32 loses sub-centimeter
    // precision.
    const plana::core::WorldPos64 BaseAnchor{50000.0, 100.0, -50000.0};

    // Static asphalt ground slab (top surface at Y = 100.0).
    const plana::world::EntityId Ground = SimWorld.CreateEntity("AsphaltFloor");
    {
        auto& Trans = SimWorld.AddOrReplace<plana::world::TransformComponent>(Ground);
        Trans.Position = plana::core::WorldPos64{BaseAnchor.X, BaseAnchor.Y - 0.5, BaseAnchor.Z};
        auto& Col = SimWorld.AddOrReplace<plana::physics::ColliderComponent>(Ground);
        Col.Shape = plana::physics::ColliderShapeKind::Box;
        Col.HalfExtents = plana::core::Vec3{25.0f, 0.5f, 25.0f};
        Col.Surface = plana::physics::SurfaceType::Asphalt;
    }

    // Dynamic metal crate dropped from Y = 104.0 (half-height 0.5 -> should settle near Y = 100.5).
    const plana::world::EntityId Crate = SimWorld.CreateEntity("DroppedCrate");
    {
        auto& Trans = SimWorld.AddOrReplace<plana::world::TransformComponent>(Crate);
        Trans.Position = plana::core::WorldPos64{BaseAnchor.X, BaseAnchor.Y + 4.0, BaseAnchor.Z};
        auto& Rb = SimWorld.AddOrReplace<plana::physics::RigidBodyComponent>(Crate);
        Rb.MotionKind = plana::physics::BodyMotionKind::Dynamic;
        Rb.MassKg = 40.0f;
        auto& Col = SimWorld.AddOrReplace<plana::physics::ColliderComponent>(Crate);
        Col.Shape = plana::physics::ColliderShapeKind::Box;
        Col.HalfExtents = plana::core::Vec3{0.5f, 0.5f, 0.5f};
        Col.Surface = plana::physics::SurfaceType::Metal;
    }

    constexpr plana::f64 Dt = 1.0 / 60.0;
    bool ObservedImpactContact = false;
    for (int Tick = 0; Tick < 180; ++Tick) {
        Phys.SyncFromWorld(SimWorld, Dt);
        Phys.Step(SimWorld, Dt);
        Phys.SyncToWorld(SimWorld);
        if (!Phys.GetLastStepContacts().empty()) {
            const auto& Ev = Phys.GetLastStepContacts().front();
            if ((Ev.SurfaceA == plana::physics::SurfaceType::Asphalt &&
                 Ev.SurfaceB == plana::physics::SurfaceType::Metal) ||
                (Ev.SurfaceB == plana::physics::SurfaceType::Asphalt &&
                 Ev.SurfaceA == plana::physics::SurfaceType::Metal)) {
                ObservedImpactContact = true;
            }
        }
    }

    REQUIRE(ObservedImpactContact);

    const auto* CrateTrans = SimWorld.TryGet<plana::world::TransformComponent>(Crate);
    REQUIRE(CrateTrans != nullptr);
    CHECK(CrateTrans->Position.X == Catch::Approx(BaseAnchor.X).margin(0.01));
    CHECK(CrateTrans->Position.Y == Catch::Approx(BaseAnchor.Y + 0.5).margin(0.02));
    CHECK(CrateTrans->Position.Z == Catch::Approx(BaseAnchor.Z).margin(0.01));

    // Downward raycast from Y = 110 hits top of crate first (Metal) at Y ~= 101.0.
    plana::physics::RaycastQuery RayQ{};
    RayQ.Origin = plana::core::WorldPos64{BaseAnchor.X, BaseAnchor.Y + 10.0, BaseAnchor.Z};
    RayQ.Direction = plana::core::Vec3{0.0f, -1.0f, 0.0f};
    RayQ.MaxDistance = 20.0;

    const plana::physics::RaycastHit HitCrate = Phys.RaycastClosest(RayQ);
    REQUIRE(HitCrate.Hit);
    CHECK(HitCrate.Entity == Crate);
    CHECK(HitCrate.Surface == plana::physics::SurfaceType::Metal);
    CHECK(HitCrate.Position.Y == Catch::Approx(BaseAnchor.Y + 1.0).margin(0.03));

    // Ignoring the crate hits the Asphalt floor at Y = 100.0.
    RayQ.IgnoreEntity1 = Crate;
    const plana::physics::RaycastHit HitFloor = Phys.RaycastClosest(RayQ);
    REQUIRE(HitFloor.Hit);
    CHECK(HitFloor.Entity == Ground);
    CHECK(HitFloor.Surface == plana::physics::SurfaceType::Asphalt);
    CHECK(HitFloor.Position.Y == Catch::Approx(BaseAnchor.Y).margin(0.01));

    // Sphere sweep toward the crate detects collision prior to full travel.
    plana::physics::SphereSweepQuery SweepQ{};
    SweepQ.Start = plana::core::WorldPos64{BaseAnchor.X - 3.0, BaseAnchor.Y + 0.5, BaseAnchor.Z};
    SweepQ.End = plana::core::WorldPos64{BaseAnchor.X + 3.0, BaseAnchor.Y + 0.5, BaseAnchor.Z};
    SweepQ.Radius = 0.25f;
    const plana::physics::SweepHit SweepRes = Phys.SweepSphereClosest(SweepQ);
    REQUIRE(SweepRes.Hit);
    CHECK(SweepRes.Entity == Crate);
    CHECK(SweepRes.Fraction < 0.5);

    // Emit debug draw lines into DebugDrawBuffer and verify non-empty output.
    plana::physics::PhysicsDebugDrawSettings DebugSettings{};
    DebugSettings.DrawColliders = true;
    DebugSettings.DrawVelocities = true;
    Phys.EmitDebugDraw(SimWorld, SimWorld.GetDebugDraw(), BaseAnchor, DebugSettings);
    CHECK(SimWorld.GetDebugDraw().GetLineCount() >= 24);

    // Live patch SurfaceMaterialTable and Inspect JSON telemetry.
    std::string SurfErr;
    REQUIRE(Phys.GetSurfaces().PatchFromJson(
        nlohmann::json{{"Asphalt", {{"tire_grip_multiplier", 1.25f}}}}, SurfErr));
    CHECK(Phys.GetSurfaces().Get(plana::physics::SurfaceType::Asphalt).TireGripMultiplier ==
          Catch::Approx(1.25f));

    const nlohmann::json Inspected = Phys.Inspect();
    CHECK(Inspected["initialized"] == true);
    CHECK(Inspected["double_precision"] == true);
    CHECK(Inspected["total_bodies"] == 2);

    Phys.Shutdown();
    Jobs.Shutdown();
    plana::core::Logger::SetConsoleEnabled(PrevConsole);
}

TEST_CASE("Multi-instance PhysicsWorld concurrent isolation", "[physics][multiinstance][m4]") {
    const bool PrevConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);

    plana::core::JobSystem JobsA;
    plana::core::JobSystem JobsB;
    JobsA.Initialize(2);
    JobsB.Initialize(2);

    plana::world::World WorldA;
    plana::world::World WorldB;
    plana::physics::PhysicsWorld::RegisterComponents(WorldA);
    plana::physics::PhysicsWorld::RegisterComponents(WorldB);

    plana::physics::PhysicsWorld PhysA;
    plana::physics::PhysicsWorld PhysB;
    REQUIRE(PhysA.Initialize(JobsA));
    REQUIRE(PhysB.Initialize(JobsB));
    PhysB.SetGravity(plana::core::Vec3{0.0f, 0.0f, 0.0f});

    const auto SpawnBall = [](plana::world::World& TargetWorld) {
        const plana::world::EntityId Ball = TargetWorld.CreateEntity("Ball");
        auto& Trans = TargetWorld.AddOrReplace<plana::world::TransformComponent>(Ball);
        Trans.Position = plana::core::WorldPos64{0.0, 10.0, 0.0};
        auto& Rb = TargetWorld.AddOrReplace<plana::physics::RigidBodyComponent>(Ball);
        Rb.MotionKind = plana::physics::BodyMotionKind::Dynamic;
        auto& Col = TargetWorld.AddOrReplace<plana::physics::ColliderComponent>(Ball);
        Col.Shape = plana::physics::ColliderShapeKind::Sphere;
        Col.Radius = 0.5f;
        return Ball;
    };

    const plana::world::EntityId BallA = SpawnBall(WorldA);
    const plana::world::EntityId BallB = SpawnBall(WorldB);

    constexpr plana::f64 Dt = 1.0 / 60.0;
    for (int Tick = 0; Tick < 60; ++Tick) {
        PhysA.SyncFromWorld(WorldA, Dt);
        PhysB.SyncFromWorld(WorldB, Dt);
        PhysA.Step(WorldA, Dt);
        PhysB.Step(WorldB, Dt);
        PhysA.SyncToWorld(WorldA);
        PhysB.SyncToWorld(WorldB);
    }

    CHECK(WorldA.TryGet<plana::world::TransformComponent>(BallA)->Position.Y < 6.0);
    CHECK(WorldB.TryGet<plana::world::TransformComponent>(BallB)->Position.Y ==
          Catch::Approx(10.0).margin(1e-5));

    PhysA.Shutdown();
    PhysB.Shutdown();
    JobsA.Shutdown();
    JobsB.Shutdown();
    plana::core::Logger::SetConsoleEnabled(PrevConsole);
}

TEST_CASE("4-wheel Jolt vehicle acceleration, visual wheel sync, handbrake drift, and live tuning",
          "[physics][vehicle][m4]") {
    using namespace plana;

    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = PLANA_TEST_CONTENT_DIR}));

    core::JobSystem Jobs;
    Jobs.Initialize(2);

    world::World SimWorld;
    physics::PhysicsWorld::RegisterComponents(SimWorld);

    physics::PhysicsWorld Phys;
    REQUIRE(Phys.Initialize(Jobs));
    Phys.BindWorldLifecycle(SimWorld);

    std::string Error;
    REQUIRE(Phys.GetSurfaces().LoadFromFile(Vfs, "config/physics_surfaces.json", Error));
    REQUIRE(Phys.GetVehicleTuning().LoadFromFile(Vfs, "config/vehicle_tuning.json", Error));

    // Wide asphalt test pad.
    const world::EntityId Track = SimWorld.CreateEntity("AsphaltTrack");
    auto& TrackTrans = SimWorld.AddOrReplace<world::TransformComponent>(Track);
    TrackTrans.Position = core::WorldPos64{0.0, -0.5, 0.0};
    auto& TrackCol = SimWorld.AddOrReplace<physics::ColliderComponent>(Track);
    TrackCol.Shape = physics::ColliderShapeKind::Box;
    TrackCol.HalfExtents = core::Vec3{400.0f, 0.5f, 400.0f};
    TrackCol.Surface = physics::SurfaceType::Asphalt;

    // 4-wheel sports coupe + 1 visual front-left wheel entity.
    const world::EntityId Coupe = SimWorld.CreateEntity("SportsCoupe");
    auto& CoupeTrans = SimWorld.AddOrReplace<world::TransformComponent>(Coupe);
    CoupeTrans.Position = core::WorldPos64{0.0, 0.70, 0.0};
    SimWorld.AddOrReplace<physics::RigidBodyComponent>(Coupe).MotionKind =
        physics::BodyMotionKind::Dynamic;
    auto& Veh = SimWorld.AddOrReplace<physics::VehicleComponent>(Coupe);
    Veh.TuningProfile = "sports_coupe";

    const world::EntityId WheelFl = SimWorld.CreateEntity("WheelFL");
    SimWorld.AddOrReplace<world::TransformComponent>(WheelFl);
    auto& WheelVis = SimWorld.AddOrReplace<physics::VehicleWheelVisualComponent>(WheelFl);
    WheelVis.VehicleEntityName = "SportsCoupe";
    WheelVis.WheelIndex = 0u;

    constexpr f64 Dt = 1.0 / 60.0;

    // 1. Settle suspension on asphalt for 45 ticks.
    for (int Tick = 0; Tick < 45; ++Tick) {
        Phys.SyncFromWorld(SimWorld, Dt);
        Phys.Step(SimWorld, Dt);
        Phys.SyncToWorld(SimWorld);
    }
    CHECK(Veh.GroundedWheelCount == 4u);
    CHECK(Veh.DominantSurface == physics::SurfaceType::Asphalt);
    CHECK(WheelVis.VehicleEntity == Coupe);

    // 2. Accelerate straight at full throttle -> verify zero-delay gear 1 launch!
    Veh.ThrottleInput = 1.0f;
    Phys.SyncFromWorld(SimWorld, Dt);
    Phys.Step(SimWorld, Dt);
    Phys.SyncToWorld(SimWorld);
    CHECK(Veh.CurrentGear == 1);
    CHECK(Veh.ForwardSpeedMps > 0.05f);

    for (int Tick = 1; Tick < 150; ++Tick) {
        Phys.SyncFromWorld(SimWorld, Dt);
        Phys.Step(SimWorld, Dt);
        Phys.SyncToWorld(SimWorld);
    }
    const f32 SpeedBeforePatchKmh = Veh.SpeedKmh;
    CHECK(SpeedBeforePatchKmh > 60.0f);
    CHECK(Veh.CurrentGear >= 1);
    CHECK(Veh.Wheels[0].AngularVelocityRad > 15.0f);
    CHECK(SimWorld.TryGet<world::TransformComponent>(Coupe)->Position.Z > 25.0);
    CHECK(SimWorld.TryGet<world::TransformComponent>(WheelFl)->Position.Z >
          SimWorld.TryGet<world::TransformComponent>(Coupe)->Position.Z);

    // 3. Zero-restart Live Tuning patch mid-drive (boost engine torque) without losing momentum!
    const f64 PosZBeforePatch = SimWorld.TryGet<world::TransformComponent>(Coupe)->Position.Z;
    REQUIRE(Phys.GetVehicleTuning().PatchFromJson(nlohmann::json{{"MaxEngineTorqueNm", 900.0f}},
                                                  Error));
    Phys.SyncFromWorld(SimWorld, Dt);
    Phys.Step(SimWorld, Dt);
    Phys.SyncToWorld(SimWorld);
    CHECK(SimWorld.TryGet<world::TransformComponent>(Coupe)->Position.Z > PosZBeforePatch);
    CHECK(Veh.SpeedKmh >= SpeedBeforePatchKmh * 0.98f);

    // 4. Initiate high-speed cornering handbrake drift (SteerInput = +1.0 = Right = -X in RH +Z
    // forward) -> rear lateral slip rises cleanly without rollover and car turns toward -X!
    const f64 PosXBeforeRightTurn = SimWorld.TryGet<world::TransformComponent>(Coupe)->Position.X;
    Veh.SteerInput = 1.0f;
    Veh.HandbrakeInput = true;
    Veh.ThrottleInput = 0.7f;
    bool ObservedDrift = false;
    for (int Tick = 0; Tick < 60; ++Tick) {
        Phys.SyncFromWorld(SimWorld, Dt);
        Phys.Step(SimWorld, Dt);
        Phys.SyncToWorld(SimWorld);
        if (Veh.IsDrifting) {
            ObservedDrift = true;
        }
        const core::Vec3 UpVec = SimWorld.TryGet<world::TransformComponent>(Coupe)->Rotation *
                                 core::Vec3{0.0f, 1.0f, 0.0f};
        CHECK(UpVec.y > 0.5f);  // Never flips/rolls over during aggressive drift
    }
    CHECK(ObservedDrift);
    CHECK(SimWorld.TryGet<world::TransformComponent>(Coupe)->Position.X <
          PosXBeforeRightTurn - 1.0);

    // 5. Brake down and verify zero-delay transition into Reverse (-1) when pressing S!
    Veh.SteerInput = 0.0f;
    Veh.HandbrakeInput = false;
    Veh.ThrottleInput = 0.0f;
    Veh.BrakeInput = 1.0f;
    for (int Tick = 0; Tick < 180; ++Tick) {
        Phys.SyncFromWorld(SimWorld, Dt);
        Phys.Step(SimWorld, Dt);
        Phys.SyncToWorld(SimWorld);
        if (Veh.CurrentGear == -1 && Veh.ForwardSpeedMps < -2.0f) {
            break;
        }
    }
    CHECK(Veh.CurrentGear == -1);
    CHECK(Veh.ForwardSpeedMps < -2.0f);

    Phys.Shutdown();
    Jobs.Shutdown();
    core::Logger::SetConsoleEnabled(PrevConsole);
}
