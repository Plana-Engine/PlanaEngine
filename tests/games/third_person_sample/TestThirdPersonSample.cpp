#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <utility>
#include <vector>

#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationRuntimeComponent.h"
#include "plana/anim/AnimationSystem.h"
#include "plana/core/Log.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

[[nodiscard]] std::filesystem::path GetContentDirectory() {
#if defined(PLANA_TEST_CONTENT_DIR)
    return {PLANA_TEST_CONTENT_DIR};
#else
    return std::filesystem::current_path() / "content";
#endif
}

// Holds "forward" and presses jump on every other tick, so a fresh press is always inside the jump buffer when the
// character lands (a held button is only one press).
[[nodiscard]] nlohmann::json BuildForwardHopInputs(plana::i32 Ticks) {
    nlohmann::json Inputs = nlohmann::json::array();
    for (plana::i32 Tick = 0; Tick < Ticks; ++Tick) {
        nlohmann::json Frame = {{"move_axis", {0.0f, 1.0f}}};
        if (Tick % 2 == 0) {
            Frame["actions"] = {"jump"};
        }
        Inputs.push_back(std::move(Frame));
    }
    return Inputs;
}

[[nodiscard]] plana::runtime::RuntimeConfig MakeSampleConfig(plana::gameplay::IGameModule& Module) {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-third-person-sample";
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath = "game://scenes/third_person_sample.scene.json";
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;
    Config.GameModule = &Module;
    return Config;
}

}  // namespace

TEST_CASE("Third Person Sample: an agent hops up the riser course to the goal", "[game_project][third_person_sample]") {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeSampleConfig(Module)));
    agent::AgentDispatcher Dispatcher(Engine);

    const auto Call = [&Dispatcher](const char* Method, nlohmann::json Params) {
        return Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", Method},
            {"params", std::move(Params)},
        });
    };

    // Before playing: the player stands at the start and has not finished.
    const nlohmann::json Start = Call("subsystem.inspect", {{"subsystem", "game"}});
    REQUIRE(Start.contains("result"));
    CHECK(Start["result"]["active"] == "ThirdPersonSample");
    const nlohmann::json& StartState = Start["result"]["state"];
    REQUIRE(StartState["runners"].size() == 1u);
    CHECK(StartState["runners"][0]["name"] == "PlayerMannequin");
    CHECK(StartState["runners"][0]["player_controlled"] == true);
    CHECK(StartState["runners"][0]["finished"] == false);
    CHECK(StartState["runners"][0]["finished_sim_tick"].is_null());
    REQUIRE(StartState["goals"].size() == 1u);
    CHECK(StartState["goals"][0] == "CourseGoal");

    // Settle on the ground, then walk forward (+Z) while jumping up four 0.6 m risers.
    const nlohmann::json Settle = Call("sim.step", {{"frames", 30}});
    REQUIRE(Settle.contains("result"));

    constexpr plana::i32 HopTicks = 900;  // 15 s at the 1.6 m/s walk
    const nlohmann::json Hop = Call(
        "sim.step",
        {
            {"frames", HopTicks},
            {"inputs", BuildForwardHopInputs(HopTicks)},
            {"observe", {{"game", true}}},
        }
    );
    REQUIRE(Hop.contains("result"));
    const nlohmann::json& Game = Hop["result"]["observe"]["game"]["state"];
    INFO("game state after hopping: " << Game.dump());
    REQUIRE(Game["runners"].size() == 1u);
    const nlohmann::json& Runner = Game["runners"][0];
    CHECK(Runner["finished"] == true);
    CHECK(Runner["finished_goal"] == "CourseGoal");
    CHECK(Runner["finished_sim_tick"].is_number_unsigned());
    // Moving forward with the yaw-0 camera means +Z; the player ended past the first riser.
    CHECK(Runner["position"][2].get<double>() > 4.0);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE("Third Person Sample: each runner keeps its own course result", "[game_project][third_person_sample]") {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeSampleConfig(Module)));
    world::World& World = Engine.GetWorld();

    // A second runner (not player-controlled) waits at the start next to the player.
    const world::EntityId Player = World.FindEntityByName("PlayerMannequin");
    REQUIRE(Player.IsValid());
    const world::EntityId Rival = World.CreateEntity("RivalRunner");
    World.AddOrReplace<world::TransformComponent>(Rival).Position = core::WorldPosition64{2.0, 0.0, 0.0};
    World.AddOrReplace<physics::CharacterControllerComponent>(Rival).PlayerControlled = false;
    World.AddOrReplace<games::third_person_sample::CourseRunnerComponent>(Rival);
    REQUIRE(Engine.StepFrames(5) == 5);

    // Moves the player like game code does: the Transform and the physics character together (a Transform left
    // behind would read as an ECS teleport back on the next physics sync).
    const auto MovePlayer = [&World, &Engine, Player](const core::WorldPosition64& Position) {
        const core::Quat Upright{1.0f, 0.0f, 0.0f, 0.0f};
        auto* Transform = World.TryGet<world::TransformComponent>(Player);
        REQUIRE(Transform != nullptr);
        Transform->Position = Position;
        Transform->Rotation = Upright;
        Engine.GetPhysics().TeleportCharacter(Player, Position, Upright);
    };

    // Put only the player on the goal platform (top 2.4 m, centered at z = 12 m).
    MovePlayer(core::WorldPosition64{0.0, 2.45, 12.0});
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
    MovePlayer(core::WorldPosition64{0.0, 0.0, 0.0});
    REQUIRE(Engine.StepFrames(5) == 5);
    CHECK(PlayerRunner->Finished);
    CHECK(PlayerRunner->FinishedSimTick == FinishedTick);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE(
    "Third Person Sample: stairs are walked smoothly and a ledge is a fall at once",
    "[game_project][third_person_sample][anim]"
) {
    using namespace plana;

    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeSampleConfig(Module)));
    agent::AgentDispatcher Dispatcher(Engine);
    world::World& World = Engine.GetWorld();
    const world::EntityId Player = World.FindEntityByName("PlayerMannequin");
    REQUIRE(Player.IsValid());

    const auto Step = [&Dispatcher](
                          plana::i32 Frames,
                          f32 Forward,
                          const nlohmann::json& Actions = nlohmann::json::array()
                      ) {
        const nlohmann::json Result = Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", "sim.step"},
            {"params",
             {{"frames", Frames},
              {"inputs",
               nlohmann::json::array({{{"move_axis", {0.0f, Forward}}, {"actions", Actions}, {"repeat", Frames}}})}}},
        });
        REQUIRE(Result.contains("result"));
    };
    const auto PlacePlayer = [&](const core::WorldPosition64& Position) {
        const core::Quat Upright{1.0f, 0.0f, 0.0f, 0.0f};
        auto* Transform = World.TryGet<world::TransformComponent>(Player);
        REQUIRE(Transform != nullptr);
        Transform->Position = Position;
        Engine.GetPhysics().TeleportCharacter(Player, Position, Upright);
        Step(60, 0.0f);
    };
    const auto PlayerState = [&] {
        return World.TryGet<anim::AnimatorComponent>(Player)->LocomotionState;
    };
    const auto PlayerPosition = [&] {
        return World.TryGet<world::TransformComponent>(Player)->Position;
    };

    // Up the stairs: the feet rise before they reach the edge of the next tread.
    const auto DeepestToeM = [&](const nlohmann::json& Actions) {
        PlacePlayer(core::WorldPosition64{7.0, 0.0, 1.5});
        f64 DeepestM = 0.0;
        for (plana::i32 Tick = 0; Tick < 400 && PlayerPosition().Z < 6.0; ++Tick) {
            Step(1, 1.0f, Actions);
            const asset::HumanoidAvatarData* Avatar = Engine.GetAnimation().FindEntityAvatar(Player);
            const auto Model = Engine.GetAnimation().FindModelSpaceMatrices(Player);
            for (const asset::HumanoidBoneId Bone :
                 {asset::HumanoidBoneId::LeftToes, asset::HumanoidBoneId::RightToes}) {
                const core::Vec3 Ball{Model[static_cast<usize>(Avatar->FindJointIndex(Bone))][3]};
                const f64 ToeZ = PlayerPosition().Z + static_cast<f64>(Ball.z);
                // Six treads of 0.2 m by 0.45 m from z = 3.
                const f64 TreadM = std::clamp(std::floor((ToeZ - 3.0) / 0.45) + 1.0, 0.0, 6.0) * 0.2;
                DeepestM = std::max(DeepestM, TreadM - PlayerPosition().Y - static_cast<f64>(Ball.y));
            }
        }
        CHECK(PlayerPosition().Y > 1.1);
        return DeepestM;
    };
    const f64 WalkingM = DeepestToeM(nlohmann::json::array());
    const f64 CrouchedM = DeepestToeM({"crouch"});
    const f64 SprintingM = DeepestToeM({"sprint"});
    CAPTURE(WalkingM, CrouchedM, SprintingM);
    CHECK(std::max({WalkingM, CrouchedM, SprintingM}) < 0.04);

    // Down the stairs: every tick looks like walking, and the hips never jerk from tread to tread.
    PlacePlayer(core::WorldPosition64{7.0, 1.2, 8.0});
    const f64 TopM = PlayerPosition().Y;
    REQUIRE(TopM > 1.0);
    std::vector<f64> HipsM;
    plana::i32 AirborneTicks = 0;
    for (plana::i32 Tick = 0; Tick < 330; ++Tick) {
        Step(1, -1.0f);
        AirborneTicks += PlayerState() == anim::LocomotionAnimationState::Grounded ? 0 : 1;
        const asset::HumanoidAvatarData* Avatar = Engine.GetAnimation().FindEntityAvatar(Player);
        REQUIRE(Avatar != nullptr);
        const i32 Hips = Avatar->FindJointIndex(asset::HumanoidBoneId::Hips);
        const auto Model = Engine.GetAnimation().FindModelSpaceMatrices(Player);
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
    PlacePlayer(core::WorldPosition64{7.0, 0.62, 10.35});
    const f64 StandingZ = PlayerPosition().Z;
    Step(120, 0.0f);
    CHECK(PlayerPosition().Y > 0.3);
    CHECK(std::abs(PlayerPosition().Z - StandingZ) < 0.005);

    // Pushing against a wall the legs stand still, and no foot climbs a wall too high to step on.
    PlacePlayer(core::WorldPosition64{0.0, 0.0, 3.0});
    Step(10, 1.0f);
    CHECK(World.TryGet<anim::AnimatorComponent>(Player)->LocomotionSpeedMps > 1.0f);
    f32 HighestFootM = 0.0f;
    for (plana::i32 WallTick = 0; WallTick < 90; ++WallTick) {
        Step(1, 1.0f);
        const auto* Placement = World.TryGet<anim::FootPlacementComponent>(Player);
        HighestFootM = std::max({HighestFootM, Placement->LeftFootTargetModel.y, Placement->RightFootTargetModel.y});
    }
    CHECK(HighestFootM < 0.1f);
    CHECK(World.TryGet<anim::AnimatorComponent>(Player)->LocomotionSpeedMps < 0.05f);

    // Off the 2.4 m goal platform: no walking on air, and the legs skip the take-off of a jump.
    PlacePlayer(core::WorldPosition64{0.0, 2.4, 13.0});
    plana::i32 Tick = 0;
    for (; Tick < 180 && PlayerState() != anim::LocomotionAnimationState::Jumping; ++Tick) {
        Step(1, 1.0f);
    }
    REQUIRE(Tick < 180);
    CHECK(PlayerPosition().Y > 2.1);
    Step(1, 1.0f);
    CHECK(World.TryGet<anim::AnimationRuntimeComponent>(Player)->StateLocalTimeSec >= 0.5f);

    Engine.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
