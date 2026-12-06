#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <memory>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "TestGpu.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/Log.h"
#include "plana/gameplay/CameraRigSystem.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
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

[[nodiscard]] std::filesystem::path GetContentDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

constexpr std::string_view ShowcaseScene = PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json";

[[nodiscard]] plana::runtime::RuntimeConfig MakeHeadlessConfig(const char* InstanceName, std::string_view ScenePath) {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = InstanceName;
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath = std::string(ScenePath);
    Config.FixedTimestepSec = 1.0 / 60.0;
    Config.DeterministicClock = true;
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
void DriveShowcaseCoupe(plana::physics::VehicleComponent& Vehicle, plana::usize Tick) {
    Vehicle.ThrottleInput = 0.0f;
    Vehicle.BrakeInput = 0.0f;
    Vehicle.SteerInput = 0.0f;
    Vehicle.HandbrakeInput = false;
    if (Tick < 60u) {
        return;
    }
    Vehicle.ParkingBrakeEngaged = false;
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
        Vehicle.ParkingBrakeEngaged = true;
    }
}

}  // namespace

TEST_CASE(
    "Third person character climbs stairs and the spring arm pulls in behind a wall",
    "[character][camera][third_person_sample]"
) {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::RuntimeConfig Config =
        MakeHeadlessConfig("plana-stairs-and-spring-arm", "game://scenes/third_person_sample.scene.json");
    Config.GameModule = &Module;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));

    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId Player = WorldRef.FindEntityByName("PlayerMannequin");
    const world::EntityId CameraEntity = WorldRef.FindEntityByName("PlayerCamera");
    REQUIRE(Player.IsValid());
    REQUIRE(CameraEntity.IsValid());

    // 1. Settle on foot, then walk up the 0.2 m stairs (x 7, first step at z 3.0, top 1.2 m) without jumping.
    REQUIRE(Engine.StepFrames(10) == 10);
    CHECK(WorldRef.TryGet<physics::CharacterControllerComponent>(Player)->IsGrounded);
    WorldRef.TryGet<world::TransformComponent>(Player)->Position = core::WorldPosition64{7.0, 0.02, 1.8};
    WorldRef.TryGet<gameplay::ThirdPersonCameraComponent>(CameraEntity)->OrbitYawDeg = core::Degrees{0.0f};
    f64 HighestY = 0.0;
    for (plana::i32 Tick = 0; Tick < 180; ++Tick) {
        platform::InputFrame WalkFrame{};
        WalkFrame.MoveAxis = core::Vec2{0.0f, 1.0f};
        Engine.GetPlatform().InjectInput(WalkFrame);
        REQUIRE(Engine.StepFrame());
        HighestY = std::max(HighestY, WorldRef.TryGet<world::TransformComponent>(Player)->Position.Y);
    }
    CHECK(HighestY > 0.75);

    // 2. Spring-arm sphere-sweep wall avoidance when a wall stands between the pivot and the camera. Stand on open
    // ground behind the start first, so nothing but the test panel can touch the arm.
    WorldRef.TryGet<world::TransformComponent>(Player)->Position = core::WorldPosition64{0.0, 0.02, -8.0};
    REQUIRE(Engine.StepFrames(10) == 10);
    auto* CameraRigComponent = WorldRef.TryGet<gameplay::ThirdPersonCameraComponent>(CameraEntity);
    REQUIRE(CameraRigComponent != nullptr);
    for (plana::i32 Tick = 0; Tick < 60 && CameraRigComponent->CurrentProfileBlend < 1.0f; ++Tick) {
        REQUIRE(Engine.StepFrame());
    }
    REQUIRE(CameraRigComponent->CurrentProfileBlend == 1.0f);
    for (plana::i32 Tick = 0; Tick < 60 && CameraRigComponent->WallOccluded; ++Tick) {
        REQUIRE(Engine.StepFrame());
    }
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
    const core::WorldPosition64 PlayerPositionBeforeOcclusion =
        WorldRef.TryGet<world::TransformComponent>(Player)->Position;

    // A small panel across the pivot -> camera segment only.
    const world::EntityId CameraWall = WorldRef.CreateEntity("CameraOccluderWall");
    auto& CameraWallTransform = WorldRef.AddOrReplace<world::TransformComponent>(CameraWall);
    CameraWallTransform.Position = PivotPosition.Translated(-LookDirection * (DesiredArm * 0.45f));
    CameraWallTransform.Rotation = glm::angleAxis(YawRad, core::Vec3{0.0f, 1.0f, 0.0f});
    auto& CameraWallCollider = WorldRef.AddOrReplace<physics::ColliderComponent>(CameraWall);
    CameraWallCollider.Shape = physics::ColliderShapeKind::Box;
    CameraWallCollider.HalfExtents = core::Vec3{0.9f, 0.6f, 0.15f};

    // The idle player must stay put across the occlude/recover window, so nothing but the panel moves the arm.
    f64 MaxPlayerDriftSquared = 0.0;
    auto StepAndTrackDrift = [&](plana::i32 Frames) {
        for (plana::i32 Tick = 0; Tick < Frames; ++Tick) {
            REQUIRE(Engine.StepFrame());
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

    // Removing the occluder smoothly recovers the spring-arm length.
    REQUIRE(WorldRef.DestroyEntity(CameraWall));
    StepAndTrackDrift(30);
    CHECK_FALSE(CameraRigComponent->WallOccluded);
    CHECK(CameraRigComponent->CurrentArmLengthM > DesiredArm * 0.97f);
    CHECK(MaxPlayerDriftSquared < 0.05 * 0.05);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("AgentDispatcher multi-domain live tuning, repeat inputs, and subsystem inspect", "[agent][tuning]") {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeHeadlessConfig("plana-agent-tuning", ShowcaseScene)));
    agent::AgentDispatcher Dispatcher(Engine);

    // 1. Inspect the physics, animation, input and camera rig subsystems.
    for (const char* Subsystem : {"physics", "anim", "input", "camera_rig"}) {
        const nlohmann::json Response = Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", "subsystem.inspect"},
            {"params", {{"subsystem", Subsystem}}},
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
        {"params", {{"domain", "vehicle"}, {"patch", {{"chassis_mass_kg", -50.0f}}}}},
    });
    CHECK(BadVehiclePatch.contains("error"));

    const nlohmann::json GoodVehiclePatch = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 4},
        {"method", "tuning.patch"},
        {"params", {{"domain", "vehicle"}, {"patch", {{"max_engine_torque_nm", 720.0f}}}}},
    });
    REQUIRE(GoodVehiclePatch.contains("result"));
    CHECK(Engine.GetPhysics().GetVehicleTuning().GetProfile("sports_coupe").MaxEngineTorqueNm == Catch::Approx(720.0f));

    // A patch holds fields only: the file format, fields next to 'patch', an unknown profile and a profile on a
    // domain without profiles are refused.
    for (const nlohmann::json& RefusedParams : {
             nlohmann::json{{"domain", "vehicle"}, {"max_engine_torque_nm", 700.0f}},
             nlohmann::json{
                 {"domain", "vehicle"},
                 {"patch", {{"profiles", {{"sports_coupe", nlohmann::json::object()}}}}}
             },
             nlohmann::json{{"domain", "vehicle"}, {"patch", {{"max_engine_torque_nm", 700.0f}}}, {"profile", "tank"}},
             nlohmann::json{{"domain", "surfaces"}, {"patch", nlohmann::json::object()}, {"profile", "default"}},
         }) {
        const nlohmann::json Refused = Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 6},
            {"method", "tuning.patch"},
            {"params", RefusedParams},
        });
        INFO(RefusedParams.dump());
        CHECK(Refused.contains("error"));
    }
    // Domains without profiles take their fields the same way.
    for (const nlohmann::json& AcceptedParams : {
             nlohmann::json{{"domain", "surfaces"}, {"patch", {{"Ice", {{"friction", 0.05f}}}}}},
             nlohmann::json{{"domain", "input"}, {"patch", {{"default_context", "Default"}}}},
         }) {
        const nlohmann::json Accepted = Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 7},
            {"method", "tuning.patch"},
            {"params", AcceptedParams},
        });
        INFO(AcceptedParams.dump());
        CHECK(Accepted.contains("result"));
    }
    CHECK(Engine.GetPhysics().GetVehicleTuning().GetProfile("sports_coupe").MaxEngineTorqueNm == Catch::Approx(720.0f));

    // 3. Scripted sim.step with 'repeat': the player walks forward after a short wait.
    const world::EntityId Hero = Engine.GetWorld().FindEntityByName("VrmHeroine");
    REQUIRE(Hero.IsValid());
    const core::WorldPosition64 StartPosition = Engine.GetWorld().TryGet<world::TransformComponent>(Hero)->Position;
    const nlohmann::json StepResponse = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 5},
        {"method", "sim.step"},
        {"params",
         {
             {"frames", 120},
             {"inputs",
              nlohmann::json::array({
                  {{"repeat", 30}},
                  {{"move_axis", {0.0f, 1.0f}}, {"repeat", 90}},
              })},
         }},
    });
    REQUIRE(StepResponse.contains("result"));
    CHECK(StepResponse["result"]["frames_executed"].get<u64>() == 120ULL);
    CHECK(Engine.GetWorld().TryGet<world::TransformComponent>(Hero)->Position.DistanceSquaredTo(StartPosition) > 1.0);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("AgentDispatcher AI direct gameplay: action-name inputs, game Inspect, step + observe", "[agent]") {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::RuntimeConfig Config =
        MakeHeadlessConfig("plana-agent-direct-play", "game://scenes/third_person_sample.scene.json");
    Config.GameModule = &Module;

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
    CHECK(Game["result"]["active"] == "ThirdPersonSample");
    REQUIRE(Game["result"]["state"]["runners"].size() >= 1u);
    CHECK(Game["result"]["state"]["runners"][0]["finished"] == false);
    CHECK(Engine.Inspect()["game_module"]["state"]["runners"].size() >= 1u);

    const world::EntityId Player = Engine.GetWorld().FindEntityByName("PlayerMannequin");
    REQUIRE(Player.IsValid());
    const core::WorldPosition64 StartPosition = Engine.GetWorld().TryGet<world::TransformComponent>(Player)->Position;
    const u64 FramesBefore = Engine.GetStats().FramesExecuted;

    // Bad requests fail before any frame runs.
    const nlohmann::json UnknownAction =
        Call("sim.step", {{"frames", 10}, {"inputs", nlohmann::json::array({{{"actions", {"teleport"}}}})}});
    REQUIRE(UnknownAction.contains("error"));
    CHECK(UnknownAction["error"]["message"].get<std::string>().find("interact") != std::string::npos);
    const nlohmann::json BadObserve = Call("sim.step", {{"frames", 10}, {"observe", {{"score", true}}}});
    CHECK(BadObserve.contains("error"));
    CHECK(Engine.GetStats().FramesExecuted == FramesBefore);

    // Jump by action name and walk, observing the result in the same call.
    const nlohmann::json Step = Call(
        "sim.step",
        {
            {"frames", 120},
            {"inputs",
             nlohmann::json::array({
                 {{"repeat", 5}},
                 {{"actions", {"jump"}}},
                 {{"repeat", 24}},
                 {{"move_axis", {-1.0f, 0.0f}}, {"repeat", 90}},
             })},
            {"observe",
             {
                 {"game", true},
                 {"input", true},
                 {"entities", {"PlayerMannequin", "NoSuchEntity"}},
                 {"subsystems", {"physics"}},
             }},
        }
    );
    REQUIRE(Step.contains("result"));
    const nlohmann::json& Result = Step["result"];
    CHECK(Result["frames_executed"].get<u64>() == 120ULL);
    CHECK(Result["resolved_inputs"]["actions"]["jump"] == "Default");

    const nlohmann::json& Observed = Result["observe"];
    REQUIRE(Observed["game"]["state"]["runners"].size() >= 1u);
    CHECK(Observed["game"]["state"]["runners"][0]["name"] == "PlayerMannequin");
    CHECK(Observed["input"]["active_context"] == "Default");
    REQUIRE(Observed["entities"].size() == 2u);
    CHECK(Observed["entities"][0]["name"] == "PlayerMannequin");
    CHECK(Observed["entities"][0].contains("world"));
    CHECK(Observed["entities"][1].contains("error"));
    CHECK(Observed["subsystems"].contains("physics"));
    CHECK(Engine.GetWorld().TryGet<world::TransformComponent>(Player)->Position.DistanceSquaredTo(StartPosition) > 1.0);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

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
            DriveShowcaseCoupe(*WorldRef.TryGet<physics::VehicleComponent>(Coupe), Tick);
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

TEST_CASE("Vehicle and character scene physics debug draw renders without validation errors", "[render][physics]") {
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
    CarComponent->ParkingBrakeEngaged = false;
    CarComponent->ThrottleInput = 1.0f;
    for (plana::i32 Tick = 0; Tick < 180; ++Tick) {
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

TEST_CASE("Engine without a game module never puts a character into a car", "[gameplay][guardrails]") {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    // Entering and driving vehicles is game logic: a pure engine Runtime (GameModule = nullptr) loads a scene with a
    // car and a player, registers no vehicle input context, and pressing Interact beside the car does nothing.
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeHeadlessConfig("plana-pure-engine-guardrail", ShowcaseScene)));
    CHECK(Engine.GetGameModule() == nullptr);
    CHECK_FALSE(Engine.IsSceneGameModuleMismatched());
    CHECK_FALSE(Engine.GetInputActions().HasContext("Vehicle"));

    world::World& WorldRef = Engine.GetWorld();
    const world::EntityId Player = WorldRef.FindEntityByName("VrmHeroine");
    const world::EntityId Coupe = WorldRef.FindEntityByName("TestCoupe");
    REQUIRE(Player.IsValid());
    REQUIRE(Coupe.IsValid());
    WorldRef.TryGet<world::TransformComponent>(Player)->Position =
        WorldRef.TryGet<world::TransformComponent>(Coupe)->Position.Translated(core::Vec3{-2.0f, -0.64f, 0.0f});
    REQUIRE(Engine.StepFrames(20) == 20ULL);

    platform::InputFrame InteractFrame{};
    InteractFrame.SetKeyDown(platform::KeyCode::KeyE, true);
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
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE(
    "A game input context without move keys stops the character, raw KeyCode AgentDispatcher injection, and VFS "
    "ListFiles",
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
    Config.InstanceName = "plana-custom-input-context";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = PLANA_TEST_CONTENT_DIR;
    Config.InitialScenePath = PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json";
    Config.GameModule = &Module;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));

    // Verify VFS dynamic scene enumeration discovers all .scene.json files in sorted order.
    const std::vector<std::string> Scenes = Engine.GetVfs().ListFiles("engine://scenes", ".scene.json");
    CHECK(Scenes.size() >= 4u);
    CHECK(std::ranges::is_sorted(Scenes));
    CHECK(std::ranges::find(Scenes, "engine://scenes/default_sandbox.scene.json") != Scenes.end());
    CHECK(std::ranges::find(Scenes, "engine://scenes/lookdev_day.scene.json") != Scenes.end());

    // Inject W + Left Shift (Default move / sprint) + KeyI + Digit1 via AgentDispatcher sim.step.
    // The active "Dialogue" context has no move binding or sprint action, so VrmHeroine gets no move/sprint input.
    agent::AgentDispatcher Dispatcher(Engine);
    const nlohmann::json Response = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "sim.step"},
        {"params", {{"frames", 2}, {"inputs", {{{"keys", {"KeyW", "LeftShift", "KeyI", "Digit1"}}, {"repeat", 2}}}}}},
    });
    REQUIRE(Response.contains("result"));

    const world::EntityId Player = Engine.GetWorld().FindEntityByName("VrmHeroine");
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
