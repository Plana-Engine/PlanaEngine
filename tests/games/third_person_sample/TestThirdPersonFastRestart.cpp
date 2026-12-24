#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <string>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "TestPlayerJoin.h"
#include "TestTemporaryPath.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/Json.h"
#include "plana/gameplay/CameraRig.h"
#include "plana/gameplay/Player.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/physics/CharacterComponents.h"
#include "plana/physics/PhysicsRequests.h"
#include "plana/physics/RagdollComponents.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

[[nodiscard]] runtime::RuntimeConfig MakeSampleConfig(gameplay::IGameModule& Module) {
    runtime::RuntimeConfig Config{};
    Config.InstanceName = "plana-third-person-fast-restart";
    Config.Mode = runtime::RuntimeMode::Headless;
    Config.Graphics = runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = test::GetContentDirectory().string();
    Config.InitialScenePath = "game://scenes/third_person_sample.scene.json";
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;
    Config.EnableHotReload = false;
    Config.GameModule = &Module;
    return Config;
}

void WalkForward(runtime::Runtime& Engine, i32 Ticks, core::Vec2 LookDelta = {}) {
    core::Json Inputs = core::Json::MakeArray();
    for (i32 Tick = 0; Tick < Ticks; ++Tick) {
        Inputs.PushBack(core::Json{{"move_axis", {0.0f, 1.0f}}, {"look_delta", {LookDelta.x, LookDelta.y}}});
    }
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    const core::Json Response = Dispatcher.ExecuteRequest({
        {"jsonrpc", "2.0"},
        {"id", 1},
        {"method", "sim_step"},
        {"params", {{"frames", Ticks}, {"inputs", std::move(Inputs)}}},
    });
    REQUIRE(Response.Contains("result"));
}

[[nodiscard]] core::Degrees CameraYaw(const runtime::Runtime& Engine) {
    const world::World& Source = Engine.GetWorld();
    const world::EntityId Camera = Source.Find<gameplay::ThirdPersonCameraRuntimeComponent>();
    REQUIRE(Camera.IsValid());
    return Source.Get<gameplay::ThirdPersonCameraRuntimeComponent>(Camera).OrbitYawDeg;
}

[[nodiscard]] core::DVec3 PlayerPosition(const runtime::Runtime& Engine) {
    const world::World& Source = Engine.GetWorld();
    const world::EntityId Player = Source.FindEntityByName("PlayerMannequin");
    REQUIRE(Player.IsValid());
    return Source.Get<world::TransformComponent>(Player).Position.ToDVec3();
}

[[nodiscard]] core::Json ReadSnapshot(runtime::Runtime& Engine, const std::string& Path) {
    REQUIRE(Engine.WriteFastRestart(Path));
    const plana::core::Result<std::string> TextRead = Engine.GetVfs().ReadText(Path);
    REQUIRE(TextRead);
    const std::string& Text = *TextRead;
    return core::Json::Parse(Text).value_or(core::Json());
}

}  // namespace

TEST_CASE(
    "Third Person Sample: a Fast Restart into a fresh runtime keeps every field and the walk goes on",
    "[third_person_sample][game_project]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Folder("plana_third_person_fast_restart");
    const std::string Snapshot = (Folder.Path / "fast_restart.json").string();

    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::Runtime Original;
    REQUIRE(Original.Initialize(MakeSampleConfig(Module)));
    test::StepJoinTick(Original);
    WalkForward(Original, 30);
    WalkForward(Original, 60, core::Vec2{4.0f, 0.0f});
    const core::Json Written = ReadSnapshot(Original, Snapshot);

    games::third_person_sample::ThirdPersonSampleModule RestartedModule;
    runtime::Runtime Restarted;
    REQUIRE(Restarted.Initialize(MakeSampleConfig(RestartedModule)));
    const core::Result<std::vector<std::string>> Dropped = Restarted.LoadFastRestart(Snapshot);
    REQUIRE(Dropped);
    CHECK(Dropped->empty());
    CHECK(Restarted.GetStats().SimTicksExecuted == Original.GetStats().SimTicksExecuted);
    const core::Json Rewritten = ReadSnapshot(Restarted, (Folder.Path / "rewritten.json").string());
    CHECK(Rewritten == Written);

    const core::DVec3 OriginalStart = PlayerPosition(Original);
    const core::DVec3 RestartedStart = PlayerPosition(Restarted);
    WalkForward(Original, 1);
    WalkForward(Restarted, 1);
    CHECK(CameraYaw(Restarted).Value == CameraYaw(Original).Value);
    CHECK(std::abs(CameraYaw(Original).Value) > 5.0f);
    const core::DVec3 OriginalStep = PlayerPosition(Original) - OriginalStart;
    const core::DVec3 RestartedStep = PlayerPosition(Restarted) - RestartedStart;
    const f64 OriginalLength = std::sqrt(glm::dot(OriginalStep, OriginalStep));
    const f64 RestartedLength = std::sqrt(glm::dot(RestartedStep, RestartedStep));
    INFO("original step " << OriginalLength << " m, restarted step " << RestartedLength << " m");
    REQUIRE(OriginalLength > 0.01);
    REQUIRE(RestartedLength > 0.5 * OriginalLength);
    CHECK(glm::dot(OriginalStep, RestartedStep) / (OriginalLength * RestartedLength) > 0.99);

    Restarted.Shutdown();
    Original.Shutdown();
}

TEST_CASE(
    "Third Person Sample: a world rebuilt in place keeps every field and the walk goes on",
    "[third_person_sample][game_project]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Folder("plana_third_person_rebuild_world");

    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeSampleConfig(Module)));
    test::StepJoinTick(Engine);
    WalkForward(Engine, 60);
    const core::Json Written = ReadSnapshot(Engine, (Folder.Path / "before.json").string());
    const core::DVec3 Start = PlayerPosition(Engine);
    const u64 Tick = Engine.GetStats().SimTicksExecuted;

    const core::Result<std::vector<std::string>> Dropped = Engine.RebuildWorld();
    REQUIRE(Dropped);
    CHECK(Dropped->empty());
    CHECK(Engine.GetStats().SimTicksExecuted == Tick);
    CHECK(ReadSnapshot(Engine, (Folder.Path / "after.json").string()) == Written);

    WalkForward(Engine, 1);
    const core::DVec3 Step = PlayerPosition(Engine) - Start;
    const f64 Length = std::sqrt(glm::dot(Step, Step));
    INFO("step after the rebuild " << Length << " m");
    CHECK(Length > 0.01);

    Engine.Shutdown();
}

TEST_CASE(
    "Third Person Sample: a player who was a ragdoll when the world was rebuilt gets back on its feet",
    "[third_person_sample][physics][ragdoll][game_project]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeSampleConfig(Module)));
    test::StepJoinTick(Engine);
    world::World& World = Engine.GetWorld();
    const auto FindPlayer = [&World] {
        return World.FindEntityByName("PlayerMannequin");
    };
    World.AddOrReplace<physics::RagdollComponent>(FindPlayer());
    REQUIRE(Engine.StepFrame());
    World.SendRequest(physics::RagdollActivateRequest{.Target = World.MakeRef(FindPlayer())});
    REQUIRE(Engine.StepFrames(3) == 3ULL);
    REQUIRE(World.Get<physics::RagdollRuntimeComponent>(FindPlayer()).IsPhysicsActive());

    REQUIRE(Engine.RebuildWorld());
    REQUIRE(Engine.StepFrames(3) == 3ULL);

    CHECK(World.Get<physics::RagdollRuntimeComponent>(FindPlayer()).State == physics::RagdollState::Inactive);
    CHECK(
        World.Get<physics::CharacterControllerRuntimeComponent>(FindPlayer()).State !=
        physics::CharacterMovementState::Ragdoll
    );
}

TEST_CASE(
    "Third Person Sample: a world rebuilt before its first tick still gives the player a character",
    "[third_person_sample][player][game_project]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Folder("plana_third_person_rebuild_before_play");
    const std::string Snapshot = (Folder.Path / "fast_restart.json").string();
    const auto HasCharacter = [](const runtime::Runtime& Engine) {
        const world::World& Source = Engine.GetWorld();
        const world::EntityId Player = Source.Find<gameplay::PlayerComponent>();
        return Player.IsValid() && Source.Resolve(Source.Get<gameplay::PlayerComponent>(Player).Controlled).IsValid();
    };

    games::third_person_sample::ThirdPersonSampleModule Module;
    runtime::Runtime Rebuilt;
    REQUIRE(Rebuilt.Initialize(MakeSampleConfig(Module)));
    REQUIRE(Rebuilt.WriteFastRestart(Snapshot));
    REQUIRE(Rebuilt.RebuildWorld());
    REQUIRE_FALSE(HasCharacter(Rebuilt));
    REQUIRE(Rebuilt.StepFrames(5) == 5ULL);
    CHECK(HasCharacter(Rebuilt));

    games::third_person_sample::ThirdPersonSampleModule RestartedModule;
    runtime::Runtime Restarted;
    REQUIRE(Restarted.Initialize(MakeSampleConfig(RestartedModule)));
    REQUIRE(Restarted.LoadFastRestart(Snapshot));
    REQUIRE(Restarted.StepFrames(5) == 5ULL);
    CHECK(HasCharacter(Restarted));
}
