#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimComponents.h"
#include "plana/core/Log.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/VehicleComponents.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/CameraRigSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"

namespace {

[[nodiscard]] std::filesystem::path GetGoldenDir() {
#if defined(PLANA_TEST_GOLDEN_DIR)
    return {PLANA_TEST_GOLDEN_DIR};
#else
    return std::filesystem::current_path() / "tests" / "golden";
#endif
}

[[nodiscard]] std::filesystem::path GetContentDir() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

[[nodiscard]] std::vector<plana::platform::InputFrame> BuildDeterministic1000FrameScript() {
    using namespace plana;

    std::vector<platform::InputFrame> Script(1000);
    for (usize Idx = 0; Idx < Script.size(); ++Idx) {
        platform::InputFrame& Frame = Script[Idx];
        Frame.Tick = Idx;
        Frame.DeltaSeconds = 1.0f / 60.0f;

        if (Idx < 35u) {
            // Brief on-foot settle + look slightly right + jump on tick 10.
            Frame.LookDelta = core::Vec2{0.6f, -0.1f};
            if (Idx == 10u) {
                Frame.SetButtonDown(platform::InputButton::Jump, true);
            }
        } else if (Idx == 45u || Idx == 770u) {
            // Press Interact on tick 45 (enter SportsCoupe) and tick 770 (exit stopped vehicle)!
            Frame.SetButtonDown(platform::InputButton::Interact, true);
        } else if (Idx >= 65u && Idx < 360u) {
            // Full-throttle acceleration straight through DynamicCrate stack!
            Frame.Throttle = 1.0f;
            Frame.SetButtonDown(platform::InputButton::MoveForward, true);
            if (Idx >= 220u && Idx < 260u) {
                Frame.Steer = -0.18f;
            }
        } else if (Idx >= 360u && Idx < 470u) {
            // High-speed cornering + handbrake drift!
            Frame.Throttle = 0.78f;
            Frame.Steer = 0.88f;
            Frame.SetButtonDown(platform::InputButton::Handbrake, true);
        } else if (Idx >= 470u && Idx < 540u) {
            // Counter-steer drift recovery!
            Frame.Throttle = 0.55f;
            Frame.Steer = -0.50f;
        } else if (Idx >= 540u && Idx < 760u) {
            // Service brake + handbrake down to a complete stop for safe exit!
            Frame.Brake = 1.0f;
            Frame.SetButtonDown(platform::InputButton::Handbrake, true);
        } else if (Idx >= 795u && Idx < 940u) {
            // Sprint & curve on foot after exiting vehicle!
            Frame.MoveAxis = core::Vec2{0.35f, 1.0f};
            Frame.SetButtonDown(platform::InputButton::Sprint, true);
        } else if (Idx >= 940u) {
            // Crouch decelerate to rest!
            Frame.SetButtonDown(platform::InputButton::Crouch, true);
        }
    }
    return Script;
}

}  // namespace

TEST_CASE(
    "Character stair climb, vehicle enter/exit, blocked-door fallback, and spring-arm wall "
    "avoidance",
    "[character][vehicle][camera][m4]") {
    using namespace plana;

    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::RuntimeConfig Cfg{};
    Cfg.InstanceName = "plana-m4-gameplay";
    Cfg.Mode = runtime::RuntimeMode::Headless;
    Cfg.Graphics = runtime::GraphicsMode::Disabled;
    Cfg.DemoScene = render::DemoSceneKind::WorldScene;
    Cfg.ContentRootDir = GetContentDir().string();
    Cfg.InitialScenePath = "scenes/m4_vehicle_sandbox.scene.json";
    Cfg.FixedTimestepSeconds = 1.0 / 60.0;
    Cfg.DeterministicClock = true;
    Cfg.WorkerThreads = 2;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Cfg));

    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId Player = WorldRef.FindEntityByName("PlayerCharacter");
    const world::EntityId Coupe = WorldRef.FindEntityByName("SportsCoupe");
    const world::EntityId CamEnt = WorldRef.FindEntityByName("PlayerCamera");
    const world::EntityId CrateTop = WorldRef.FindEntityByName("DynamicCrateTop");
    REQUIRE(Player.IsValid());
    REQUIRE(Coupe.IsValid());
    REQUIRE(CamEnt.IsValid());
    REQUIRE(CrateTop.IsValid());

    // 1. Settle on foot & climb the 3-step ConcreteStair1..3 staircase!
    REQUIRE(Engine.StepFrames(10) == 10);
    CHECK(Engine.GetInputActions().GetActiveContext() == platform::InputContext::OnFoot);
    CHECK(WorldRef.TryGet<physics::CharacterControllerComponent>(Player)->IsGrounded);

    // Place player in front of ConcreteStair1 ([-4.8, 0.0, 3.6]) facing +Z and walk up stairs.
    WorldRef.TryGet<world::TransformComponent>(Player)->Position =
        core::WorldPos64{-4.8, 0.02, 3.6};
    WorldRef.TryGet<runtime::ThirdPersonCameraComponent>(CamEnt)->OrbitYawDeg = 0.0f;
    for (int Tick = 0; Tick < 90; ++Tick) {
        platform::InputFrame WalkFrame{};
        WalkFrame.MoveAxis = core::Vec2{0.0f, 1.0f};
        Engine.GetPlatform().InjectInput(WalkFrame);
        REQUIRE(Engine.StepFrame());
    }
    const f64 ClimbedY = WorldRef.TryGet<world::TransformComponent>(Player)->Position.Y;
    CHECK(ClimbedY > 0.75);

    // 2. Return next to SportsCoupe and press Interact -> Enter vehicle -> SitDriving + Vehicle
    // context!
    WorldRef.TryGet<world::TransformComponent>(Player)->Position =
        core::WorldPos64{-2.05, 0.02, 0.0};
    REQUIRE(Engine.StepFrames(5) == 5);

    {
        platform::InputFrame EnterFrame{};
        EnterFrame.SetButtonDown(platform::InputButton::Interact, true);
        Engine.GetPlatform().InjectInput(EnterFrame);
        REQUIRE(Engine.StepFrame());
    }
    CHECK(WorldRef.TryGet<physics::CharacterControllerComponent>(Player)->State ==
          physics::CharacterMovementState::EnteringVehicle);

    REQUIRE(Engine.StepFrames(25) == 25);
    CHECK(WorldRef.TryGet<physics::CharacterControllerComponent>(Player)->State ==
          physics::CharacterMovementState::DrivingVehicle);
    CHECK(Engine.GetInputActions().GetActiveContext() == platform::InputContext::Vehicle);
    CHECK(WorldRef.TryGet<anim::AnimatorComponent>(Player)->LocomotionState ==
          anim::LocomotionAnimState::SitDriving);

    // 3. Drive straight through DynamicCrate stack -> verify speed, FOV expansion, and crate
    // impact!
    const core::WorldPos64 InitialCratePos =
        WorldRef.TryGet<world::TransformComponent>(CrateTop)->Position;
    const f32 RestFov = WorldRef.TryGet<world::CameraComponent>(CamEnt)->FovYDegrees;

    f32 PeakFov = RestFov;
    for (int Tick = 0; Tick < 180; ++Tick) {
        platform::InputFrame DriveFrame{};
        DriveFrame.Throttle = 1.0f;
        Engine.GetPlatform().InjectInput(DriveFrame);
        REQUIRE(Engine.StepFrame());
        PeakFov = std::max(PeakFov, WorldRef.TryGet<world::CameraComponent>(CamEnt)->FovYDegrees);
    }

    CHECK(WorldRef.TryGet<world::TransformComponent>(Coupe)->Position.Z > 22.0);
    CHECK(PeakFov > RestFov + 2.0f);
    CHECK(WorldRef.TryGet<world::TransformComponent>(CrateTop)->Position.DistanceSquaredTo(
              InitialCratePos) > 1.0);

    // 4. Brake to a stop, block the left (-X) door with a wall, and verify safe exit picks +X door!
    for (int Tick = 0; Tick < 220; ++Tick) {
        platform::InputFrame StopFrame{};
        StopFrame.Brake = 1.0f;
        StopFrame.SetButtonDown(platform::InputButton::Handbrake, true);
        Engine.GetPlatform().InjectInput(StopFrame);
        REQUIRE(Engine.StepFrame());
        if (WorldRef.TryGet<physics::VehicleComponent>(Coupe)->SpeedKmh < 1.0f) {
            break;
        }
    }
    REQUIRE(WorldRef.TryGet<physics::VehicleComponent>(Coupe)->SpeedKmh < 5.0f);

    const core::WorldPos64 StoppedCarPos =
        WorldRef.TryGet<world::TransformComponent>(Coupe)->Position;
    const core::Quat StoppedCarRot = WorldRef.TryGet<world::TransformComponent>(Coupe)->Rotation;

    const world::EntityId DoorBlockWall = WorldRef.CreateEntity("DoorBlockWall");
    auto& BlockTrans = WorldRef.AddOrReplace<world::TransformComponent>(DoorBlockWall);
    BlockTrans.Position = StoppedCarPos.Translated(StoppedCarRot * core::Vec3{-1.55f, 1.0f, 0.0f});
    BlockTrans.Rotation = StoppedCarRot;
    auto& BlockCol = WorldRef.AddOrReplace<physics::ColliderComponent>(DoorBlockWall);
    BlockCol.Shape = physics::ColliderShapeKind::Box;
    BlockCol.HalfExtents = core::Vec3{0.45f, 1.5f, 2.5f};
    REQUIRE(Engine.StepFrames(2) == 2);

    {
        platform::InputFrame ExitFrame{};
        ExitFrame.SetButtonDown(platform::InputButton::Interact, true);
        Engine.GetPlatform().InjectInput(ExitFrame);
        REQUIRE(Engine.StepFrame());
    }
    REQUIRE(Engine.StepFrames(15) == 15);

    CHECK_FALSE(WorldRef.TryGet<physics::CharacterControllerComponent>(Player)->IsInVehicle());
    CHECK(Engine.GetInputActions().GetActiveContext() == platform::InputContext::OnFoot);
    CHECK(WorldRef.TryGet<physics::VehicleComponent>(Coupe)->ParkingBrakeEngaged);

    // Verify character exited on the unobstructed +X side rather than inside the -X wall!
    const core::DVec3 ExitRelWorld =
        WorldRef.TryGet<world::TransformComponent>(Player)->Position.OffsetFrom(StoppedCarPos);
    const core::Vec3 ExitLocal =
        glm::inverse(StoppedCarRot) * core::Vec3{static_cast<f32>(ExitRelWorld.x),
                                                 static_cast<f32>(ExitRelWorld.y),
                                                 static_cast<f32>(ExitRelWorld.z)};
    CHECK(ExitLocal.x > 0.8f);

    // 5. Spring-Arm sphere-sweep wall avoidance when wall stands between pivot and camera!
    auto* CamRigComp = WorldRef.TryGet<runtime::ThirdPersonCameraComponent>(CamEnt);
    REQUIRE(CamRigComp != nullptr);
    const f32 UnoccludedArm = CamRigComp->CurrentArmLengthM;

    const core::WorldPos64 PlayerPos = WorldRef.TryGet<world::TransformComponent>(Player)->Position;
    const core::WorldPos64 CamPos = WorldRef.TryGet<world::TransformComponent>(CamEnt)->Position;
    const core::WorldPos64 MidWallPos = PlayerPos.Translated(
        core::Vec3{0.0f, 1.4f, 0.0f} + core::Vec3{CamPos.OffsetFrom(PlayerPos)} * 0.45f);

    const world::EntityId CamWall = WorldRef.CreateEntity("CameraOccluderWall");
    WorldRef.AddOrReplace<world::TransformComponent>(CamWall).Position = MidWallPos;
    auto& CamWallCol = WorldRef.AddOrReplace<physics::ColliderComponent>(CamWall);
    CamWallCol.Shape = physics::ColliderShapeKind::Box;
    CamWallCol.HalfExtents = core::Vec3{2.5f, 2.0f, 0.25f};

    REQUIRE(Engine.StepFrames(4) == 4);
    CHECK(CamRigComp->WallOccluded);
    CHECK(CamRigComp->CurrentArmLengthM < UnoccludedArm * 0.75f);

    // Removing occluder smoothly recovers spring-arm length.
    REQUIRE(WorldRef.DestroyEntity(CamWall));
    REQUIRE(Engine.StepFrames(30) == 30);
    CHECK_FALSE(CamRigComp->WallOccluded);
    CHECK(CamRigComp->CurrentArmLengthM > UnoccludedArm * 0.85f);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PrevConsole);
}

TEST_CASE("AgentDispatcher M4 multi-domain live tuning, repeat inputs, and subsystem inspect",
          "[agent][tuning][m4]") {
    using namespace plana;

    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::RuntimeConfig Cfg{};
    Cfg.InstanceName = "plana-m4-agent";
    Cfg.Mode = runtime::RuntimeMode::Headless;
    Cfg.Graphics = runtime::GraphicsMode::Disabled;
    Cfg.DemoScene = render::DemoSceneKind::WorldScene;
    Cfg.ContentRootDir = GetContentDir().string();
    Cfg.InitialScenePath = "scenes/m4_vehicle_sandbox.scene.json";
    Cfg.DeterministicClock = true;
    Cfg.WorkerThreads = 2;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Cfg));
    agent::AgentDispatcher Dispatcher(Engine);

    // 1. Inspect new M4 subsystems.
    for (const char* Sub : {"physics", "anim", "input", "camera_rig"}) {
        const nlohmann::json Resp = Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", "subsystem.inspect"},
            {"params", {{"subsystem", Sub}}},
        });
        REQUIRE(Resp.contains("result"));
    }

    // 2. Multi-domain tuning.get & tuning.patch + transactional rollback.
    const nlohmann::json AllTuning = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 2},
        {"method", "tuning.get"},
        {"params", {{"domain", "all"}}},
    });
    REQUIRE(AllTuning.contains("result"));
    CHECK(AllTuning["result"].contains("vehicle"));
    CHECK(AllTuning["result"].contains("character"));
    CHECK(AllTuning["result"].contains("camera"));
    CHECK(AllTuning["result"].contains("surfaces"));
    CHECK(AllTuning["result"].contains("input"));

    const nlohmann::json BadVehPatch = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 3},
        {"method", "tuning.patch"},
        {"params", {{"domain", "vehicle"}, {"ChassisMassKg", -50.0f}}},
    });
    CHECK(BadVehPatch.contains("error"));

    const nlohmann::json GoodVehPatch = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 4},
        {"method", "tuning.patch"},
        {"params", {{"domain", "vehicle"}, {"MaxEngineTorqueNm", 720.0f}}},
    });
    REQUIRE(GoodVehPatch.contains("result"));
    CHECK(Engine.GetPhysics().GetVehicleTuning().GetProfile("sports_coupe").MaxEngineTorqueNm ==
          Catch::Approx(720.0f));

    // 3. Scripted sim.step using 'repeat' to enter car and accelerate!
    const nlohmann::json StepResp = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 5},
        {"method", "sim.step"},
        {"params",
         {
             {"frames", 120},
             {"inputs", nlohmann::json::array({
                            {{"repeat", 5}},
                            {{"buttons", {"Interact"}}, {"repeat", 1}},
                            {{"repeat", 24}},
                            {{"throttle", 1.0f}, {"steer", 0.20f}, {"repeat", 90}},
                        })},
         }},
    });
    REQUIRE(StepResp.contains("result"));
    CHECK(StepResp["result"]["frames_executed"].get<u64>() == 120ULL);

    const world::EntityId Coupe = Engine.GetWorld().FindEntityByName("SportsCoupe");
    REQUIRE(Coupe.IsValid());
    CHECK(Engine.GetWorld().TryGet<world::TransformComponent>(Coupe)->Position.Z > 4.5);
    CHECK(Engine.GetWorld().TryGet<physics::VehicleComponent>(Coupe)->SpeedKmh > 25.0f);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PrevConsole);
}

TEST_CASE(
    "M4 Exit Gate: 1000-frame headless deterministic character + vehicle + collision replay (0.0 "
    "error)",
    "[physics][determinism][m4]") {
    using namespace plana;

    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    const std::vector<platform::InputFrame> Script = BuildDeterministic1000FrameScript();
    REQUIRE(Script.size() == 1000u);

    const auto RunInstance = [&](const char* Name, runtime::Runtime& OutEngine) {
        runtime::RuntimeConfig Cfg{};
        Cfg.InstanceName = Name;
        Cfg.Mode = runtime::RuntimeMode::Headless;
        Cfg.Graphics = runtime::GraphicsMode::Disabled;
        Cfg.DemoScene = render::DemoSceneKind::WorldScene;
        Cfg.ContentRootDir = GetContentDir().string();
        Cfg.InitialScenePath = "scenes/m4_vehicle_sandbox.scene.json";
        Cfg.FixedTimestepSeconds = 1.0 / 60.0;
        Cfg.RandomSeed = 0x504C414E415F4D34ULL;
        Cfg.DeterministicClock = true;
        Cfg.WorkerThreads = 4;

        REQUIRE(OutEngine.Initialize(Cfg));
        for (const platform::InputFrame& Frame : Script) {
            OutEngine.GetPlatform().InjectInput(Frame);
        }
        REQUIRE(OutEngine.StepFrames(1000) == 1000ULL);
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

    // Sanity check that the 1,000-frame scenario actually drove, drifted, crashed crates, exited,
    // and walked on foot!
    const world::EntityId CoupeA = WorldA.FindEntityByName("SportsCoupe");
    const world::EntityId PlayerA = WorldA.FindEntityByName("PlayerCharacter");
    REQUIRE(CoupeA.IsValid());
    REQUIRE(PlayerA.IsValid());
    CHECK(WorldA.TryGet<world::TransformComponent>(CoupeA)->Position.DistanceSquaredTo(
              core::WorldPos64{0.0, 0.66, 0.0}) > 400.0);
    CHECK_FALSE(WorldA.TryGet<physics::CharacterControllerComponent>(PlayerA)->IsInVehicle());

    f64 MaxPosError = 0.0;
    f32 MaxRotError = 0.0f;
    f32 MaxVelError = 0.0f;

    for (usize Idx = 0; Idx < EntitiesA.size(); ++Idx) {
        const world::EntityId EntA = EntitiesA[Idx];
        const world::EntityId EntB = EntitiesB[Idx];
        REQUIRE(EntA == EntB);

        const auto* TransA = WorldA.TryGet<world::TransformComponent>(EntA);
        const auto* TransB = WorldB.TryGet<world::TransformComponent>(EntB);
        REQUIRE((TransA != nullptr) == (TransB != nullptr));
        if (TransA != nullptr && TransB != nullptr) {
            MaxPosError = std::max(MaxPosError, std::abs(TransA->Position.X - TransB->Position.X));
            MaxPosError = std::max(MaxPosError, std::abs(TransA->Position.Y - TransB->Position.Y));
            MaxPosError = std::max(MaxPosError, std::abs(TransA->Position.Z - TransB->Position.Z));

            MaxRotError = std::max(MaxRotError, std::abs(TransA->Rotation.w - TransB->Rotation.w));
            MaxRotError = std::max(MaxRotError, std::abs(TransA->Rotation.x - TransB->Rotation.x));
            MaxRotError = std::max(MaxRotError, std::abs(TransA->Rotation.y - TransB->Rotation.y));
            MaxRotError = std::max(MaxRotError, std::abs(TransA->Rotation.z - TransB->Rotation.z));
        }

        const auto* RbA = WorldA.TryGet<physics::RigidBodyComponent>(EntA);
        const auto* RbB = WorldB.TryGet<physics::RigidBodyComponent>(EntB);
        if (RbA != nullptr && RbB != nullptr) {
            const core::Vec3 Dv = glm::abs(RbA->LinearVelocity - RbB->LinearVelocity);
            const core::Vec3 Dw = glm::abs(RbA->AngularVelocityRad - RbB->AngularVelocityRad);
            MaxVelError = std::max({MaxVelError, Dv.x, Dv.y, Dv.z, Dw.x, Dw.y, Dw.z});
        }

        const auto* VehA = WorldA.TryGet<physics::VehicleComponent>(EntA);
        const auto* VehB = WorldB.TryGet<physics::VehicleComponent>(EntB);
        if (VehA != nullptr && VehB != nullptr) {
            CHECK(VehA->SpeedKmh == VehB->SpeedKmh);
            CHECK(VehA->EngineRpm == VehB->EngineRpm);
            CHECK(VehA->CurrentGear == VehB->CurrentGear);
            for (usize WheelIdx = 0; WheelIdx < 4u; ++WheelIdx) {
                CHECK(VehA->Wheels[WheelIdx].SpinAngleRad == VehB->Wheels[WheelIdx].SpinAngleRad);
            }
        }

        const auto* CharA = WorldA.TryGet<physics::CharacterControllerComponent>(EntA);
        const auto* CharB = WorldB.TryGet<physics::CharacterControllerComponent>(EntB);
        if (CharA != nullptr && CharB != nullptr) {
            CHECK(CharA->State == CharB->State);
            CHECK(CharA->Velocity == CharB->Velocity);
            CHECK(CharA->HorizontalSpeedMps == CharB->HorizontalSpeedMps);
        }
    }

    CHECK(MaxPosError == 0.0);
    CHECK(MaxRotError == 0.0f);
    CHECK(MaxVelError == 0.0f);

    EngineA.Shutdown();
    EngineB.Shutdown();
    core::Logger::SetConsoleEnabled(PrevConsole);
}

TEST_CASE("M4 Vehicle & Character Sandbox GPU Skinning + PBR + CSM Golden Image Diff",
          "[render][pbr][golden][m4]") {
    using namespace plana;

    runtime::RuntimeConfig Cfg{};
    Cfg.InstanceName = "plana-m4-golden-test";
    Cfg.Mode = runtime::RuntimeMode::Headless;
    Cfg.Graphics = runtime::GraphicsMode::Enabled;
    Cfg.EnableGpuValidation = true;
    Cfg.DemoScene = render::DemoSceneKind::WorldScene;
    Cfg.ContentRootDir = GetContentDir().string();
    Cfg.InitialScenePath = "scenes/m4_vehicle_sandbox.scene.json";
    Cfg.Window.Width = 320;
    Cfg.Window.Height = 240;

    runtime::Runtime Engine;
    if (!Engine.Initialize(Cfg)) {
        SUCCEED("No Vulkan 1.3 GPU/ICD available; skipping headless M4 golden test");
        return;
    }

    REQUIRE(Engine.StepFrames(4) == 4ULL);

    render::Renderer* Ren = Engine.GetRenderer();
    REQUIRE(Ren != nullptr);
    const auto& LastStats = Ren->GetLastFrameStats();
    CHECK(LastStats.ShadowCascadesRendered == 4u);
    CHECK(LastStats.InstancesSubmitted >= 12u);

    render::ImageRgba8 Captured{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
    REQUIRE(Captured.Width == 320u);
    REQUIRE(Captured.Height == 240u);

    const std::filesystem::path GoldenPath = GetGoldenDir() / "m4_vehicle_sandbox_320x240.png";
    REQUIRE(std::filesystem::exists(GoldenPath));

    render::ImageRgba8 Expected{};
    REQUIRE(render::LoadPng(GoldenPath.string(), Expected));

    render::GoldenDiffThresholds Thresholds{};
    Thresholds.MaxRmse = 0.02;
    Thresholds.MinSsim = 0.985;
    const render::ImageDiffResult Diff = render::CompareGoldenImage(Captured, Expected, Thresholds);
    INFO("M4 Sandbox Golden RMSE=" << Diff.Rmse << " SSIM=" << Diff.Ssim);
    REQUIRE(Diff.Passed);

    // Enable Physics & Vehicle Debug Draw live and verify debug lines submit cleanly without VVL
    // errors.
    std::string PatchErr;
    REQUIRE(Engine.GetTuning().PatchFromJson(
        nlohmann::json{
            {"draw_physics_colliders", true},
            {"draw_vehicle_telemetry", true},
        },
        PatchErr));
    render::ImageRgba8 DebugCaptured{};
    REQUIRE(Engine.RenderAndCaptureOffscreen(DebugCaptured, true));
    CHECK(Ren->GetLastFrameStats().DebugLinesSubmitted > 20u);

    const rhi::ValidationStats Val = Ren->GetDevice().GetValidationStats();
    CHECK(Val.ErrorCount == 0u);
    CHECK(Val.WarningCount == 0u);

    Engine.Shutdown();
}

TEST_CASE(
    "M4 Physics lifecycle & edge-case guards: collider exclusion, dead driver brake, gear clamp, "
    "re-init",
    "[physics][m4]") {
    using namespace plana;

    const bool PrevConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = GetContentDir().string()}));
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Vfs, Jobs));

    // 1. PhysicsWorld Initialize -> Shutdown -> Initialize cycle safety.
    physics::PhysicsWorld Phys;
    REQUIRE(Phys.Initialize(Jobs, &Assets));
    Phys.Shutdown();
    REQUIRE(Phys.Initialize(Jobs, &Assets));

    world::World World;
    physics::PhysicsWorld::RegisterComponents(World);
    Phys.BindWorldLifecycle(World);

    // Static ground floor.
    const world::EntityId Floor = World.CreateEntity("Floor");
    World.AddOrReplace<world::TransformComponent>(Floor).Position =
        core::WorldPos64{0.0, -0.5, 0.0};
    auto& FloorCol = World.AddOrReplace<physics::ColliderComponent>(Floor);
    FloorCol.Shape = physics::ColliderShapeKind::Box;
    FloorCol.HalfExtents = core::Vec3{200.0f, 0.5f, 200.0f};

    // Vehicle + Character that ALSO carries a redundant ColliderComponent (mutual-exclusion test).
    const world::EntityId Car = World.CreateEntity("TestCar");
    World.AddOrReplace<world::TransformComponent>(Car).Position = core::WorldPos64{0.0, 0.70, 0.0};
    World.AddOrReplace<physics::VehicleComponent>(Car);

    const world::EntityId Driver = World.CreateEntity("TestDriver");
    World.AddOrReplace<world::TransformComponent>(Driver).Position =
        core::WorldPos64{-1.6, 0.95, 0.0};
    auto& DriverChar = World.AddOrReplace<physics::CharacterControllerComponent>(Driver);
    // Redundant ColliderComponent on a CharacterController entity must NOT spawn a duplicate static
    // body or leak on vehicle enter/exit.
    auto& RedundantCol = World.AddOrReplace<physics::ColliderComponent>(Driver);
    RedundantCol.Shape = physics::ColliderShapeKind::Capsule;

    for (int Tick = 0; Tick < 30; ++Tick) {
        Phys.SyncFromWorld(World, 1.0 / 60.0);
        Phys.Step(World, 1.0 / 60.0);
        Phys.SyncToWorld(World);
    }

    // Floor (1) + Vehicle chassis (1) + Character native inner body (1) = 3 total Jolt bodies (no
    // 4th leaked standalone collider!).
    CHECK(Phys.GetTotalBodyCount() == 3u);

    const core::WorldPos64 OnFootDriverPos =
        World.TryGet<world::TransformComponent>(Driver)->Position;
    physics::RaycastQuery CharRay{};
    CharRay.Origin = OnFootDriverPos.Translated(core::Vec3{0.0f, 0.9f, -2.0f});
    CharRay.Direction = core::Vec3{0.0f, 0.0f, 1.0f};
    CharRay.MaxDistance = 5.0;
    CharRay.LayerMask = physics::LayerBit(physics::PhysicsLayer::Character);
    CHECK(Phys.RaycastClosest(CharRay).Entity == Driver);

    // Static TriggerSensor volume must fire IsTriggerOverlap contact with active Character inner
    // body!
    const world::EntityId ZoneTrigger = World.CreateEntity("ZoneTrigger");
    World.AddOrReplace<world::TransformComponent>(ZoneTrigger).Position =
        OnFootDriverPos.Translated(core::Vec3{0.0f, 0.9f, 0.0f});
    auto& TriggerCol = World.AddOrReplace<physics::ColliderComponent>(ZoneTrigger);
    TriggerCol.Shape = physics::ColliderShapeKind::Box;
    TriggerCol.HalfExtents = core::Vec3{1.0f, 1.0f, 1.0f};
    TriggerCol.IsTrigger = true;

    Phys.SyncFromWorld(World, 1.0 / 60.0);
    Phys.Step(World, 1.0 / 60.0);
    Phys.SyncToWorld(World);
    bool SawCharacterTrigger = false;
    for (const physics::CollisionContactEvent& Ev : Phys.GetLastStepContacts()) {
        if (Ev.IsTriggerOverlap && ((Ev.EntityA == Driver && Ev.EntityB == ZoneTrigger) ||
                                    (Ev.EntityA == ZoneTrigger && Ev.EntityB == Driver))) {
            SawCharacterTrigger = true;
        }
    }
    CHECK(SawCharacterTrigger);
    REQUIRE(World.DestroyEntity(ZoneTrigger));

    // Verify Inspect() reports live character state ("Grounded"), never "Unknown".
    const nlohmann::json PhysInspect = Phys.Inspect();
    REQUIRE(PhysInspect["tracked_characters"].get<u64>() == 1u);
    REQUIRE(PhysInspect["characters"].size() == 1u);
    CHECK(PhysInspect["characters"][0]["state"] == "Grounded");

    // 2. Enter vehicle and accelerate into higher gears.
    DriverChar.InteractRequested = true;
    for (int Tick = 0; Tick < 25; ++Tick) {
        Phys.SyncFromWorld(World, 1.0 / 60.0);
        Phys.Step(World, 1.0 / 60.0);
        Phys.SyncToWorld(World);
    }
    REQUIRE(DriverChar.State == physics::CharacterMovementState::DrivingVehicle);
    // While inside vehicle, native inner body switches to EmptyShape so Character-layer raycasts
    // pass cleanly through without hitting the hidden occupant.
    const core::WorldPos64 SeatedDriverPos =
        World.TryGet<world::TransformComponent>(Driver)->Position;
    CharRay.Origin = SeatedDriverPos.Translated(core::Vec3{0.0f, 0.5f, -3.0f});
    CHECK_FALSE(Phys.RaycastClosest(CharRay).Hit);

    DriverChar.VehicleThrottleInput = 1.0f;
    for (int Tick = 0; Tick < 180; ++Tick) {
        Phys.SyncFromWorld(World, 1.0 / 60.0);
        Phys.Step(World, 1.0 / 60.0);
        Phys.SyncToWorld(World);
    }

    const auto* CarCompBeforePatch = World.TryGet<physics::VehicleComponent>(Car);
    REQUIRE(CarCompBeforePatch != nullptr);
    CHECK(CarCompBeforePatch->SpeedKmh > 40.0f);
    CHECK(CarCompBeforePatch->CurrentGear >= 2);
    const f32 WheelOmegaBefore = CarCompBeforePatch->Wheels[2].AngularVelocityRad;
    CHECK(std::abs(WheelOmegaBefore) > 5.0f);

    // 3. Live-patch sports_coupe down to a single forward gear while moving fast -> CurrentGear
    // must clamp safely to 1 and wheel angular velocity must survive constraint rebuild!
    physics::VehicleTuningParams SingleSpeed = Phys.GetVehicleTuning().GetProfile("sports_coupe");
    SingleSpeed.ForwardGearRatios = {2.20f};
    Phys.GetVehicleTuning().SetProfile("sports_coupe", SingleSpeed);

    Phys.SyncFromWorld(World, 1.0 / 60.0);
    Phys.Step(World, 1.0 / 60.0);
    Phys.SyncToWorld(World);

    const auto* CarCompAfterPatch = World.TryGet<physics::VehicleComponent>(Car);
    REQUIRE(CarCompAfterPatch != nullptr);
    CHECK(CarCompAfterPatch->CurrentGear == 1);
    CHECK(std::abs(CarCompAfterPatch->Wheels[2].AngularVelocityRad) > 2.0f);

    // 4. Destroying the active driver entity mid-drive must immediately clear DriverEntity, zero
    // throttle, and engage ParkingBrakeEngaged so the unmanned car never runs away!
    REQUIRE(World.DestroyEntity(Driver));
    Phys.SyncFromWorld(World, 1.0 / 60.0);
    Phys.Step(World, 1.0 / 60.0);
    Phys.SyncToWorld(World);

    const auto* CarCompDriverDead = World.TryGet<physics::VehicleComponent>(Car);
    REQUIRE(CarCompDriverDead != nullptr);
    CHECK_FALSE(CarCompDriverDead->DriverEntity.IsValid());
    CHECK(CarCompDriverDead->ThrottleInput == 0.0f);
    CHECK(CarCompDriverDead->ParkingBrakeEngaged);
    CHECK(Phys.GetTotalBodyCount() == 2u);

    // 5. Bidirectional WorldLifecycleSubscription safety: both subscriber-first and World-first
    // destruction orders must detach cleanly with zero dangling callbacks.
    {
        auto ScopedPhys = std::make_unique<physics::PhysicsWorld>();
        ScopedPhys->BindWorldLifecycle(World);
        ScopedPhys.reset();
        const world::EntityId Ephemeral = World.CreateEntity("AfterPhysDeath");
        CHECK(World.DestroyEntity(Ephemeral));
    }
    {
        auto ScopedWorld = std::make_unique<world::World>();
        physics::PhysicsWorld OutlivingPhys;
        OutlivingPhys.BindWorldLifecycle(*ScopedWorld);
        ScopedWorld.reset();
    }

    Phys.Shutdown();
    Assets.Shutdown();
    Jobs.Shutdown();
    core::Logger::SetConsoleEnabled(PrevConsole);
}
