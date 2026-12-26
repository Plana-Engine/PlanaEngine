#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <filesystem>
#include <sstream>
#include <string>
#include <utility>
#include <vector>

#include "AnimationWriteKey.h"
#include "PlayerInputGameModule.h"
#include "TestAgentTools.h"
#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "TestSystem.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/SkinnedMeshRuntimeComponent.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/gameplay/Player.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace {

[[nodiscard]] plana::runtime::RuntimeConfig MakeShowcaseConfig() {
    plana::runtime::RuntimeConfig Config = plana::test::MakeHeadlessConfig("plana-sim-step-test");
    Config.InitialScenePath = "game://scenes/humanoid_showcase.scene.json";
    Config.WorkerThreads = 2;
    return Config;
}

struct SimFingerprint {
    std::vector<plana::f64> Values;
    std::vector<std::string> Labels;

    void Add(const std::string& Label, plana::f64 Value) {
        Values.push_back(Value);
        Labels.push_back(Label);
    }
};

[[nodiscard]] std::string EntityLabel(plana::world::World& TargetWorld, plana::world::EntityId Entity) {
    const plana::world::NameComponent* Name = TargetWorld.TryGet<plana::world::NameComponent>(Entity);
    return (Name != nullptr && !Name->Name.empty()) ? Name->Name : std::to_string(Entity.Index);
}

[[nodiscard]] std::string JointLabel(const plana::asset::HumanoidAvatarData* Avatar, plana::usize Joint) {
    if (Avatar != nullptr) {
        const plana::asset::HumanoidBoneId Bone = Avatar->FindBoneByJointIndex(static_cast<plana::u32>(Joint));
        if (Bone != plana::asset::HumanoidBoneId::Invalid) {
            return std::string(plana::core::EnumName(Bone));
        }
        for (const plana::asset::SpringBoneSpringDescription& Spring : Avatar->SpringBones.Springs) {
            for (const plana::asset::SpringBoneJointDescription& SpringJoint : Spring.Joints) {
                if (std::cmp_equal(SpringJoint.JointIndex, Joint)) {
                    return "spring:" + SpringJoint.JointName;
                }
            }
        }
    }
    return std::to_string(Joint);
}

[[nodiscard]] SimFingerprint Capture(plana::runtime::Runtime& Engine) {
    plana::world::World& TargetWorld = Engine.GetWorld();
    SimFingerprint Out;
    TargetWorld.Each<plana::world::TransformComponent>([&](plana::world::EntityId Entity,
                                                           const plana::world::TransformComponent& Transform) {
        const std::string Prefix = EntityLabel(TargetWorld, Entity) + ".Transform.";
        Out.Add(Prefix + "Position.X", Transform.Position.X);
        Out.Add(Prefix + "Position.Y", Transform.Position.Y);
        Out.Add(Prefix + "Position.Z", Transform.Position.Z);
        Out.Add(Prefix + "Rotation.W", Transform.Rotation.w);
        Out.Add(Prefix + "Rotation.X", Transform.Rotation.x);
        Out.Add(Prefix + "Rotation.Y", Transform.Rotation.y);
        Out.Add(Prefix + "Rotation.Z", Transform.Rotation.z);
    });
    TargetWorld.Each<plana::anim::SkinnedMeshRuntimeComponent>(
        [&](plana::world::EntityId Entity, const plana::anim::SkinnedMeshRuntimeComponent& AnimationState) {
            const plana::asset::HumanoidAvatarData* Avatar = plana::anim::FindEntityAvatar(Engine.GetWorld(), Entity);
            const std::string Prefix = EntityLabel(TargetWorld, Entity) + ".SkinnedMeshRuntime.";
            for (plana::usize Joint = 0; Joint < AnimationState.LocalPoses.size(); ++Joint) {
                const plana::core::Quat& Rotation = AnimationState.LocalPoses[Joint].Rotation;
                const std::string Label = Prefix + "LocalPoses[" + JointLabel(Avatar, Joint) + "].Rotation.";
                Out.Add(Label + "W", Rotation.w);
                Out.Add(Label + "X", Rotation.x);
                Out.Add(Label + "Y", Rotation.y);
                Out.Add(Label + "Z", Rotation.z);
            }
            for (plana::usize Joint = 0; Joint < AnimationState.ModelSpaceMatrices.size(); ++Joint) {
                const plana::core::Mat4& Matrix = AnimationState.ModelSpaceMatrices[Joint];
                const std::string Label = Prefix + "ModelSpaceMatrices[" + JointLabel(Avatar, Joint) + "][";
                for (plana::i32 Column = 0; Column < 4; ++Column) {
                    for (plana::i32 Row = 0; Row < 4; ++Row) {
                        Out.Add(
                            Label + std::to_string(Column) + "][" + std::to_string(Row) + "]",
                            static_cast<plana::f64>(Matrix[Column][Row])
                        );
                    }
                }
            }
        }
    );
    return Out;
}

[[nodiscard]] std::string DescribeDiff(const SimFingerprint& Expected, const SimFingerprint& Actual) {
    if (Expected.Labels != Actual.Labels) {
        return "Entity/field layout differs (" + std::to_string(Expected.Labels.size()) + " vs " +
            std::to_string(Actual.Labels.size()) + " values)";
    }
    std::ostringstream Report;
    plana::usize Shown = 0;
    plana::usize Total = 0;
    std::string LastGroup;
    for (plana::usize Index = 0; Index < Expected.Values.size(); ++Index) {
        if (Expected.Values[Index] == Actual.Values[Index]) {
            continue;
        }
        ++Total;
        const std::string& Label = Expected.Labels[Index];
        std::string Group = Label.substr(0, Label.find_last_of(".["));
        if (Shown < 24 && Group != LastGroup) {
            Report << Label << ": " << Expected.Values[Index] << " -> " << Actual.Values[Index] << "\n";
            ++Shown;
            LastGroup = std::move(Group);
        }
    }
    if (Total == 0) {
        return {};
    }
    Report << Total << " differing values";
    return Report.str();
}

constexpr plana::u64 WarmupFrames = 4;
constexpr plana::u32 SteppedTicks = 60;

}  // namespace

TEST_CASE("RequestSimulationStep only queues ticks while paused", "[runtime][sim_step]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    REQUIRE(plana::test::StartPlayerInputGame(Engine, MakeShowcaseConfig()));
    REQUIRE(Engine.StepFrames(WarmupFrames) == WarmupFrames);

    Engine.RequestSimulationStep(1);
    CHECK(Engine.GetPendingSimulationSteps() == 0u);

    Engine.SetSimulationPaused(true);
    Engine.RequestSimulationStep(2);
    Engine.RequestSimulationStep(1);
    CHECK(Engine.GetPendingSimulationSteps() == 3u);
    REQUIRE(Engine.StepFrame());
    CHECK(Engine.GetPendingSimulationSteps() == 2u);

    Engine.SetSimulationPaused(false);
    CHECK(Engine.GetPendingSimulationSteps() == 0u);

    Engine.Shutdown();
}

TEST_CASE("Paused single steps reproduce continuous play exactly", "[runtime][sim_step][determinism]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    SimFingerprint Continuous;
    {
        runtime::Runtime Engine;
        REQUIRE(plana::test::StartPlayerInputGame(Engine, MakeShowcaseConfig()));
        REQUIRE(Engine.StepFrames(WarmupFrames + SteppedTicks) == WarmupFrames + SteppedTicks);
        Continuous = Capture(Engine);
        Engine.Shutdown();
    }
    REQUIRE(!Continuous.Values.empty());

    SECTION("one requested step per frame") {
        runtime::Runtime Engine;
        REQUIRE(plana::test::StartPlayerInputGame(Engine, MakeShowcaseConfig()));
        REQUIRE(Engine.StepFrames(WarmupFrames) == WarmupFrames);
        Engine.SetSimulationPaused(true);
        for (u32 Tick = 0; Tick < SteppedTicks; ++Tick) {
            Engine.RequestSimulationStep(1);
            REQUIRE(Engine.StepFrame());
        }
        CHECK(Engine.GetPendingSimulationSteps() == 0u);
        CHECK(DescribeDiff(Continuous, Capture(Engine)) == "");
        Engine.Shutdown();
    }

    SECTION("paused frames between steps change nothing") {
        runtime::Runtime Engine;
        REQUIRE(plana::test::StartPlayerInputGame(Engine, MakeShowcaseConfig()));
        REQUIRE(Engine.StepFrames(WarmupFrames) == WarmupFrames);
        Engine.SetSimulationPaused(true);
        for (u32 Tick = 0; Tick < SteppedTicks; ++Tick) {
            Engine.RequestSimulationStep(1);
            REQUIRE(Engine.StepFrame());
            const SimFingerprint AfterStep = Capture(Engine);
            REQUIRE(Engine.StepFrames(2) == 2u);
            INFO("Paused frames after stepped tick " << Tick);
            REQUIRE(DescribeDiff(AfterStep, Capture(Engine)) == "");
        }
        CHECK(DescribeDiff(Continuous, Capture(Engine)) == "");
        Engine.Shutdown();
    }

    SECTION("dropping animation caches mid-run changes nothing") {
        runtime::Runtime Engine;
        REQUIRE(plana::test::StartPlayerInputGame(Engine, MakeShowcaseConfig()));
        REQUIRE(Engine.StepFrames(WarmupFrames) == WarmupFrames);
        for (u32 Tick = 0; Tick < SteppedTicks; ++Tick) {
            Engine.GetAnimationEngine().DropSharedCaches();
            anim::AnimationEngine::ForgetEntityCaches(
                anim::AnimationCacheWorld(Engine.GetWorld(), anim::AnimationWrite)
            );
            REQUIRE(Engine.StepFrame());
        }
        CHECK(DescribeDiff(Continuous, Capture(Engine)) == "");
        Engine.Shutdown();
    }
}

TEST_CASE("Agent sim_step advances ticks while the simulation is paused", "[runtime][sim_step][agent]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    SimFingerprint Continuous;
    {
        runtime::Runtime Engine;
        REQUIRE(plana::test::StartPlayerInputGame(Engine, MakeShowcaseConfig()));
        REQUIRE(Engine.StepFrames(WarmupFrames + SteppedTicks) == WarmupFrames + SteppedTicks);
        Continuous = Capture(Engine);
        Engine.Shutdown();
    }

    runtime::Runtime Engine;
    REQUIRE(plana::test::StartPlayerInputGame(Engine, MakeShowcaseConfig()));
    REQUIRE(Engine.StepFrames(WarmupFrames) == WarmupFrames);
    Engine.SetSimulationPaused(true);
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");

    core::Json Result;
    plana::i32 ErrorCode = 0;
    std::string Error;
    REQUIRE(
        plana::test::InvokeTool(Dispatcher, "sim_step", core::Json{{"frames", SteppedTicks}}, Result, ErrorCode, Error)
    );
    CHECK(Error.empty());
    CHECK(Result["simulation_paused"] == true);
    CHECK(Result["paused_ticks_stepped"] == SteppedTicks);
    CHECK(Result["frames_executed"] == SteppedTicks);
    CHECK(Engine.IsSimulationPaused());
    CHECK(Engine.GetPendingSimulationSteps() == 0u);
    CHECK(DescribeDiff(Continuous, Capture(Engine)) == "");

    Engine.Shutdown();
}

TEST_CASE(
    "Agent sim_step gives each input frame its own tick while paused, at any frame rate",
    "[runtime][sim_step][agent]"
) {
    using namespace plana;
    using core::Json;
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    const f64 FramesPerSec = GENERATE(30.0, 60.0, 120.0, 144.0);
    INFO(FramesPerSec << " frames per second");
    runtime::RuntimeConfig Config = plana::test::MakeHeadlessConfig("plana-sim-step-inputs");
    Config.DeterministicFrameDeltaSec = 1.0 / FramesPerSec;
    runtime::Runtime Engine;
    REQUIRE(plana::test::StartPlayerInputGame(Engine, Config));
    Engine.SetSimulationPaused(true);
    std::string WalkedTicks;
    const plana::test::ScopedTestSystem Watch(
        Engine,
        {.Name = "test.watch_walking",
         .Stage = world::SystemStage::Gameplay,
         .Run = [&](world::SystemContext& Context) {
             const world::World& World = *Context.TargetWorld;
             const auto* const Time = World.TryGetResource<world::FixedTime>();
             const auto* const Inputs = World.TryGetResource<gameplay::PlayerInputs>();
             if (Time != nullptr && Inputs != nullptr && !Time->IsPaused()) {
                 WalkedTicks += Inputs->Slots[0].MoveVector.y > 0.5f ? 'w' : '.';
             }
         }}
    );
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    const auto Step = [&](const Json& Params) {
        return Dispatcher.InvokeMethod("sim_step", Params);
    };
    const Json Walk{{"move_axis", {0.0, 1.0}}, {"repeat", 5}};

    const core::Result<Json> Stepped = Step({{"frames", 12}, {"inputs", Json::MakeArray({{{"repeat", 5}}, Walk})}});
    REQUIRE(Stepped.has_value());
    CHECK(WalkedTicks == ".....wwwww..");
    CHECK((*Stepped)["frames_executed"] == 12u);
    CHECK((*Stepped)["paused_ticks_stepped"] == 12u);
    Engine.Shutdown();
}

TEST_CASE(
    "Agent sim_step refuses more input frames than frames, and keeps none for later",
    "[runtime][sim_step][agent]"
) {
    using namespace plana;
    using core::Json;
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::RuntimeConfig Config = plana::test::MakeHeadlessConfig("plana-sim-step-too-many-inputs");
    runtime::Runtime Engine;
    REQUIRE(plana::test::StartPlayerInputGame(Engine, Config));
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    const Json Walk = Json::MakeArray({{{"move_axis", {0.0, 1.0}}, {"repeat", 60}}});

    const u64 FramesBefore = Engine.GetStats().FramesExecuted;
    for (const Json& Params : {Json{{"frames", 1}, {"inputs", Walk}}, Json{{"frames", 0}, {"inputs", Walk}}}) {
        const core::Result<Json> Refused = Dispatcher.InvokeMethod("sim_step", Params);
        REQUIRE_FALSE(Refused.has_value());
        CHECK(Refused.error().Message.contains("'inputs' hold 60 frames"));
    }
    CHECK(Engine.GetStats().FramesExecuted == FramesBefore);

    REQUIRE(Dispatcher.InvokeMethod("sim_step", {{"frames", 10}}).has_value());
    const auto* const Inputs = std::as_const(Engine.GetWorld()).TryGetResource<gameplay::PlayerInputs>();
    REQUIRE(Inputs != nullptr);
    CHECK(Inputs->Slots[0].MoveVector.y == 0.0f);

    const core::Result<Json> OnlyInputs = Dispatcher.InvokeMethod("sim_step", {{"inputs", Walk}});
    REQUIRE(OnlyInputs.has_value());
    CHECK((*OnlyInputs)["frames_executed"] == 60u);
    const core::Result<Json> Nothing = Dispatcher.InvokeMethod("sim_step", Json::MakeObject());
    REQUIRE(Nothing.has_value());
    CHECK((*Nothing)["frames_executed"] == 1u);
    Engine.Shutdown();
}

TEST_CASE("Agent sim_step says why its frame failed", "[runtime][sim_step][agent]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-failed-step")));
    Engine.SetSimulationPaused(true);
    {
        const test::ScopedTestSystem NeverRuns(
            Engine,
            world::SystemDescription{
                .Name = "test.after_itself",
                .Stage = world::SystemStage::Physics,
                .After = {"test.after_itself"},
                .Run = [](world::SystemContext&) {},
            }
        );
        agent::EditorCommandRegistry Commands(Engine);
        const core::Result<core::Json> Stepped =
            Commands.Invoke("sim_step", core::Json{{"frames", 1}}, agent::EditSource::Person());
        REQUIRE_FALSE(Stepped);
        INFO(Stepped.error().Message);
        CHECK(Stepped.error().Message.contains("test.after_itself"));
    }
    Engine.Shutdown();
}

TEST_CASE("Characters of a scene opened paused stand on the ground", "[runtime][sim_step][anim]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    REQUIRE(plana::test::StartPlayerInputGame(Engine, MakeShowcaseConfig()));
    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.StepFrames(5) == 5);
    usize Characters = 0;
    const world::World& TargetWorld = Engine.GetWorld();
    TargetWorld.Each<physics::CharacterControllerComponent, anim::LocomotionInputRuntimeComponent>(
        [&](world::EntityId /*Entity*/,
            const physics::CharacterControllerComponent& /*Character*/,
            const anim::LocomotionInputRuntimeComponent& Input) {
            ++Characters;
            CHECK(Input.Posture == anim::LocomotionAnimationState::Grounded);
            CHECK(Input.OnGround);
        }
    );
    CHECK(Characters > 0u);
    Engine.Shutdown();
}

TEST_CASE("On paused ticks a teleport places a body and a velocity waits", "[runtime][sim_step][physics]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(plana::test::MakeHeadlessConfig("plana-paused-requests")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Crate = World.Spawn("Crate");
    World.AddOrReplace<world::TransformComponent>(
        Crate,
        world::TransformComponent{.Position = core::WorldPosition64{0.0, 100.0, 0.0}}
    );
    World.AddOrReplace<physics::ColliderComponent>(Crate);
    World.AddOrReplace<physics::RigidBodyComponent>(Crate).MotionKind = physics::BodyMotionKind::Dynamic;
    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.StepFrame());
    World.SendRequest(
        physics::TeleportRequest{
            .Target = World.MakeRef(Crate),
            .Position = core::WorldPosition64{5.0, 100.0, 0.0},
        }
    );
    World.SendRequest(
        physics::SetBodyVelocityRequest{
            .Target = World.MakeRef(Crate),
            .LinearVelocityMps = core::Vec3{6.0f, 0.0f, 0.0f},
        }
    );
    REQUIRE(Engine.StepFrames(4) == 4);
    CHECK(World.Get<world::TransformComponent>(Crate).Position.X == 5.0);

    Engine.SetSimulationPaused(false);
    REQUIRE(Engine.StepFrames(10) == 10);
    const f64 TravelM = World.Get<world::TransformComponent>(Crate).Position.X - 5.0;
    CHECK(TravelM > 0.5);
    CHECK(TravelM < 1.1);
    Engine.Shutdown();
}
