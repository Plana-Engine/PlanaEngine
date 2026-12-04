#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

#include "TestGpu.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/core/Log.h"
#include "plana/games/vehicle_sandbox/VehicleGameplayComponents.h"
#include "plana/games/vehicle_sandbox/VehicleSandboxModule.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/physics/VehicleComponents.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/CameraRigSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/TuningDomainRegistry.h"
#include "plana/world/TuningStore.h"
#include "plana/world/World.h"

namespace {

[[nodiscard]] std::filesystem::path GetContentDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

// The vehicle sandbox project's own content root (game://), for runtimes started without its game module.
[[nodiscard]] std::string GetVehicleSandboxContentDirectory() {
    return (GetContentDirectory().parent_path() / "games" / "vehicle_sandbox" / "content").string();
}

[[nodiscard]] std::vector<plana::platform::InputFrame> BuildDeterministic1000FrameScript() {
    using namespace plana;

    std::vector<platform::InputFrame> Script(1000);
    for (usize Index = 0; Index < Script.size(); ++Index) {
        platform::InputFrame& Frame = Script[Index];
        Frame.Tick = Index;
        Frame.DeltaSec = 1.0f / 60.0f;

        if (Index < 35u) {
            // Brief on-foot settle + look slightly right + jump on tick 10.
            Frame.LookDelta = core::Vec2{0.6f, -0.1f};
            if (Index == 10u) {
                Frame.SetButtonDown(platform::InputButton::Jump, true);
            }
        } else if (Index == 45u || Index == 770u) {
            // Press Interact on tick 45 (enter SportsCoupe) and tick 770 (exit stopped vehicle)!
            Frame.SetButtonDown(platform::InputButton::Interact, true);
        } else if (Index >= 65u && Index < 360u) {
            // Full-throttle acceleration straight through DynamicCrate stack!
            Frame.RightTrigger = 1.0f;
            Frame.SetButtonDown(platform::InputButton::MoveForward, true);
            if (Index >= 220u && Index < 260u) {
                Frame.MoveAxis.x = -0.18f;
            }
        } else if (Index >= 360u && Index < 470u) {
            // High-speed cornering + handbrake drift!
            Frame.RightTrigger = 0.78f;
            Frame.MoveAxis.x = 0.88f;
            Frame.SetButtonDown(platform::InputButton::AuxiliaryAction1, true);
        } else if (Index >= 470u && Index < 540u) {
            // Counter-steer drift recovery!
            Frame.RightTrigger = 0.55f;
            Frame.MoveAxis.x = -0.50f;
        } else if (Index >= 540u && Index < 760u) {
            // Service brake + handbrake down to a complete stop for safe exit!
            Frame.LeftTrigger = 1.0f;
            Frame.SetButtonDown(platform::InputButton::AuxiliaryAction1, true);
        } else if (Index >= 795u && Index < 940u) {
            // Sprint & curve on foot after exiting vehicle!
            Frame.MoveAxis = core::Vec2{0.35f, 1.0f};
            Frame.SetButtonDown(platform::InputButton::Sprint, true);
        } else if (Index >= 940u) {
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
    "[character][vehicle][camera][m4]"
) {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    games::vehicle_sandbox::VehicleSandboxModule VehicleModule;
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-m4-gameplay";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath = "game://scenes/m4_vehicle_sandbox.scene.json";
    Config.FixedTimestepSec = 1.0 / 60.0;
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;
    Config.GameModule = &VehicleModule;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));

    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId Player = WorldRef.FindEntityByName("PlayerCharacter");
    const world::EntityId Coupe = WorldRef.FindEntityByName("SportsCoupe");
    const world::EntityId CameraEntity = WorldRef.FindEntityByName("PlayerCamera");
    const world::EntityId CrateTop = WorldRef.FindEntityByName("DynamicCrateTop");
    REQUIRE(Player.IsValid());
    REQUIRE(Coupe.IsValid());
    REQUIRE(CameraEntity.IsValid());
    REQUIRE(CrateTop.IsValid());

    // 1. Settle on foot & climb the 3-step ConcreteStair1..3 staircase!
    REQUIRE(Engine.StepFrames(10) == 10);
    CHECK(Engine.GetInputActions().GetActiveContext() == "Default");
    CHECK(WorldRef.TryGet<physics::CharacterControllerComponent>(Player)->IsGrounded);

    // Place player in front of ConcreteStair1 ([-4.8, 0.0, 3.6]) facing +Z and walk up stairs.
    WorldRef.TryGet<world::TransformComponent>(Player)->Position = core::WorldPosition64{-4.8, 0.02, 3.6};
    WorldRef.TryGet<runtime::ThirdPersonCameraComponent>(CameraEntity)->OrbitYawDeg = core::Degrees{0.0f};
    // 140 ticks at the 1.6 m/s walk end on the top step (z 6.0 .. 7.6).
    for (int Tick = 0; Tick < 140; ++Tick) {
        platform::InputFrame WalkFrame{};
        WalkFrame.MoveAxis = core::Vec2{0.0f, 1.0f};
        Engine.GetPlatform().InjectInput(WalkFrame);
        REQUIRE(Engine.StepFrame());
    }
    const f64 ClimbedY = WorldRef.TryGet<world::TransformComponent>(Player)->Position.Y;
    CHECK(ClimbedY > 0.75);

    // 2. Return next to SportsCoupe and press Interact -> Enter vehicle -> CustomState + Vehicle
    // context!
    WorldRef.TryGet<world::TransformComponent>(Player)->Position = core::WorldPosition64{-2.05, 0.02, 0.0};
    REQUIRE(Engine.StepFrames(5) == 5);

    {
        platform::InputFrame EnterFrame{};
        EnterFrame.SetButtonDown(platform::InputButton::Interact, true);
        Engine.GetPlatform().InjectInput(EnterFrame);
        REQUIRE(Engine.StepFrame());
    }
    CHECK(
        WorldRef.TryGet<games::vehicle_sandbox::VehicleOccupantComponent>(Player)->State ==
        games::vehicle_sandbox::VehicleOccupantState::Entering
    );

    REQUIRE(Engine.StepFrames(25) == 25);
    CHECK(
        WorldRef.TryGet<games::vehicle_sandbox::VehicleOccupantComponent>(Player)->State ==
        games::vehicle_sandbox::VehicleOccupantState::Driving
    );
    CHECK(Engine.GetInputActions().GetActiveContext() == "Vehicle");
    CHECK(
        WorldRef.TryGet<anim::AnimatorComponent>(Player)->LocomotionState == anim::LocomotionAnimationState::CustomState
    );

    // 3. Drive straight through DynamicCrate stack -> verify speed, FOV expansion, and crate
    // impact!
    const core::WorldPosition64 InitialCratePosition = WorldRef.TryGet<world::TransformComponent>(CrateTop)->Position;
    const f32 RestFov = WorldRef.TryGet<world::CameraComponent>(CameraEntity)->FovYDegrees.Value;

    f32 PeakFov = RestFov;
    for (int Tick = 0; Tick < 180; ++Tick) {
        platform::InputFrame DriveFrame{};
        DriveFrame.RightTrigger = 1.0f;
        Engine.GetPlatform().InjectInput(DriveFrame);
        REQUIRE(Engine.StepFrame());
        PeakFov = std::max(PeakFov, WorldRef.TryGet<world::CameraComponent>(CameraEntity)->FovYDegrees.Value);
    }

    CHECK(WorldRef.TryGet<world::TransformComponent>(Coupe)->Position.Z > 22.0);
    CHECK(PeakFov > RestFov + 2.0f);
    CHECK(WorldRef.TryGet<world::TransformComponent>(CrateTop)->Position.DistanceSquaredTo(InitialCratePosition) > 1.0);

    // 4. Brake to a stop, block the left (-X) door with a wall, and verify safe exit picks +X door!
    for (int Tick = 0; Tick < 220; ++Tick) {
        platform::InputFrame StopFrame{};
        StopFrame.LeftTrigger = 1.0f;
        StopFrame.SetButtonDown(platform::InputButton::AuxiliaryAction1, true);
        Engine.GetPlatform().InjectInput(StopFrame);
        REQUIRE(Engine.StepFrame());
        if (WorldRef.TryGet<physics::VehicleComponent>(Coupe)->SpeedKmh < 1.0f) {
            break;
        }
    }
    REQUIRE(WorldRef.TryGet<physics::VehicleComponent>(Coupe)->SpeedKmh < 5.0f);

    const core::WorldPosition64 StoppedCarPosition = WorldRef.TryGet<world::TransformComponent>(Coupe)->Position;
    const core::Quat StoppedCarRotation = WorldRef.TryGet<world::TransformComponent>(Coupe)->Rotation;

    const world::EntityId DoorBlockWall = WorldRef.CreateEntity("DoorBlockWall");
    auto& BlockTransform = WorldRef.AddOrReplace<world::TransformComponent>(DoorBlockWall);
    BlockTransform.Position = StoppedCarPosition.Translated(StoppedCarRotation * core::Vec3{-1.55f, 1.0f, 0.0f});
    BlockTransform.Rotation = StoppedCarRotation;
    auto& BlockCollider = WorldRef.AddOrReplace<physics::ColliderComponent>(DoorBlockWall);
    BlockCollider.Shape = physics::ColliderShapeKind::Box;
    BlockCollider.HalfExtents = core::Vec3{0.45f, 1.5f, 2.5f};
    REQUIRE(Engine.StepFrames(2) == 2);

    {
        platform::InputFrame ExitFrame{};
        ExitFrame.SetButtonDown(platform::InputButton::Interact, true);
        Engine.GetPlatform().InjectInput(ExitFrame);
        REQUIRE(Engine.StepFrame());
    }
    REQUIRE(Engine.StepFrames(15) == 15);

    CHECK_FALSE(WorldRef.TryGet<games::vehicle_sandbox::VehicleOccupantComponent>(Player)->IsInVehicle());
    CHECK(Engine.GetInputActions().GetActiveContext() == "Default");
    CHECK(WorldRef.TryGet<physics::VehicleComponent>(Coupe)->ParkingBrakeEngaged);

    // Verify character exited on the unobstructed +X side rather than inside the -X wall!
    const core::DVec3 ExitRelativeWorld =
        WorldRef.TryGet<world::TransformComponent>(Player)->Position.OffsetFrom(StoppedCarPosition);
    const core::Vec3 ExitLocal = glm::inverse(StoppedCarRotation) *
        core::Vec3{
            static_cast<f32>(ExitRelativeWorld.x),
            static_cast<f32>(ExitRelativeWorld.y),
            static_cast<f32>(ExitRelativeWorld.z)
        };
    CHECK(ExitLocal.x > 0.8f);

    // 5. Spring-Arm sphere-sweep wall avoidance when wall stands between pivot and camera!
    auto* CameraRigComponent = WorldRef.TryGet<runtime::ThirdPersonCameraComponent>(CameraEntity);
    REQUIRE(CameraRigComponent != nullptr);

    // Let the "vehicle" -> "default" profile blend finish first, so the baseline is the settled arm length rather
    // than a sample that is still shrinking from the 6.4 m vehicle arm.
    for (int Tick = 0; Tick < 60 && CameraRigComponent->CurrentProfileBlend < 1.0f; ++Tick) {
        REQUIRE(Engine.StepFrame());
    }
    REQUIRE(CameraRigComponent->CurrentProfileBlend == 1.0f);
    const f32 DesiredArm = Engine.GetCameraRig().GetTuning().GetProfile(CameraRigComponent->TuningProfile).ArmLengthM;
    REQUIRE_FALSE(CameraRigComponent->WallOccluded);
    REQUIRE(CameraRigComponent->CurrentArmLengthM == Catch::Approx(DesiredArm).margin(1e-3));

    // Rebuild the rig's pivot from the camera pose: the camera sits at Pivot - LookDirection * CurrentArmLengthM.
    const f32 YawRad = core::ToRadians(CameraRigComponent->OrbitYawDeg).Value;
    const f32 PitchRad = core::ToRadians(CameraRigComponent->OrbitPitchDeg).Value;
    const core::Vec3 LookDirection = glm::normalize(
        core::Vec3{
            std::sin(YawRad) * std::cos(PitchRad),
            -std::sin(PitchRad),
            std::cos(YawRad) * std::cos(PitchRad),
        }
    );
    const core::WorldPosition64 CameraPosition = WorldRef.TryGet<world::TransformComponent>(CameraEntity)->Position;
    const core::WorldPosition64 PivotPosition =
        CameraPosition.Translated(LookDirection * CameraRigComponent->CurrentArmLengthM);

    // The occluder is a small panel across the pivot -> camera segment only. It must not touch the coupe parked
    // right beside the player: a static box spawned inside a dynamic chassis gets depenetrated by Jolt, and that
    // response amplifies CPU-dependent float differences (Linux CI Intel runners launched the car at ~87 km/h into
    // the player and through the camera probe, so the arm legitimately stayed pulled in).
    const core::WorldPosition64 CarPositionBeforeOcclusion =
        WorldRef.TryGet<world::TransformComponent>(Coupe)->Position;
    const core::WorldPosition64 PlayerPositionBeforeOcclusion =
        WorldRef.TryGet<world::TransformComponent>(Player)->Position;

    const world::EntityId CameraWall = WorldRef.CreateEntity("CameraOccluderWall");
    auto& CameraWallTransform = WorldRef.AddOrReplace<world::TransformComponent>(CameraWall);
    CameraWallTransform.Position = PivotPosition.Translated(-LookDirection * (DesiredArm * 0.45f));
    CameraWallTransform.Rotation = glm::angleAxis(YawRad, core::Vec3{0.0f, 1.0f, 0.0f});
    auto& CameraWallCollider = WorldRef.AddOrReplace<physics::ColliderComponent>(CameraWall);
    CameraWallCollider.Shape = physics::ColliderShapeKind::Box;
    CameraWallCollider.HalfExtents = core::Vec3{0.9f, 0.6f, 0.15f};

    // Regression guard: across the whole occlude/recover window the parked coupe and the idle player must stay put
    // (only the coupe's sub-millimetre-per-tick parking creep is allowed), so nothing but the panel can move the arm.
    f64 MaxCarDriftSquared = 0.0;
    f64 MaxPlayerDriftSquared = 0.0;
    auto StepAndTrackDrift = [&](int Frames) {
        for (int Tick = 0; Tick < Frames; ++Tick) {
            REQUIRE(Engine.StepFrame());
            MaxCarDriftSquared = std::max(
                MaxCarDriftSquared,
                WorldRef.TryGet<world::TransformComponent>(Coupe)->Position.DistanceSquaredTo(
                    CarPositionBeforeOcclusion
                )
            );
            MaxPlayerDriftSquared = std::max(
                MaxPlayerDriftSquared,
                WorldRef.TryGet<world::TransformComponent>(Player)->Position.DistanceSquaredTo(
                    PlayerPositionBeforeOcclusion
                )
            );
        }
    };

    StepAndTrackDrift(4);
    CHECK(CameraRigComponent->WallOccluded);
    CHECK(CameraRigComponent->CurrentArmLengthM < DesiredArm * 0.75f);

    // Removing occluder smoothly recovers spring-arm length.
    REQUIRE(WorldRef.DestroyEntity(CameraWall));
    StepAndTrackDrift(30);
    CHECK_FALSE(CameraRigComponent->WallOccluded);
    CHECK(CameraRigComponent->CurrentArmLengthM > DesiredArm * 0.97f);
    CHECK(MaxCarDriftSquared < 0.05 * 0.05);
    CHECK(MaxPlayerDriftSquared < 0.05 * 0.05);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("AgentDispatcher M4 multi-domain live tuning, repeat inputs, and subsystem inspect", "[agent][tuning][m4]") {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    games::vehicle_sandbox::VehicleSandboxModule VehicleModule;
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-m4-agent";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath = "game://scenes/m4_vehicle_sandbox.scene.json";
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;
    Config.GameModule = &VehicleModule;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    agent::AgentDispatcher Dispatcher(Engine);

    // 1. Inspect new M4 subsystems.
    for (const char* Sub : {"physics", "anim", "input", "camera_rig"}) {
        const nlohmann::json Response = Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", "subsystem.inspect"},
            {"params", {{"subsystem", Sub}}},
        });
        REQUIRE(Response.contains("result"));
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

    const nlohmann::json BadVehiclePatch = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 3},
        {"method", "tuning.patch"},
        {"params", {{"domain", "vehicle"}, {"chassis_mass_kg", -50.0f}}},
    });
    CHECK(BadVehiclePatch.contains("error"));

    const nlohmann::json GoodVehiclePatch = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 4},
        {"method", "tuning.patch"},
        {"params", {{"domain", "vehicle"}, {"max_engine_torque_nm", 720.0f}}},
    });
    REQUIRE(GoodVehiclePatch.contains("result"));
    CHECK(Engine.GetPhysics().GetVehicleTuning().GetProfile("sports_coupe").MaxEngineTorqueNm == Catch::Approx(720.0f));

    // 3. Scripted sim.step using 'repeat' to enter car and accelerate!
    const nlohmann::json StepResponse = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 5},
        {"method", "sim.step"},
        {"params",
         {
             {"frames", 120},
             {"inputs",
              nlohmann::json::array({
                  {{"repeat", 5}},
                  {{"buttons", {"Interact"}}, {"repeat", 1}},
                  {{"repeat", 24}},
                  {{"right_trigger", 1.0f}, {"move_axis", {0.20f, 0.0f}}, {"repeat", 90}},
              })},
         }},
    });
    REQUIRE(StepResponse.contains("result"));
    CHECK(StepResponse["result"]["frames_executed"].get<u64>() == 120ULL);

    const world::EntityId Coupe = Engine.GetWorld().FindEntityByName("SportsCoupe");
    REQUIRE(Coupe.IsValid());
    CHECK(Engine.GetWorld().TryGet<world::TransformComponent>(Coupe)->Position.Z > 4.5);
    CHECK(Engine.GetWorld().TryGet<physics::VehicleComponent>(Coupe)->SpeedKmh > 25.0f);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("AgentDispatcher AI direct gameplay: action-name inputs, game Inspect, step + observe", "[agent][m9]") {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    games::vehicle_sandbox::VehicleSandboxModule VehicleModule;
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-m9-agent-play";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath = "game://scenes/m4_vehicle_sandbox.scene.json";
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;
    Config.GameModule = &VehicleModule;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    agent::AgentDispatcher Dispatcher(Engine);

    const auto Call = [&Dispatcher](const char* Method, nlohmann::json Params) {
        return Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", Method},
            {"params", std::move(Params)},
        });
    };

    // Game-rule state is visible before playing.
    const nlohmann::json Game = Call("subsystem.inspect", {{"subsystem", "game"}});
    REQUIRE(Game.contains("result"));
    CHECK(Game["result"]["active"] == "VehicleSandbox");
    REQUIRE(Game["result"]["state"]["player"].is_object());
    CHECK(Game["result"]["state"]["player"]["state"] == "OnFoot");
    CHECK(Game["result"]["state"]["vehicles"].size() >= 1u);
    CHECK(Engine.Inspect()["game_module"]["state"]["player"]["state"] == "OnFoot");

    const u64 FramesBefore = Engine.GetStats().FramesExecuted;

    // Bad requests fail before any frame runs.
    const nlohmann::json UnknownAction =
        Call("sim.step", {{"frames", 10}, {"inputs", nlohmann::json::array({{{"actions", {"teleport"}}}})}});
    REQUIRE(UnknownAction.contains("error"));
    CHECK(UnknownAction["error"]["message"].get<std::string>().find("interact") != std::string::npos);
    const nlohmann::json BadObserve = Call("sim.step", {{"frames", 10}, {"observe", {{"score", true}}}});
    CHECK(BadObserve.contains("error"));
    CHECK(Engine.GetStats().FramesExecuted == FramesBefore);

    // Enter the car and drive by action names, observing the result in the same call.
    const nlohmann::json Step = Call(
        "sim.step",
        {
            {"frames", 120},
            {"inputs",
             nlohmann::json::array({
                 {{"repeat", 5}},
                 {{"actions", {"interact"}}},
                 {{"repeat", 24}},
                 {{"axes", {{"throttle", 1.0f}, {"steer", 0.2f}}}, {"repeat", 90}},
             })},
            {"observe",
             {
                 {"game", true},
                 {"input", true},
                 {"entities", {"SportsCoupe", "NoSuchEntity"}},
                 {"subsystems", {"physics"}},
             }},
        }
    );
    REQUIRE(Step.contains("result"));
    const nlohmann::json& Result = Step["result"];
    CHECK(Result["frames_executed"].get<u64>() == 120ULL);
    CHECK(Result["resolved_inputs"]["actions"]["interact"] == "Default");
    CHECK(Result["resolved_inputs"]["axes"]["throttle"] == "Vehicle");

    const nlohmann::json& Observed = Result["observe"];
    CHECK(Observed["game"]["state"]["player"]["state"] == "Driving");
    CHECK(Observed["game"]["state"]["player"]["vehicle"] == "SportsCoupe");
    CHECK(Observed["input"]["active_context"] == "Vehicle");
    CHECK(Observed["input"]["axes"]["throttle"].get<float>() == Catch::Approx(1.0f));
    REQUIRE(Observed["entities"].size() == 2u);
    CHECK(Observed["entities"][0]["name"] == "SportsCoupe");
    CHECK(Observed["entities"][0].contains("world"));
    CHECK(Observed["entities"][1].contains("error"));
    CHECK(Observed["subsystems"].contains("physics"));

    bool CoupeFast = false;
    for (const nlohmann::json& Vehicle : Observed["game"]["state"]["vehicles"]) {
        if (Vehicle["name"] == "SportsCoupe") {
            CHECK(Vehicle["driver"].get<std::string>().empty() == false);
            CoupeFast = Vehicle["speed_kmh"].get<float>() > 25.0f;
        }
    }
    CHECK(CoupeFast);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE(
    "M4 Exit Gate: 1000-frame headless deterministic character + vehicle + collision replay (0.0 "
    "error)",
    "[physics][determinism][m4]"
) {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    const std::vector<platform::InputFrame> Script = BuildDeterministic1000FrameScript();
    REQUIRE(Script.size() == 1000u);

    const auto RunInstance =
        [&](const char* Name, games::vehicle_sandbox::VehicleSandboxModule& Module, runtime::Runtime& OutEngine) {
            runtime::RuntimeConfig Config{};
            Config.InstanceName = Name;
            Config.Mode = runtime::RuntimeMode::Headless;
            Config.Graphics = runtime::GraphicsMode::Disabled;
            Config.DemoScene = render::DemoSceneKind::WorldScene;
            Config.ContentRootDirectory = GetContentDirectory().string();
            Config.InitialScenePath = "game://scenes/m4_vehicle_sandbox.scene.json";
            Config.FixedTimestepSec = 1.0 / 60.0;
            Config.RandomSeed = 0x504C414E415F4D34ULL;
            Config.DeterministicClock = true;
            Config.WorkerThreads = 4;
            Config.GameModule = &Module;

            REQUIRE(OutEngine.Initialize(Config));
            for (const platform::InputFrame& Frame : Script) {
                OutEngine.GetPlatform().InjectInput(Frame);
            }
            REQUIRE(OutEngine.StepFrames(1000) == 1000ULL);
        };

    games::vehicle_sandbox::VehicleSandboxModule ModuleA;
    games::vehicle_sandbox::VehicleSandboxModule ModuleB;
    runtime::Runtime EngineA;
    runtime::Runtime EngineB;
    RunInstance("plana-det-A", ModuleA, EngineA);
    RunInstance("plana-det-B", ModuleB, EngineB);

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
    CHECK(
        WorldA.TryGet<world::TransformComponent>(CoupeA)->Position.DistanceSquaredTo(
            core::WorldPosition64{0.0, 0.66, 0.0}
        ) > 400.0
    );
    CHECK_FALSE(WorldA.TryGet<games::vehicle_sandbox::VehicleOccupantComponent>(PlayerA)->IsInVehicle());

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
            const core::Vec3 Dv = glm::abs(RigidBodyA->LinearVelocity - RigidBodyB->LinearVelocity);
            const core::Vec3 Dw = glm::abs(RigidBodyA->AngularVelocityRad - RigidBodyB->AngularVelocityRad);
            MaxVelocityError = std::max({MaxVelocityError, Dv.x, Dv.y, Dv.z, Dw.x, Dw.y, Dw.z});
        }

        const auto* VehicleA = WorldA.TryGet<physics::VehicleComponent>(EntityA);
        const auto* VehicleB = WorldB.TryGet<physics::VehicleComponent>(EntityB);
        if (VehicleA != nullptr && VehicleB != nullptr) {
            CHECK(VehicleA->SpeedKmh == VehicleB->SpeedKmh);
            CHECK(VehicleA->EngineRpm == VehicleB->EngineRpm);
            CHECK(VehicleA->CurrentGear == VehicleB->CurrentGear);
            for (usize WheelIndex = 0; WheelIndex < 4u; ++WheelIndex) {
                CHECK(VehicleA->Wheels[WheelIndex].SpinAngleRad == VehicleB->Wheels[WheelIndex].SpinAngleRad);
            }
        }

        const auto* CharacterA = WorldA.TryGet<physics::CharacterControllerComponent>(EntityA);
        const auto* CharacterB = WorldB.TryGet<physics::CharacterControllerComponent>(EntityB);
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

TEST_CASE("M4 Vehicle & Character Sandbox GPU Skinning + PBR + CSM render and debug draw", "[render][pbr][m4]") {
    using namespace plana;

    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-m4-render-test";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Enabled;
    Config.EnableGpuValidation = true;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.GameContentRootDirectory = GetVehicleSandboxContentDirectory();
    Config.InitialScenePath = "game://scenes/m4_vehicle_sandbox.scene.json";
    Config.Window.Width = 320;
    Config.Window.Height = 240;

    runtime::Runtime Engine;
    if (!Engine.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping headless M4 render test");
    }

    REQUIRE(Engine.StepFrames(4) == 4ULL);

    render::Renderer* TargetRenderer = Engine.GetRenderer();
    REQUIRE(TargetRenderer != nullptr);
    const auto& LastStats = TargetRenderer->GetLastFrameStats();
    CHECK(LastStats.ShadowCascadesRendered == 4u);
    CHECK(LastStats.InstancesSubmitted >= 12u);

    // Enable Physics & Vehicle Debug Draw live and verify debug lines submit cleanly without VVL
    // errors.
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
    "M4 Physics lifecycle & edge-case guards: collider exclusion, dead driver brake, gear clamp, "
    "re-init",
    "[physics][m4]"
) {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    core::JobSystem Jobs;
    Jobs.Initialize(2);
    platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize(platform::VfsConfig{.CustomContentRoot = GetContentDirectory().string()}));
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

    for (int Tick = 0; Tick < 30; ++Tick) {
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
    for (const physics::CollisionContactEvent& Ev : Physics.GetLastStepContacts()) {
        if (Ev.IsTriggerOverlap &&
            ((Ev.EntityA == Driver && Ev.EntityB == ZoneTrigger) ||
             (Ev.EntityA == ZoneTrigger && Ev.EntityB == Driver))) {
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
    CarComponent->ParkingBrakeEngaged = false;
    CarComponent->ThrottleInput = 1.0f;
    for (int Tick = 0; Tick < 180; ++Tick) {
        Physics.SyncFromWorld(World, 1.0 / 60.0);
        Physics.Step(World, 1.0 / 60.0);
        Physics.SyncToWorld(World);
    }

    const auto* CarComponentBeforePatch = World.TryGet<physics::VehicleComponent>(Car);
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

    const auto* CarComponentAfterPatch = World.TryGet<physics::VehicleComponent>(Car);
    REQUIRE(CarComponentAfterPatch != nullptr);
    CHECK(CarComponentAfterPatch->CurrentGear == 1);
    CHECK(std::abs(CarComponentAfterPatch->Wheels[2].AngularVelocityRad) > 2.0f);

    REQUIRE(World.DestroyEntity(Driver));
    Physics.SyncFromWorld(World, 1.0 / 60.0);
    Physics.Step(World, 1.0 / 60.0);
    Physics.SyncToWorld(World);
    CHECK(Physics.GetTotalBodyCount() == 2u);

    // 4. Destroying the active driver entity mid-drive via VehicleSandboxModule must immediately
    // clear the Driver link, zero throttle, and engage ParkingBrakeEngaged!
    {
        games::vehicle_sandbox::VehicleSandboxModule Module;
        runtime::RuntimeConfig ModuleConfig{};
        ModuleConfig.InstanceName = "plana-m4-driver-death";
        ModuleConfig.Mode = runtime::RuntimeMode::Headless;
        ModuleConfig.Graphics = runtime::GraphicsMode::Disabled;
        ModuleConfig.DemoScene = render::DemoSceneKind::WorldScene;
        ModuleConfig.ContentRootDirectory = GetContentDirectory().string();
        ModuleConfig.InitialScenePath = "game://scenes/m4_vehicle_sandbox.scene.json";
        ModuleConfig.DeterministicClock = true;
        ModuleConfig.WorkerThreads = 2;
        ModuleConfig.GameModule = &Module;

        runtime::Runtime ModuleEngine;
        REQUIRE(ModuleEngine.Initialize(ModuleConfig));
        world::World& ModuleWorld = ModuleEngine.GetWorld();
        const world::EntityId P = ModuleWorld.FindEntityByName("PlayerCharacter");
        const world::EntityId C = ModuleWorld.FindEntityByName("SportsCoupe");
        REQUIRE(P.IsValid());
        REQUIRE(C.IsValid());
        ModuleWorld.TryGet<world::TransformComponent>(P)->Position = core::WorldPosition64{-2.05, 0.02, 0.0};
        REQUIRE(ModuleEngine.StepFrames(4) == 4ULL);
        platform::InputFrame EnterF{};
        EnterF.SetButtonDown(platform::InputButton::Interact, true);
        ModuleEngine.GetPlatform().InjectInput(EnterF);
        REQUIRE(ModuleEngine.StepFrames(26) == 26ULL);
        REQUIRE(
            ModuleWorld.TryGet<games::vehicle_sandbox::VehicleOccupantComponent>(P)->State ==
            games::vehicle_sandbox::VehicleOccupantState::Driving
        );
        REQUIRE(ModuleWorld.DestroyEntity(P));
        REQUIRE(ModuleEngine.StepFrames(2) == 2ULL);
        const auto* DeadDriverCar = ModuleWorld.TryGet<physics::VehicleComponent>(C);
        const auto* DeadDriverGame = ModuleWorld.TryGet<games::vehicle_sandbox::VehicleGameplayComponent>(C);
        REQUIRE(DeadDriverCar != nullptr);
        REQUIRE(DeadDriverGame != nullptr);
        CHECK_FALSE(DeadDriverGame->Driver.IsSet());
        CHECK(DeadDriverCar->ThrottleInput == 0.0f);
        CHECK(DeadDriverCar->ParkingBrakeEngaged);
        ModuleEngine.Shutdown();
    }

    // 5. Bidirectional WorldLifecycleSubscription safety: both subscriber-first and World-first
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

TEST_CASE(
    "Engine/Content boundary guardrail: pure engine runs without IGameModule and keeps vehicle "
    "gameplay out of core",
    "[gameplay][guardrails]"
) {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    // 1. Pure engine Runtime (GameModule = nullptr) boots, loads scenes, steps character/camera,
    // and never registers content-layer VehicleOccupant/VehicleGameplay components or "Vehicle"
    // input context.
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-pure-engine-guardrail";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.GameContentRootDirectory = GetVehicleSandboxContentDirectory();
    Config.InitialScenePath = "game://scenes/m4_vehicle_sandbox.scene.json";
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;
    Config.GameModule = nullptr;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    CHECK(Engine.GetGameModule() == nullptr);
    CHECK(Engine.IsSceneGameModuleMismatched());
    CHECK_FALSE(Engine.GetTuningRegistry().HasDomain("vehicle_gameplay"));
    CHECK_FALSE(Engine.GetInputActions().HasContext("Vehicle"));

    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId Player = WorldRef.FindEntityByName("PlayerCharacter");
    REQUIRE(Player.IsValid());
    WorldRef.TryGet<world::TransformComponent>(Player)->Position = core::WorldPosition64{-2.05, 0.02, 0.0};
    REQUIRE(Engine.StepFrames(5) == 5ULL);

    // Pressing Interact next to SportsCoupe with NO IGameModule attached must NOT enter the car!
    platform::InputFrame InteractFrame{};
    InteractFrame.SetButtonDown(platform::InputButton::Interact, true);
    Engine.GetPlatform().InjectInput(InteractFrame);
    REQUIRE(Engine.StepFrames(20) == 20ULL);

    const auto* Character = WorldRef.TryGet<physics::CharacterControllerComponent>(Player);
    REQUIRE(Character != nullptr);
    CHECK_FALSE(Character->ExternalControlActive);
    CHECK(Character->State == physics::CharacterMovementState::Grounded);
    CHECK(Engine.GetInputActions().GetActiveContext() == "Default");

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE(
    "Parked vehicles settle onto 4 wheels and sleep without rattling or lateral creep",
    "[physics][vehicle][m4][m5]"
) {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    auto VerifyParkedSceneVehicle = [](std::string_view ScenePath, std::string_view VehicleName) {
        runtime::RuntimeConfig Config{};
        Config.InstanceName = "plana-parked-vehicle-sleep";
        Config.Mode = runtime::RuntimeMode::Headless;
        Config.Graphics = runtime::GraphicsMode::Disabled;
        Config.DemoScene = render::DemoSceneKind::WorldScene;
        Config.ContentRootDirectory = GetContentDirectory().string();
        Config.GameContentRootDirectory = GetVehicleSandboxContentDirectory();
        Config.InitialScenePath = std::string(ScenePath);
        Config.FixedTimestepSec = 1.0 / 60.0;
        Config.DeterministicClock = true;
        Config.WorkerThreads = 2;

        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(Config));
        REQUIRE(Engine.StepFrames(120) == 120ULL);

        world::World& WorldRef = Engine.GetWorld();
        const world::EntityId VehicleEntity = WorldRef.FindEntityByName(VehicleName);
        REQUIRE(VehicleEntity.IsValid());

        const auto* Vehicle = WorldRef.TryGet<physics::VehicleComponent>(VehicleEntity);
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
    };

    VerifyParkedSceneVehicle("game://scenes/m4_vehicle_sandbox.scene.json", "SportsCoupe");
    VerifyParkedSceneVehicle("engine://scenes/m5_humanoid_showcase.scene.json", "TestCoupe");

    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE(
    "IGameModule character input opt-out, raw KeyCode AgentDispatcher injection, and VFS ListFiles",
    "[gameplay][platform][guardrails]"
) {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    class CustomInputGameModule final : public gameplay::IGameModule {
    public:
        bool SawInventoryKeyPressed = false;
        bool SawChoice1KeyDown = false;

        [[nodiscard]] std::string_view GetName() const noexcept override {
            return "custom_input_module";
        }

        [[nodiscard]] bool HandlesCharacterInput() const noexcept override {
            return true;
        }

        bool OnInitialize(gameplay::GameModuleContext& Context) override {
            platform::InputContextBindings Bindings{};
            Bindings.Actions["inventory"] = {platform::KeyCode::KeyI};
            Bindings.Actions["choice_1"] = {platform::KeyCode::Digit1};
            Context.InputContexts.RegisterContext("Dialogue", std::move(Bindings));
            return true;
        }

        void OnSceneLoaded(gameplay::GameModuleContext& Context) override {
            Context.InputContexts.SetActiveContext("Dialogue");
        }

        bool OnRegisterSystems(gameplay::GameSystemRegistrar& Systems, std::string& OutError) override {
            gameplay::GameSystemDescription Description{};
            Description.Name = "custom_input_module.read_actions";
            Description.Stage = gameplay::GameSystemStage::Input;
            Description.Run = [this](gameplay::GameModuleContext& /*Context*/, const gameplay::GameStepInfo& Step) {
                if (Step.ResolvedInput->WasActionPressed("inventory")) {
                    SawInventoryKeyPressed = true;
                }
                if (Step.ResolvedInput->IsActionDown("choice_1")) {
                    SawChoice1KeyDown = true;
                }
            };
            return Systems.Add(std::move(Description), OutError);
        }
    };

    CustomInputGameModule Module;
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-custom-input-optout";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = PLANA_TEST_CONTENT_DIR;
    Config.GameContentRootDirectory = GetVehicleSandboxContentDirectory();
    Config.InitialScenePath = "game://scenes/m4_vehicle_sandbox.scene.json";
    Config.GameModule = &Module;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));

    // Verify VFS dynamic scene enumeration discovers all .scene.json files in sorted order.
    const std::vector<std::string> Scenes = Engine.GetVfs().ListFiles("engine://scenes", ".scene.json");
    CHECK(Scenes.size() >= 4u);
    CHECK(std::ranges::is_sorted(Scenes));
    CHECK(std::ranges::find(Scenes, "engine://scenes/default_sandbox.scene.json") != Scenes.end());
    CHECK(std::ranges::find(Scenes, "engine://scenes/m5_humanoid_showcase.scene.json") != Scenes.end());

    // Inject MoveForward + Sprint + raw KeyI + Digit1 via AgentDispatcher sim.step.
    // Because Module.HandlesCharacterInput() == true, PlayerCharacter must NOT receive default move/sprint input.
    agent::AgentDispatcher Dispatcher(Engine);
    const nlohmann::json Response = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "sim.step"},
        {"params",
         {{"frames", 2},
          {"inputs", {{{"buttons", {"MoveForward", "Sprint"}}, {"keys", {"KeyI", "Digit1"}}, {"repeat", 2}}}}}},
    });
    REQUIRE(Response.contains("result"));

    const world::EntityId Player = Engine.GetWorld().FindEntityByName("PlayerCharacter");
    REQUIRE(Player.IsValid());
    const auto* Character = Engine.GetWorld().TryGet<physics::CharacterControllerComponent>(Player);
    REQUIRE(Character != nullptr);
    CHECK(Character->MoveInput.x == 0.0f);
    CHECK(Character->MoveInput.y == 0.0f);
    CHECK_FALSE(Character->SprintHeld);
    CHECK(Module.SawInventoryKeyPressed);
    CHECK(Module.SawChoice1KeyDown);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
