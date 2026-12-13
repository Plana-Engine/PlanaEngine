#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "TestPaths.h"
#include "TestPlayerJoin.h"
#include "ThirdPersonCourseState.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/AnimationGraph.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/gameplay/CameraRigEngine.h"
#include "plana/gameplay/Player.h"
#include "plana/gameplay/PlayerSpawn.h"
#include "plana/games/third_person_sample/Prefabs.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace {

// Holds "forward" and presses jump on every other tick, so a fresh press is always inside the jump buffer when the
// character lands (a held button is only one press).
[[nodiscard]] plana::core::Json BuildForwardHopInputs(plana::i32 Ticks) {
    plana::core::Json Inputs = plana::core::Json::MakeArray();
    for (plana::i32 Tick = 0; Tick < Ticks; ++Tick) {
        plana::core::Json Frame = {{"move_axis", {0.0f, 1.0f}}};
        if (Tick % 2 == 0) {
            Frame["actions"] = {"jump"};
        }
        Inputs.PushBack(std::move(Frame));
    }
    return Inputs;
}

[[nodiscard]] plana::runtime::RuntimeConfig MakeSampleConfig(plana::gameplay::IGameModule& Module) {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-third-person-sample";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = "game://scenes/third_person_sample.scene.json";
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;
    Config.GameModule = &Module;
    return Config;
}

}  // namespace

TEST_CASE(
    "Third Person Sample: an agent hops up the riser course to the goal",
    "[third_person_sample][game_project][slow]"
) {
    using namespace plana;

    const bool PreviousConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);

    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeSampleConfig(Module)));
    test::StepJoinTick(Engine);
    agent::AgentDispatcher Dispatcher(Engine);

    const auto Call = [&Dispatcher](const char* Method, const plana::core::Json& Params) {
        return Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", Method},
            {"params", Params},
        });
    };

    // Before playing: the player stands at the start and has not finished.
    const plana::core::Json Start = Call("engine_state", {{"subsystem", "game"}});
    REQUIRE(Start.Contains("result"));
    CHECK(Start["result"]["active"] == "third_person_sample");
    const auto WorldQuery = [&Call](const plana::core::Json& Params) {
        return Call("world_query", Params)["result"];
    };
    const plana::core::Json StartState = test::ReadCourseState(WorldQuery);
    REQUIRE(StartState["runners"].Size() == 1u);
    CHECK(StartState["runners"][0]["name"] == "PlayerMannequin");
    CHECK(StartState["runners"][0]["player_controlled"] == true);
    CHECK(StartState["runners"][0]["finished"] == false);
    CHECK(StartState["runners"][0]["finished_sim_tick"].IsNull());
    REQUIRE(StartState["goals"].Size() == 1u);
    CHECK(StartState["goals"][0] == "CourseGoal");

    // The player is the mannequin prefab: the scene names only its path and placement.
    const world::EntityId Player = Engine.GetWorld().FindEntityByName("PlayerMannequin");
    const auto* PlayerPrefab = Engine.GetWorld().TryGet<world::PrefabComponent>(Player);
    REQUIRE(PlayerPrefab != nullptr);
    CHECK(PlayerPrefab->Path == games::third_person_sample::prefabs::PlayerMannequin());
    CHECK(Engine.GetWorld().TryGet<physics::CharacterControllerComponent>(Player) != nullptr);

    // Settle on the ground, then walk forward (-Z) while jumping up four 0.6 m risers.
    const plana::core::Json Settle = Call("sim_step", {{"frames", 30}});
    REQUIRE(Settle.Contains("result"));

    constexpr plana::i32 HopTicks = 900;  // 15 s at the 1.6 m/s walk
    const plana::core::Json Hop = Call(
        "sim_step",
        {
            {"frames", HopTicks},
            {"inputs", BuildForwardHopInputs(HopTicks)},
        }
    );
    REQUIRE(Hop.Contains("result"));
    const plana::core::Json Game = test::ReadCourseState(WorldQuery);
    INFO("game state after hopping: " << plana::core::ToCompactJsonText(Game));
    REQUIRE(Game["runners"].Size() == 1u);
    const plana::core::Json& Runner = Game["runners"][0];
    CHECK(Runner["finished"] == true);
    CHECK(Runner["finished_goal"] == "CourseGoal");
    CHECK(Runner["finished_sim_tick"].IsInteger());
    // Moving forward with the yaw-0 camera means -Z; the player ended past the first riser.
    CHECK(Runner["position"][2].AsF64().value_or(0.0) < -4.0);

    Engine.Shutdown();
    plana::core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("Third Person Sample: each runner keeps its own course result", "[third_person_sample][game_project]") {
    using namespace plana;

    const bool PreviousConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);

    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeSampleConfig(Module)));
    test::StepJoinTick(Engine);
    world::World& World = Engine.GetWorld();

    // A second runner (not player-controlled) waits at the start next to the player.
    const world::EntityId Player = World.FindEntityByName("PlayerMannequin");
    REQUIRE(Player.IsValid());
    const world::EntityId Rival = World.Spawn("RivalRunner");
    World.AddOrReplace<world::TransformComponent>(Rival).Position = plana::core::WorldPosition64{-2.0, 0.0, 0.0};
    World.AddOrReplace<physics::CharacterControllerComponent>(Rival);
    World.AddOrReplace<games::third_person_sample::CourseRunnerComponent>(Rival);
    REQUIRE(Engine.StepFrames(5) == 5);

    // Moves the player like game code does: a TeleportRequest, taken on the next tick.
    const auto MovePlayer = [&World, Player](const plana::core::WorldPosition64& Position) {
        World.SendRequest(physics::TeleportRequest{.Target = World.MakeRef(Player), .Position = Position});
    };

    // Put only the player on the goal platform (top 2.4 m, centered at z = -12 m).
    MovePlayer(plana::core::WorldPosition64{0.0, 2.45, -12.0});
    REQUIRE(Engine.StepFrames(5) == 5);

    const auto* PlayerRunner = World.TryGet<games::third_person_sample::CourseRunnerComponent>(Player);
    const auto* RivalRunner = World.TryGet<games::third_person_sample::CourseRunnerComponent>(Rival);
    REQUIRE(PlayerRunner != nullptr);
    REQUIRE(RivalRunner != nullptr);
    CHECK(PlayerRunner->Finished);
    CHECK(PlayerRunner->FinishedGoal.Id == World.GetUuid(World.FindEntityByName("CourseGoal")));
    CHECK_FALSE(RivalRunner->Finished);

    // The result is kept: leaving the goal does not clear it, and the first finishing tick stays.
    const u64 FinishedTick = PlayerRunner->FinishedSimTick;
    MovePlayer(plana::core::WorldPosition64{0.0, 0.0, 0.0});
    REQUIRE(Engine.StepFrames(5) == 5);
    CHECK(PlayerRunner->Finished);
    CHECK(PlayerRunner->FinishedSimTick == FinishedTick);

    Engine.Shutdown();
    plana::core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE(
    "Third Person Sample: stairs are walked smoothly and a ledge is a fall at once",
    "[third_person_sample][game_project][anim][slow]"
) {
    using namespace plana;

    const bool PreviousConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);

    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeSampleConfig(Module)));
    test::StepJoinTick(Engine);
    agent::AgentDispatcher Dispatcher(Engine);
    world::World& World = Engine.GetWorld();
    const world::EntityId Player = World.FindEntityByName("PlayerMannequin");
    REQUIRE(Player.IsValid());

    const auto Step = [&Dispatcher](
                          plana::i32 Frames,
                          f32 Forward,
                          const plana::core::Json& Actions = plana::core::Json::MakeArray()
                      ) {
        const plana::core::Json Result = Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", "sim_step"},
            {"params",
             {{"frames", Frames},
              {"inputs",
               plana::core::Json::MakeArray(
                   {{{"move_axis", {0.0f, Forward}}, {"actions", Actions}, {"repeat", Frames}}}
               )}}},
        });
        REQUIRE(Result.Contains("result"));
    };
    const auto PlacePlayer = [&](const plana::core::WorldPosition64& Position) {
        World.SendRequest(physics::TeleportRequest{.Target = World.MakeRef(Player), .Position = Position});
        Step(60, 0.0f);
    };
    const auto PlayerState = [&] {
        return World.TryGet<anim::LocomotionInputRuntimeComponent>(Player)->Posture;
    };
    const auto PlayerPosition = [&] {
        return World.TryGet<world::TransformComponent>(Player)->Position;
    };

    // Up the stairs: the feet rise before they reach the edge of the next tread.
    const auto DeepestToeM = [&](const plana::core::Json& Actions) {
        PlacePlayer(plana::core::WorldPosition64{-7.0, 0.0, -1.5});
        f64 DeepestM = 0.0;
        for (plana::i32 Tick = 0; Tick < 400 && PlayerPosition().Z > -6.0; ++Tick) {
            Step(1, 1.0f, Actions);
            const asset::HumanoidAvatarData* Avatar = plana::anim::FindEntityAvatar(Engine.GetWorld(), Player);
            const auto Model = plana::anim::FindModelSpaceMatrices(Engine.GetWorld(), Player);
            for (const asset::HumanoidBoneId Bone :
                 {asset::HumanoidBoneId::LeftToes, asset::HumanoidBoneId::RightToes}) {
                const plana::core::Vec3 Ball{Model[static_cast<usize>(Avatar->FindJointIndex(Bone))][3]};
                const f64 ToeZ = PlayerPosition().Z + static_cast<f64>(Ball.z);
                // Six treads of 0.2 m by 0.45 m from z = -3.
                const f64 TreadM = std::clamp(std::floor((-3.0 - ToeZ) / 0.45) + 1.0, 0.0, 6.0) * 0.2;
                DeepestM = std::max(DeepestM, TreadM - PlayerPosition().Y - static_cast<f64>(Ball.y));
            }
        }
        CHECK(PlayerPosition().Y > 1.1);
        return DeepestM;
    };
    const f64 WalkingM = DeepestToeM(plana::core::Json::MakeArray());
    const f64 CrouchedM = DeepestToeM({"crouch"});
    const f64 SprintingM = DeepestToeM({"sprint"});
    CAPTURE(WalkingM, CrouchedM, SprintingM);
    CHECK(std::max({WalkingM, CrouchedM, SprintingM}) < 0.04);

    // Down the stairs: every tick looks like walking, and the hips never jerk from tread to tread.
    PlacePlayer(plana::core::WorldPosition64{-7.0, 1.2, -8.0});
    const f64 TopM = PlayerPosition().Y;
    REQUIRE(TopM > 1.0);
    std::vector<f64> HipsM;
    plana::i32 AirborneTicks = 0;
    for (plana::i32 Tick = 0; Tick < 330; ++Tick) {
        Step(1, -1.0f);
        AirborneTicks += PlayerState() == anim::LocomotionAnimationState::Grounded ? 0 : 1;
        const asset::HumanoidAvatarData* Avatar = plana::anim::FindEntityAvatar(Engine.GetWorld(), Player);
        REQUIRE(Avatar != nullptr);
        const i32 Hips = Avatar->FindJointIndex(asset::HumanoidBoneId::Hips);
        const auto Model = plana::anim::FindModelSpaceMatrices(Engine.GetWorld(), Player);
        HipsM.push_back(PlayerPosition().Y + static_cast<f64>(Model[static_cast<usize>(Hips)][3].y));
    }
    CHECK(PlayerPosition().Y < 0.05);
    CHECK(AirborneTicks == 0);
    f64 LargestMps2 = 0.0;
    for (usize Index = 2; Index < HipsM.size(); ++Index) {
        LargestMps2 =
            std::max(LargestMps2, std::abs(HipsM[Index] - 2.0 * HipsM[Index - 1] + HipsM[Index - 2]) * 3600.0);
    }
    CHECK(LargestMps2 < 100.0);

    // Standing on the ramp does not creep downhill.
    PlacePlayer(plana::core::WorldPosition64{-7.0, 0.62, -10.35});
    const f64 StandingZ = PlayerPosition().Z;
    Step(120, 0.0f);
    CHECK(PlayerPosition().Y > 0.3);
    CHECK(std::abs(PlayerPosition().Z - StandingZ) < 0.005);

    // Pushing against a wall the legs stand still, and no foot climbs a wall too high to step on.
    PlacePlayer(plana::core::WorldPosition64{0.0, 0.0, -3.0});
    // Long enough for the capsule to reach its walk speed (its acceleration is the prefab's), then a few ticks more.
    const auto& Controller = *World.TryGet<physics::CharacterControllerComponent>(Player);
    const f64 TickSec = std::as_const(World).TryGetResource<world::FixedTime>()->DeltaSec;
    Step(
        static_cast<plana::i32>(std::ceil(Controller.WalkSpeedMps / Controller.GroundAccelerationMps2 / TickSec)) + 4,
        1.0f
    );
    CHECK(World.TryGet<anim::LocomotionInputRuntimeComponent>(Player)->LocomotionSpeedMps > 1.0f);
    f32 HighestFootM = 0.0f;
    for (plana::i32 WallTick = 0; WallTick < 90; ++WallTick) {
        Step(1, 1.0f);
        const auto* Placement = World.TryGet<anim::FootPlacementRuntimeComponent>(Player);
        HighestFootM = std::max({HighestFootM, Placement->LeftFootTargetModel.y, Placement->RightFootTargetModel.y});
    }
    CHECK(HighestFootM < 0.1f);
    CHECK(World.TryGet<anim::LocomotionInputRuntimeComponent>(Player)->LocomotionSpeedMps < 0.05f);

    // Off the 2.4 m goal platform: no walking on air, and the legs skip the take-off of a jump.
    PlacePlayer(plana::core::WorldPosition64{0.0, 2.4, -13.0});
    plana::i32 Tick = 0;
    for (; Tick < 180 && PlayerState() != anim::LocomotionAnimationState::Jumping; ++Tick) {
        Step(1, 1.0f);
    }
    REQUIRE(Tick < 180);
    CHECK(PlayerPosition().Y > 2.1);
    Step(1, 1.0f);
    // The jump state starts where its clips fall (the graph's fall_start_sec), past the take-off.
    const std::shared_ptr<const anim::AnimationGraph> Graph = Engine.GetAnimationEngine().GetAnimationGraphs().Get(
        World.TryGet<anim::AnimationGraphPlayerComponent>(Player)->Graph.GetPath()
    );
    REQUIRE(Graph != nullptr);
    const f32 FallStartSec = Graph->StateClips.at("Jumping").FallStartSec;
    REQUIRE(FallStartSec > 0.0f);
    CHECK(World.TryGet<anim::AnimatorRuntimeComponent>(Player)->StateLocalTimeSec >= FallStartSec);

    Engine.Shutdown();
    plana::core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE(
    "Third Person Sample: a fallen player gets a new character at the start, and its camera follows the new one",
    "[third_person_sample][game_project][player]"
) {
    using namespace plana;
    const bool PreviousConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);

    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeSampleConfig(Module)));
    test::StepJoinTick(Engine);
    world::World& World = Engine.GetWorld();
    auto* const Player = World.TryGet<gameplay::PlayerComponent>(World.FindEntityByName("PlayerSlot0"));
    REQUIRE(Player != nullptr);
    const world::EntityId Camera = World.FindEntityByName("PlayerCamera");
    REQUIRE(Camera.IsValid());
    const world::EntityId Joined = World.Resolve(Player->Controlled);
    REQUIRE(Joined.IsValid());
    CHECK(World.Resolve(World.TryGet<gameplay::ThirdPersonCameraComponent>(Camera)->Target) == Joined);
    const core::WorldPosition64 StartPosition = World.TryGet<world::TransformComponent>(Joined)->Position;
    REQUIRE(Engine.StepFrames(5) == 5u);

    // Below the course's kill height: the next ticks replace the character with a new one at the PlayerStart.
    World.SendRequest(
        physics::TeleportRequest{
            .Target = World.MakeRef(Joined),
            .Position = core::WorldPosition64{StartPosition.X, -30.0, StartPosition.Z},
        }
    );
    const u32 CameraSerial = World.TryGet<world::TransformComponent>(Camera)->TeleportSerial;
    REQUIRE(Engine.StepFrames(3) == 3u);

    CHECK_FALSE(World.IsAlive(Joined));
    const world::EntityId Respawned = World.Resolve(Player->Controlled);
    REQUIRE(Respawned.IsValid());
    CHECK(Respawned != Joined);
    CHECK(World.TryGet<world::TransformComponent>(Respawned)->Position.DistanceTo(StartPosition) < 0.5);
    // The player and its camera took the same new character, and the camera jumped to it.
    CHECK(World.Resolve(World.TryGet<gameplay::ThirdPersonCameraComponent>(Camera)->Target) == Respawned);
    CHECK(World.Resolve(World.TryGet<gameplay::ThirdPersonCameraRuntimeComponent>(Camera)->Followed) == Respawned);
    CHECK(World.TryGet<world::TransformComponent>(Camera)->TeleportSerial > CameraSerial);

    Engine.Shutdown();
    plana::core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE(
    "Third Person Sample: a character that falls on the only PlayerStart is replaced on that start in the same tick",
    "[third_person_sample][game_project][player]"
) {
    using namespace plana;
    const bool PreviousConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);

    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeSampleConfig(Module)));
    test::StepJoinTick(Engine);
    world::World& World = Engine.GetWorld();
    auto* const Player = World.TryGet<gameplay::PlayerComponent>(World.FindEntityByName("PlayerSlot0"));
    REQUIRE(Player != nullptr);
    const world::EntityId Joined = World.Resolve(Player->Controlled);
    REQUIRE(Joined.IsValid());
    REQUIRE(Engine.StepFrames(5) == 5u);
    const core::WorldPosition64 StandingPosition = World.TryGet<world::TransformComponent>(Joined)->Position;

    // The character counts as fallen where it stands, right on the scene's only start: the despawn system removes it
    // at the Input stage's sync point, so the respawn system of a later stage finds that start free.
    World.TryGet<games::third_person_sample::FallRespawnComponent>(Joined)->MinHeightM = 100.0;
    REQUIRE(Engine.StepFrames(1) == 1u);

    CHECK_FALSE(World.IsAlive(Joined));
    const world::EntityId Respawned = World.Resolve(Player->Controlled);
    REQUIRE(Respawned.IsValid());
    CHECK(World.TryGet<world::TransformComponent>(Respawned)->Position.DistanceTo(StandingPosition) < 0.5);
    CHECK(
        World.TryGet<games::third_person_sample::FallRespawnPendingComponent>(World.FindEntityByName("PlayerSlot0")) ==
        nullptr
    );

    Engine.Shutdown();
    plana::core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE(
    "Third Person Sample: in a scene without a PlayerStart the player controls nothing, and a fall with no start left "
    "gives no new character",
    "[third_person_sample][game_project][player]"
) {
    using namespace plana;
    const bool PreviousConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);

    {
        // A scene with no PlayerStart (a stage to watch, like a dance scene): it loads, and the joined player gets
        // no character and no assert.
        games::third_person_sample::ThirdPersonSampleModule Module;
        runtime::RuntimeConfig Config = MakeSampleConfig(Module);
        Config.InitialScenePath = PLANA_TEST_SCENE_DIR "/humanoid_showcase.scene.json";
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(Config));
        test::StepJoinTick(Engine);
        world::World& World = Engine.GetWorld();
        const auto* const Player = World.TryGet<gameplay::PlayerComponent>(World.FindEntityByName("PlayerSlot0"));
        REQUIRE(Player != nullptr);
        CHECK_FALSE(World.Resolve(Player->Controlled).IsValid());
        CHECK_FALSE(World.FindEntityByName("PlayerMannequin").IsValid());
        Engine.Shutdown();
    }

    // The sample scene with its start removed after the join: a fallen character is despawned and not replaced.
    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeSampleConfig(Module)));
    test::StepJoinTick(Engine);
    world::World& World = Engine.GetWorld();
    auto* const Player = World.TryGet<gameplay::PlayerComponent>(World.FindEntityByName("PlayerSlot0"));
    REQUIRE(Player != nullptr);
    const world::EntityId Joined = World.Resolve(Player->Controlled);
    REQUIRE(Joined.IsValid());
    std::vector<world::EntityId> Starts;
    World.Each<gameplay::PlayerStartComponent>(
        [&Starts](world::EntityId Start, const gameplay::PlayerStartComponent& /*Marker*/) {
            Starts.push_back(Start);
        }
    );
    REQUIRE_FALSE(Starts.empty());
    for (const world::EntityId Start : Starts) {
        REQUIRE(World.Despawn(Start));
    }
    World.TryGet<games::third_person_sample::FallRespawnComponent>(Joined)->MinHeightM = 100.0;
    REQUIRE(Engine.StepFrames(2) == 2u);

    CHECK_FALSE(World.IsAlive(Joined));
    CHECK_FALSE(World.Resolve(Player->Controlled).IsValid());
    CHECK(
        World.TryGet<games::third_person_sample::FallRespawnPendingComponent>(World.FindEntityByName("PlayerSlot0")) ==
        nullptr
    );

    Engine.Shutdown();
    plana::core::Logger::SetConsoleEnabled(PreviousConsole);
}
