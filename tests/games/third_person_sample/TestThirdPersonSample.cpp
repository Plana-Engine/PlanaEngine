#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

#include "TestPaths.h"
#include "TestPlayerJoin.h"
#include "TestValueOf.h"
#include "ThirdPersonCourseState.h"
#include "ThirdPersonSampleSession.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/AnimationGraph.h"
#include "plana/anim/AnimatorRuntimeComponent.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/gameplay/CameraRig.h"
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

[[nodiscard]] plana::core::WorldPosition64 BonePosition(
    const plana::test::ThirdPersonSampleSession& Session,
    plana::asset::HumanoidBoneId Bone
) {
    const std::optional<plana::core::WorldPosition64> Position = Session.BoneWorldPosition(Bone);
    REQUIRE(Position.has_value());
    return Position.value_or(plana::core::WorldPosition64{});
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
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");

    const auto Call = [&Dispatcher](const char* Method, const plana::core::Json& Params) {
        return Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", Method},
            {"params", Params},
        });
    };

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

    const world::EntityId Player = Engine.GetWorld().FindEntityByName("PlayerMannequin");
    const auto* PlayerPrefab = Engine.GetWorld().TryGet<world::PrefabComponent>(Player);
    REQUIRE(PlayerPrefab != nullptr);
    CHECK(PlayerPrefab->Path == games::third_person_sample::prefabs::PlayerMannequin());
    CHECK(Engine.GetWorld().TryGet<physics::CharacterControllerComponent>(Player) != nullptr);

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
    CHECK(test::ValueOf(Runner["position"][2].AsF64()) < -4.0);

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

    const world::EntityId Player = World.FindEntityByName("PlayerMannequin");
    REQUIRE(Player.IsValid());
    const world::EntityId Rival = World.Spawn("RivalRunner");
    World.AddOrReplace<world::TransformComponent>(
        Rival,
        world::TransformComponent{.Position = plana::core::WorldPosition64{-2.0, 0.0, 0.0}}
    );
    World.AddOrReplace<physics::CharacterControllerComponent>(Rival);
    World.AddOrReplace<games::third_person_sample::CourseRunnerComponent>(Rival);
    REQUIRE(Engine.StepFrames(5) == 5);

    const auto MovePlayer = [&World, Player](const plana::core::WorldPosition64& Position) {
        World.SendRequest(physics::TeleportRequest{.Target = World.MakeRef(Player), .Position = Position});
    };

    MovePlayer(plana::core::WorldPosition64{0.0, 2.45, -12.0});
    REQUIRE(Engine.StepFrames(5) == 5);

    const auto* PlayerRunner = World.TryGet<games::third_person_sample::CourseRunnerComponent>(Player);
    const auto* RivalRunner = World.TryGet<games::third_person_sample::CourseRunnerComponent>(Rival);
    REQUIRE(PlayerRunner != nullptr);
    REQUIRE(RivalRunner != nullptr);
    CHECK(PlayerRunner->Finished);
    CHECK(PlayerRunner->FinishedGoal.Id == World.GetUuid(World.FindEntityByName("CourseGoal")));
    CHECK_FALSE(RivalRunner->Finished);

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
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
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
        return World.Get<anim::LocomotionInputRuntimeComponent>(Player).Posture;
    };
    const auto PlayerPosition = [&] {
        return World.Get<world::TransformComponent>(Player).Position;
    };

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

    PlacePlayer(plana::core::WorldPosition64{-7.0, 0.62, -10.35});
    const f64 StandingZ = PlayerPosition().Z;
    Step(120, 0.0f);
    CHECK(PlayerPosition().Y > 0.3);
    CHECK(std::abs(PlayerPosition().Z - StandingZ) < 0.005);

    PlacePlayer(plana::core::WorldPosition64{0.0, 0.0, -3.0});
    const auto& Controller = World.Get<physics::CharacterControllerComponent>(Player);
    const f64 TickSec = std::as_const(World).TryGetResource<world::FixedTime>()->DeltaSec;
    Step(
        static_cast<plana::i32>(std::ceil(Controller.WalkSpeedMps / Controller.GroundAccelerationMps2 / TickSec)) + 4,
        1.0f
    );
    CHECK(World.Get<anim::LocomotionInputRuntimeComponent>(Player).LocomotionSpeedMps > 1.0f);
    f32 HighestFootM = 0.0f;
    for (plana::i32 WallTick = 0; WallTick < 90; ++WallTick) {
        Step(1, 1.0f);
        const auto* Placement = World.TryGet<anim::FootPlacementRuntimeComponent>(Player);
        HighestFootM = std::max({HighestFootM, Placement->LeftFootTargetModelM.y, Placement->RightFootTargetModelM.y});
    }
    CHECK(HighestFootM < 0.1f);
    CHECK(World.Get<anim::LocomotionInputRuntimeComponent>(Player).LocomotionSpeedMps < 0.05f);

    PlacePlayer(plana::core::WorldPosition64{0.0, 2.4, -13.0});
    plana::i32 Tick = 0;
    for (; Tick < 180 && PlayerState() != anim::LocomotionAnimationState::Jumping; ++Tick) {
        Step(1, 1.0f);
    }
    REQUIRE(Tick < 180);
    CHECK(PlayerPosition().Y > 2.1);
    Step(1, 1.0f);
    const std::shared_ptr<const anim::AnimationGraph> Graph =
        Engine.GetAnimationEngine().GetAnimationGraphs().GetOrLoad(
            World.Get<anim::AnimationGraphPlayerComponent>(Player).Graph.GetPath()
        );
    REQUIRE(Graph != nullptr);
    const f32 FallStartSec = Graph->StateClips.at("Jumping"_id).FallStartSec;
    REQUIRE(FallStartSec > 0.0f);
    CHECK(World.Get<anim::AnimatorRuntimeComponent>(Player).StateLocalTimeSec >= FallStartSec);

    Engine.Shutdown();
    plana::core::Logger::SetConsoleEnabled(PreviousConsole);
}

TEST_CASE(
    "Third Person Sample: a character asked to face sideways walks on with its strafing clip",
    "[third_person_sample][game_project][anim]"
) {
    using namespace plana;
    const bool PreviousConsole = plana::core::Logger::IsConsoleEnabled();
    plana::core::Logger::SetConsoleEnabled(false);

    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeSampleConfig(Module)));
    test::StepJoinTick(Engine);
    world::World& World = Engine.GetWorld();
    const world::EntityId Character = World.FindEntityByName("PlayerMannequin");
    REQUIRE(Character.IsValid());
    // The rig's player input would write MoveInput again every tick.
    World.Get<gameplay::PlayerComponent>(World.FindEntityByName("PlayerSlot0")).Controlled = {};
    const std::shared_ptr<const anim::AnimationGraph> Graph =
        Engine.GetAnimationEngine().GetAnimationGraphs().GetOrLoad(
            World.Get<anim::AnimationGraphPlayerComponent>(Character).Graph.GetPath()
        );
    REQUIRE(Graph != nullptr);

    auto& MoveInput = World.Get<physics::CharacterMoveInputComponent>(Character);
    MoveInput.ReferenceYawRad = core::Radians{0.0f};
    MoveInput.MoveInput = core::Vec2{0.0f, 1.0f};
    MoveInput.MoveSpeedMps = 0.8f;
    const auto HeaviestClipVelocity = [&] {
        const std::vector<f32>& Weights = World.Get<anim::AnimatorRuntimeComponent>(Character).BlendWeights;
        REQUIRE(Weights.size() == Graph->LocomotionSamples2D.size());
        const auto Heaviest = std::ranges::max_element(Weights) - Weights.begin();
        return Graph->LocomotionSamples2D[static_cast<usize>(Heaviest)].VelocityLocal;
    };
    for (const f32 FacingDeg : {-90.0f, 90.0f}) {
        CAPTURE(FacingDeg);
        World.Get<physics::CharacterMoveInputComponent>(Character).FacingYawRad =
            core::Radians{glm::radians(FacingDeg)};
        REQUIRE(Engine.StepFrames(60) == 60u);
        CHECK(World.Get<physics::CharacterControllerRuntimeComponent>(Character).VelocityMps.z < -0.7f);
        CHECK(HeaviestClipVelocity().x * FacingDeg > 0.0f);  // Facing right (-yaw), the character walks to its left.
        CHECK_FALSE(World.Get<anim::AnimatorRuntimeComponent>(Character).TurnAround.Active);
    }
    // Reversing the walk while facing elsewhere walks backward instead of turning around.
    World.Get<physics::CharacterMoveInputComponent>(Character).FacingYawRad = core::Radians{0.0f};
    World.Get<physics::CharacterMoveInputComponent>(Character).MoveSpeedMps = 1.6f;
    REQUIRE(Engine.StepFrames(60) == 60u);
    World.Get<physics::CharacterMoveInputComponent>(Character).MoveInput = core::Vec2{0.0f, -1.0f};
    for (plana::i32 Tick = 0; Tick < 40; ++Tick) {
        REQUIRE(Engine.StepFrames(1) == 1u);
        CHECK_FALSE(World.Get<anim::AnimatorRuntimeComponent>(Character).TurnAround.Active);
    }
    CHECK(HeaviestClipVelocity().y > 0.0f);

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
    CHECK(gameplay::FindFollowedEntity(World, World.Get<gameplay::ThirdPersonCameraComponent>(Camera)) == Joined);
    const core::WorldPosition64 StartPosition = World.Get<world::TransformComponent>(Joined).Position;
    REQUIRE(Engine.StepFrames(5) == 5u);

    World.SendRequest(
        physics::TeleportRequest{
            .Target = World.MakeRef(Joined),
            .Position = core::WorldPosition64{StartPosition.X, -30.0, StartPosition.Z},
        }
    );
    const u32 CameraSerial = World.Get<world::TransformComponent>(Camera).TeleportSerial;
    REQUIRE(Engine.StepFrames(3) == 3u);

    CHECK_FALSE(World.IsAlive(Joined));
    const world::EntityId Respawned = World.Resolve(Player->Controlled);
    REQUIRE(Respawned.IsValid());
    CHECK(Respawned != Joined);
    CHECK(World.Get<world::TransformComponent>(Respawned).Position.DistanceTo(StartPosition) < 0.5);
    CHECK(gameplay::FindFollowedEntity(World, World.Get<gameplay::ThirdPersonCameraComponent>(Camera)) == Respawned);
    CHECK(World.Resolve(World.Get<gameplay::ThirdPersonCameraRuntimeComponent>(Camera).Followed) == Respawned);
    CHECK(World.Get<world::TransformComponent>(Camera).TeleportSerial > CameraSerial);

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
    const core::WorldPosition64 StandingPosition = World.Get<world::TransformComponent>(Joined).Position;

    World.Get<games::third_person_sample::FallRespawnComponent>(Joined).MinHeightM = 100.0;
    REQUIRE(Engine.StepFrames(1) == 1u);

    CHECK_FALSE(World.IsAlive(Joined));
    const world::EntityId Respawned = World.Resolve(Player->Controlled);
    REQUIRE(Respawned.IsValid());
    CHECK(World.Get<world::TransformComponent>(Respawned).Position.DistanceTo(StandingPosition) < 0.5);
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
        REQUIRE(World.IsAlive(Start));
        World.Despawn(Start);
    }
    World.Get<games::third_person_sample::FallRespawnComponent>(Joined).MinHeightM = 100.0;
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

TEST_CASE(
    "Third Person Sample: planted feet hold while the character walks sideways or backward at walking speed",
    "[third_person_sample][game_project][anim]"
) {
    using namespace plana;
    test::ThirdPersonSampleSession Session(false);
    REQUIRE(Session.Player.IsValid());
    Session.PlacePlayer(core::WorldPosition64{20.0, 0.05, 10.0}, 0.0f);
    Session.SetCamera(0.0f, 15.0f);
    Session.Step(60);
    Session.Engine.GetWorld().Get<physics::CharacterMoveInputComponent>(Session.Player).FacingYawRad =
        core::Radians{0.0f};
    constexpr f64 PlantedBallM = 0.045;
    for (const core::Vec2 Stick : {core::Vec2{1.0f, 0.0f}, core::Vec2{0.0f, -1.0f}, core::Vec2{-1.0f, 0.0f}}) {
        CAPTURE(Stick.x, Stick.y);
        Session.StepWithStick(30, Stick, false);
        std::array<std::optional<core::WorldPosition64>, 2> Previous;
        f64 SlideM = 0.0;
        plana::i32 PlantedTicks = 0;
        for (plana::i32 Tick = 0; Tick < 90; ++Tick) {
            Session.StepWithStick(1, Stick, false);
            for (const usize Side : {usize{0}, usize{1}}) {
                const core::WorldPosition64 Ball = BonePosition(
                    Session,
                    Side == 0 ? asset::HumanoidBoneId::LeftToes : asset::HumanoidBoneId::RightToes
                );
                const bool Planted = Ball.Y < PlantedBallM;
                if (const auto& Last = Previous[Side]; Planted && Last.has_value()) {
                    SlideM += std::hypot(Ball.X - Last->X, Ball.Z - Last->Z);
                    ++PlantedTicks;
                }
                Previous[Side] = Planted ? std::optional{Ball} : std::nullopt;
            }
        }
        REQUIRE(PlantedTicks > 30);
        CHECK(SlideM * 60.0 / PlantedTicks < 0.1);  // m/s
    }
}

TEST_CASE(
    "Third Person Sample: a standing character steps around to its facing, and only twists for a small look",
    "[third_person_sample][game_project][anim]"
) {
    using namespace plana;
    test::ThirdPersonSampleSession Session(false);
    REQUIRE(Session.Player.IsValid());
    Session.PlacePlayer(core::WorldPosition64{20.0, 0.05, 10.0}, 0.0f);
    Session.Step(90);
    world::World& World = Session.Engine.GetWorld();
    const auto Face = [&](f32 YawDeg) {
        World.Get<physics::CharacterMoveInputComponent>(Session.Player).FacingYawRad =
            core::Radians{glm::radians(YawDeg)};
    };
    const auto SideYawDeg = [&](asset::HumanoidBoneId Left, asset::HumanoidBoneId Right) {
        const core::WorldPosition64 L = BonePosition(Session, Left);
        const core::WorldPosition64 R = BonePosition(Session, Right);
        return static_cast<f32>(glm::degrees(std::atan2(-(R.Z - L.Z), R.X - L.X)));
    };
    const auto HipsYawDeg = [&] {
        return SideYawDeg(asset::HumanoidBoneId::LeftUpperLeg, asset::HumanoidBoneId::RightUpperLeg);
    };
    const auto ShouldersYawDeg = [&] {
        return SideYawDeg(asset::HumanoidBoneId::LeftUpperArm, asset::HumanoidBoneId::RightUpperArm);
    };
    Face(0.0f);
    Session.Step(30);
    const f32 HipsBeforeDeg = HipsYawDeg();
    const f32 ShouldersBeforeDeg = ShouldersYawDeg();
    const core::WorldPosition64 ToesBefore = BonePosition(Session, asset::HumanoidBoneId::LeftToes);

    Face(30.0f);
    for (plana::i32 Tick = 0; Tick < 60; ++Tick) {
        Session.Step(1);
        CHECK_FALSE(World.Get<anim::AnimatorRuntimeComponent>(Session.Player).TurnAround.Active);
    }
    const core::WorldPosition64 ToesAfter = BonePosition(Session, asset::HumanoidBoneId::LeftToes);
    CHECK(std::hypot(ToesAfter.X - ToesBefore.X, ToesAfter.Z - ToesBefore.Z) < 0.02);
    CHECK(std::abs(HipsYawDeg() - HipsBeforeDeg) < 5.0f);
    CHECK(std::abs(ShouldersYawDeg() - ShouldersBeforeDeg - 30.0f) < 8.0f);

    struct AskedTurn {
        f32 YawDeg;
        plana::i32 MostSteps;
    };
    for (const auto& [YawDeg, MostSteps] :
         {AskedTurn{.YawDeg = 90.0f, .MostSteps = 2},
          AskedTurn{.YawDeg = -90.0f, .MostSteps = 3},
          AskedTurn{.YawDeg = 0.0f, .MostSteps = 2}}) {
        CAPTURE(YawDeg);
        Face(YawDeg);
        std::array<f64, 2> HighestM{};
        std::array<plana::i32, 2> Steps{};
        std::array<bool, 2> Raised{};
        bool Turned = false;
        for (plana::i32 Tick = 0; Tick < 120; ++Tick) {
            Session.Step(1);
            Turned = Turned || World.Get<anim::AnimatorRuntimeComponent>(Session.Player).TurnAround.Active;
            HighestM[0] = std::max(HighestM[0], BonePosition(Session, asset::HumanoidBoneId::LeftFoot).Y);
            HighestM[1] = std::max(HighestM[1], BonePosition(Session, asset::HumanoidBoneId::RightFoot).Y);
            for (const usize Side : {usize{0}, usize{1}}) {
                const f64 ToesM = BonePosition(
                                      Session,
                                      Side == 0 ? asset::HumanoidBoneId::LeftToes : asset::HumanoidBoneId::RightToes
                )
                                      .Y;
                const bool Up = ToesM > (Raised[Side] ? 0.035 : 0.045);
                Steps[Side] += Up && !Raised[Side] ? 1 : 0;
                Raised[Side] = Up;
            }
        }
        CHECK(Turned);
        CHECK(std::min(HighestM[0], HighestM[1]) > 0.1);
        CHECK(Steps[0] + Steps[1] <= MostSteps);  // No shuffling after the turn.
        CHECK_FALSE(World.Get<anim::AnimatorRuntimeComponent>(Session.Player).TurnAround.Active);
        CHECK(std::abs(HipsYawDeg() - HipsBeforeDeg - YawDeg) < 8.0f);
        CHECK(std::abs(ShouldersYawDeg() - ShouldersBeforeDeg - YawDeg) < 8.0f);
    }
}

TEST_CASE(
    "Third Person Sample: running sideways, the hips turn with the run, the shoulders stay near the aim, the legs stay "
    "human",
    "[third_person_sample][game_project][anim]"
) {
    using namespace plana;
    test::ThirdPersonSampleSession Session(false);
    REQUIRE(Session.Player.IsValid());
    Session.PlacePlayer(core::WorldPosition64{20.0, 0.05, 10.0}, 0.0f);
    Session.SetCamera(0.0f, 15.0f);
    Session.Step(60);
    world::World& World = Session.Engine.GetWorld();
    World.Get<physics::CharacterMoveInputComponent>(Session.Player).FacingYawRad = core::Radians{0.0f};
    const auto MeanYawDeg = [&](asset::HumanoidBoneId Left, asset::HumanoidBoneId Right, core::Vec2 Stick) {
        constexpr plana::i32 Ticks = 84;
        f64 SumDeg = 0.0;
        for (plana::i32 Tick = 0; Tick < Ticks; ++Tick) {
            Session.StepWithStick(1, Stick, true);
            const core::WorldPosition64 L = BonePosition(Session, Left);
            const core::WorldPosition64 R = BonePosition(Session, Right);
            SumDeg += glm::degrees(std::atan2(-(R.Z - L.Z), R.X - L.X));
        }
        return SumDeg / Ticks;
    };
    for (const f32 Side : {1.0f, -1.0f}) {
        CAPTURE(Side);
        const core::Vec2 Stick{Side, 0.0f};
        Session.PlacePlayer(core::WorldPosition64{20.0, 0.05, 10.0}, 0.0f);
        Session.StepWithStick(60, Stick, true);
        const f64 HipsDeg =
            MeanYawDeg(asset::HumanoidBoneId::LeftUpperLeg, asset::HumanoidBoneId::RightUpperLeg, Stick);
        const f64 ShouldersDeg =
            MeanYawDeg(asset::HumanoidBoneId::LeftUpperArm, asset::HumanoidBoneId::RightUpperArm, Stick);
        CHECK(HipsDeg * -Side > 45.0);  // Right is a negative yaw.
        CHECK(std::abs(ShouldersDeg) < 30.0);
        for (plana::i32 Tick = 0; Tick < 84; ++Tick) {
            Session.StepWithStick(1, Stick, true);
            const core::WorldPosition64 LeftHip = BonePosition(Session, asset::HumanoidBoneId::LeftUpperLeg);
            const core::WorldPosition64 RightHip = BonePosition(Session, asset::HumanoidBoneId::RightUpperLeg);
            const core::WorldPosition64 LeftAnkle = BonePosition(Session, asset::HumanoidBoneId::LeftFoot);
            const core::WorldPosition64 RightAnkle = BonePosition(Session, asset::HumanoidBoneId::RightFoot);
            const core::DVec2 HipsRight = glm::normalize(core::DVec2{RightHip.X - LeftHip.X, RightHip.Z - LeftHip.Z});
            const f64 ApartM = glm::dot(core::DVec2{RightAnkle.X - LeftAnkle.X, RightAnkle.Z - LeftAnkle.Z}, HipsRight);
            CHECK(ApartM > -0.1);
            const core::DVec3 HipsForward{HipsRight.y, 0.0, -HipsRight.x};
            for (const auto& [Hip, Knee, Ankle] :
                 {std::tuple{LeftHip, asset::HumanoidBoneId::LeftLowerLeg, LeftAnkle},
                  std::tuple{RightHip, asset::HumanoidBoneId::RightLowerLeg, RightAnkle}}) {
                const core::DVec3 Leg = glm::normalize(Ankle.OffsetFrom(Hip));
                const core::DVec3 ToKnee = BonePosition(Session, Knee).OffsetFrom(Hip);
                const core::DVec3 Bend = ToKnee - Leg * glm::dot(ToKnee, Leg);
                const core::DVec3 Expected = HipsForward - Leg * glm::dot(HipsForward, Leg);
                if (glm::length(Bend) > 0.03) {
                    CHECK(glm::dot(glm::normalize(Bend), glm::normalize(Expected)) > 0.8);
                }
            }
        }
    }
}
