#include <algorithm>
#include <bit>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

#include "TestAgentTools.h"
#include "TestConsoleSilence.h"
#include "TestJsonText.h"
#include "TestResult.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "ThirdPersonSampleSession.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimationTuning.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Uuid.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/InputFrame.h"
#include "plana/runtime/InputTickLog.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/SystemScheduler.h"

using plana::operator""_id;

namespace {

using namespace plana;

[[nodiscard]] platform::ResolvedInputActions MakeWalk(f32 ForwardAxis) {
    platform::ResolvedInputActions Actions{};
    Actions.MoveVector = core::Vec2{0.0f, ForwardAxis};
    Actions.LookDelta = core::Vec2{0.25f, -0.1f};
    Actions.ActionDown["sprint"_id] = true;
    Actions.ActionDown["crouch"_id] = false;
    Actions.Axes["throttle"_id] = 0.3f;
    return Actions;
}

[[nodiscard]] bool SameBits(core::Vec2 Lhs, core::Vec2 Rhs) {
    return std::bit_cast<u32>(Lhs.x) == std::bit_cast<u32>(Rhs.x) &&
        std::bit_cast<u32>(Lhs.y) == std::bit_cast<u32>(Rhs.y);
}

[[nodiscard]] std::vector<core::StringId> TrueNames(const platform::InputNameMap<bool>& Map) {
    std::vector<core::StringId> Names;
    for (const auto& [Name, Value] : Map) {
        if (Value) {
            Names.push_back(Name);
        }
    }
    std::ranges::sort(Names);
    return Names;
}

void CheckSameTick(const platform::ResolvedInputActions& Expected, const platform::ResolvedInputActions& Actual) {
    CHECK(Actual.ActiveContext == Expected.ActiveContext);
    CHECK(Actual.UiOverlayActive == Expected.UiOverlayActive);
    CHECK(Actual.WindowFocused == Expected.WindowFocused);
    CHECK(SameBits(Actual.MoveVector, Expected.MoveVector));
    CHECK(SameBits(Actual.LookDelta, Expected.LookDelta));
    CHECK(TrueNames(Actual.ActionDown) == TrueNames(Expected.ActionDown));
    CHECK(TrueNames(Actual.ActionPressed) == TrueNames(Expected.ActionPressed));
    CHECK(TrueNames(Actual.ActionReleased) == TrueNames(Expected.ActionReleased));
    CHECK(Actual.Axes == Expected.Axes);
    CHECK(Actual.Pointer == Expected.Pointer);
}

core::Json Invoke(agent::AgentDispatcher& Dispatcher, std::string_view Method, const core::Json& Params) {
    core::Json Result;
    i32 ErrorCode = 0;
    std::string Error;
    const bool Ok = plana::test::InvokeTool(Dispatcher, Method, Params, Result, ErrorCode, Error);
    INFO(Method << " " << core::ToCompactJsonText(Params) << " -> " << Error);
    REQUIRE(Ok);
    return Result;
}

std::string InvokeError(agent::AgentDispatcher& Dispatcher, std::string_view Method, const core::Json& Params) {
    core::Json Result;
    i32 ErrorCode = 0;
    std::string Error;
    INFO(Method << " " << core::ToCompactJsonText(Params));
    CHECK_FALSE(plana::test::InvokeTool(Dispatcher, Method, Params, Result, ErrorCode, Error));
    return Error;
}

void PlayScript(runtime::Runtime& Engine, u64 Frames) {
    for (u64 Index = 0; Index < Frames; ++Index) {
        platform::InputFrame Frame{};
        Frame.Tick = Index;
        Frame.DeltaSec = 1.0f / 60.0f;
        Frame.LookDelta = (Index < 40u) ? core::Vec2{0.8f, -0.2f} : core::Vec2{0.0f, 0.0f};
        Frame.SetKeyDown(platform::KeyCode::KeyW, Index >= 20u);
        Frame.SetKeyDown(platform::KeyCode::LeftShift, Index >= 70u);
        Frame.SetKeyDown(platform::KeyCode::Space, Index == 90u);
        Engine.GetPlatform().InjectInput(Frame);
    }
    REQUIRE(Engine.StepFrames(Frames) == Frames);
}

class ScopedReplayFile final {
public:
    ScopedReplayFile(const runtime::Runtime& Engine, std::string_view Stem)
        : Logical(std::format("capture/replays/{}_{}.replay.json", Stem, test::GetProcessTemporaryToken()))
        , Physical(Engine.GetVfs().ResolveMountedWritePath(Logical)) {}
    ~ScopedReplayFile() {
        std::error_code Ec;
        std::filesystem::remove(Physical, Ec);
    }
    ScopedReplayFile(const ScopedReplayFile&) = delete;
    ScopedReplayFile& operator=(const ScopedReplayFile&) = delete;

    std::string Logical;
    std::filesystem::path Physical;
};

}  // namespace

TEST_CASE("Input tick log stores runs of equal ticks and reads them back bit for bit", "[runtime][replay]") {
    runtime::InputTickLog Log;
    Log.Reset(0);
    const platform::ResolvedInputActions Walk = MakeWalk(1.0f);
    platform::ResolvedInputActions Jump = MakeWalk(0.7f);
    Jump.ActionPressed["jump"_id] = true;
    Jump.ActiveContext = "Vehicle"_id;
    Jump.UiOverlayActive = true;
    Jump.WindowFocused = false;
    Jump.ActionReleased["sprint"_id] = true;
    Jump.Pointer = platform::PointerState{
        .Pixels = core::Vec2{12.5f, 0.1f},
        .RayOrigin = core::WorldPosition64{1.0e6 + 0.1, -2.5, 1.0 / 3.0},
        .RayDirection = glm::normalize(core::Vec3{0.3f, -0.7f, -0.2f}),
        .OverUi = true,
    };
    platform::ResolvedInputActions NegativeZero{};
    NegativeZero.MoveVector = core::Vec2{-0.0f, 0.0f};
    const platform::ResolvedInputActions Idle{};

    const f64 TickSec = 1.0 / 60.0;
    const std::vector<std::pair<const platform::ResolvedInputActions*, f64>> Ticks = {
        {&Walk, TickSec},
        {&Walk, TickSec},
        {&Walk, TickSec},
        {&Jump, 0.0},
        {&Idle, TickSec},
        {&NegativeZero, TickSec},
        {&Walk, TickSec * 0.25},
    };
    for (const auto& [Actions, DeltaSec] : Ticks) {
        REQUIRE(Log.Append(*Actions, DeltaSec));
    }
    REQUIRE(Log.GetTickCount() == Ticks.size());

    platform::ResolvedInputActions Cleared = NegativeZero;
    runtime::InputTickLog::ClearNegativeZeros(Cleared);
    CHECK(SameBits(Cleared.MoveVector, core::Vec2{0.0f, 0.0f}));

    const core::Json Json = Log.ToJson(TickSec);
    REQUIRE(Json.Size() == 4u);
    CHECK(Json[0]["count"] == 3);
    CHECK(Json[0]["down"] == core::Json{"sprint"});
    CHECK_FALSE(Json[0].Contains("sim_delta_sec"));
    CHECK_FALSE(Json[0].Contains("context"));
    CHECK(Json[1]["context"] == "Vehicle");
    CHECK(Json[1]["ui_overlay"] == true);
    CHECK_FALSE(Json[0].Contains("window_focused"));
    CHECK(Json[1]["window_focused"] == false);
    CHECK(Json[1]["pressed"] == core::Json{"jump"});
    CHECK(Json[1]["released"] == core::Json{"sprint"});
    CHECK_FALSE(Json[0].Contains("pointer"));
    CHECK(Json[1]["sim_delta_sec"] == 0.0);
    CHECK(Json[2] == core::Json{{"count", 2}});
    CHECK(Json[3]["move"].IsArray());
    CHECK(Json[3].Contains("sim_delta_sec"));

    const core::Json Reread = plana::test::ParseJsonText(core::ToCanonicalJsonText(Json));
    runtime::InputTickLog Loaded;
    REQUIRE(Loaded.FromJson(Reread, TickSec));
    REQUIRE(Loaded.GetTickCount() == Ticks.size());
    for (usize Index = 0; Index < Ticks.size(); ++Index) {
        INFO("tick " << Index);
        platform::ResolvedInputActions Read{};
        f64 DeltaSec = -1.0;
        Loaded.ReadTick(Index, Read, DeltaSec);
        CheckSameTick((Ticks[Index].first == &NegativeZero) ? Idle : *Ticks[Index].first, Read);
        CHECK(std::bit_cast<u64>(DeltaSec) == std::bit_cast<u64>(Ticks[Index].second));
    }
    platform::ResolvedInputActions PastEnd = MakeWalk(1.0f);
    f64 PastEndDeltaSec = 1.0;
    Loaded.ReadTick(Ticks.size(), PastEnd, PastEndDeltaSec);
    CHECK(PastEnd.ActionDown.empty());
    CHECK(PastEndDeltaSec == 0.0);

    SECTION("a full log refuses more ticks") {
        Log.Reset(2);
        CHECK(Log.Append(Walk, TickSec));
        CHECK(Log.Append(Jump, TickSec));
        CHECK(Log.IsFull());
        CHECK_FALSE(Log.Append(Walk, TickSec));
        CHECK(Log.GetTickCount() == 2u);
    }

    SECTION("ticks of a pause do not fill the log") {
        Log.Reset(2);
        CHECK(Log.Append(Walk, TickSec));
        CHECK(Log.Append(Walk, 0.0));
        CHECK(Log.Append(Walk, 0.0));
        CHECK_FALSE(Log.IsFull());
        CHECK(Log.Append(Walk, TickSec));
        CHECK(Log.IsFull());
        Log.KeepFirst(2);
        CHECK_FALSE(Log.IsFull());
    }

    SECTION("hand-written ticks are checked") {
        const auto ErrorFor = [&](const core::Json& TicksJson) {
            runtime::InputTickLog Rejected;
            return plana::test::FailureMessage(Rejected.FromJson(TicksJson, TickSec));
        };
        const auto ErrorForText = [&](std::string_view Text) {
            return ErrorFor(plana::test::ParseJsonText(Text));
        };
        CHECK(ErrorFor(core::Json::MakeObject()).find("must be an array") != std::string::npos);
        CHECK(ErrorForText("[1]").find("ticks[0]") != std::string::npos);
        CHECK(ErrorForText(R"([{"count": 1, "jump": true}])").find("unknown key") != std::string::npos);
        CHECK(ErrorForText(R"([{"count": 0}])").find("count") != std::string::npos);
        CHECK(ErrorForText(R"([{"count": 1, "sim_delta_sec": -1.0}])").find("sim_delta_sec") != std::string::npos);
        CHECK(ErrorForText(R"([{"count": 1, "ui_overlay": 1}])").find("ui_overlay") != std::string::npos);
        CHECK(ErrorForText(R"([{"count": 1, "move": [1.0]}])").find("move") != std::string::npos);
        CHECK(ErrorForText(R"([{"count": 1, "look": "left"}])").find("look") != std::string::npos);
        CHECK(ErrorForText(R"([{"count": 1, "down": [1]}])").find("down") != std::string::npos);
        CHECK(ErrorForText(R"([{"count": 1, "pressed": "jump"}])").find("pressed") != std::string::npos);
        CHECK(
            ErrorForText(R"([{"count": 1, "pointer": {"pixels": [1.0, 2.0]}}])").find("ray_origin") != std::string::npos
        );
        CHECK(ErrorForText(R"([{"count": 1, "axes": [1.0]}])").find("axes") != std::string::npos);
        CHECK(ErrorForText(R"([{"count": 1, "axes": {"throttle": "full"}}])").find("throttle") != std::string::npos);

        runtime::InputTickLog Script;
        REQUIRE(Script.FromJson(
            plana::test::ParseJsonText(R"([{"count": 120, "move": [0.0, 1.0]}, {"count": 1, "pressed": ["jump"]}])"),
            TickSec
        ));
        CHECK(Script.GetTickCount() == 121u);
        platform::ResolvedInputActions Read{};
        f64 DeltaSec = 0.0;
        Script.ReadTick(120, Read, DeltaSec);
        CHECK(Read.ActionPressed.at("jump"_id));
        CHECK(DeltaSec == TickSec);
    }
}

TEST_CASE("Scheduler lists the components a stage writes", "[runtime][replay][world]") {
    world::SystemScheduler Scheduler;
    const auto Noop = [](world::SystemContext& /*Context*/) {};
    REQUIRE(Scheduler.AddSystem(
        {.Name = "test.a",
         .Stage = world::SystemStage::FrameUpdate,
         .Writes = world::Access<world::CameraComponent, world::TransformComponent>(),
         .Run = Noop}
    ));
    REQUIRE(Scheduler.AddSystem(
        {.Name = "test.b",
         .Stage = world::SystemStage::FrameUpdate,
         .Writes = world::Access<world::CameraComponent>(),
         .Run = Noop}
    ));
    REQUIRE(Scheduler.AddSystem(
        {.Name = "test.c",
         .Stage = world::SystemStage::Physics,
         .Writes = world::Access<plana::physics::RigidBodyComponent>(),
         .Run = Noop}
    ));
    CHECK(Scheduler.GetStageWrites(world::SystemStage::FrameUpdate) == std::vector<std::string>{"Camera", "Transform"});
    CHECK(Scheduler.GetStageWrites(world::SystemStage::Physics) == std::vector<std::string>{"RigidBody"});
    CHECK(Scheduler.GetStageWrites(world::SystemStage::Animation).empty());
}

TEST_CASE("Scene edit set counts every recorded change", "[runtime][replay][world]") {
    world::SceneEditSet Edits;
    CHECK(Edits.GetRecordCount() == 0u);
    world::World World;
    const world::EntityId Entity = World.Spawn("replay-test-entity");
    Edits.RecordComponentRemoved(World, Entity, "Transform");
    Edits.RecordDestroyed(World, Entity);
    CHECK(Edits.GetRecordCount() == 2u);
    Edits.Clear();
    CHECK(Edits.GetRecordCount() == 2u);
}

TEST_CASE(
    "Replay of a recorded Third Person Sample session ends in the recorded state",
    "[runtime][replay][agent][slow]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    constexpr u64 Frames = 150;
    std::string RecordedHash;
    core::Json Saved;
    std::string RecordingText;
    {
        test::ThirdPersonSampleSession Session(test::SampleSessionStart::BeforeFirstTick);
        REQUIRE(Session.Initialized);
        agent::EditorCommandRegistry Commands(Session.Engine);
        agent::AgentDispatcher Dispatcher(Commands, "test");
        const ScopedReplayFile File(Session.Engine, "third_person_replay");

        CHECK(
            InvokeError(Dispatcher, "replay_save", {{"path", File.Logical}}).find("nothing recorded") !=
            std::string::npos
        );
        const world::EntityId Crate = Session.Engine.GetWorld().FindEntityByName("Crate1");
        REQUIRE(Crate.IsValid());
        Invoke(
            Dispatcher,
            "entity_patch",
            {{"uuid", test::UuidOfNamed(Session.Engine.GetWorld(), "Crate1")},
             {"components", {{"MaterialOverride", {{"tint_color", {0.8f, 0.4f, 0.2f, 1.0f}}}}}}}
        );

        PlayScript(Session.Engine, Frames);
        const core::Json Status = Invoke(Dispatcher, "replay_inspect", core::Json::MakeObject());
        CHECK(Status["phase"] == "idle");
        CHECK(Status["recording"]["tick_count"] == Frames);
        CHECK(Status["recording"]["unrepeated_changes"].IsEmpty());

        CHECK(
            InvokeError(Dispatcher, "replay_save", {{"path", "capture/replays/x.json"}}).find(".replay.json") !=
            std::string::npos
        );
        CHECK(
            InvokeError(Dispatcher, "replay_save", {{"path", "C:/x.replay.json"}}).find("writable") != std::string::npos
        );
        Saved = Invoke(Dispatcher, "replay_save", {{"path", File.Logical}});
        CHECK(Saved["tick_count"] == Frames);
        CHECK(Saved["scene_path"] == "game://scenes/third_person_sample.scene.json");
        CHECK(Saved["truncated"] == false);
        RecordedHash = *Saved["end_state_hash"].AsString();
        CHECK(RecordedHash == Session.Engine.ComputeSimulationStateHash());
        CHECK(RecordedHash.starts_with("fnv1a64:"));
        const core::Result<std::string> RecordingRead = Session.Engine.GetVfs().ReadText(File.Logical);
        REQUIRE(RecordingRead);
        RecordingText = *RecordingRead;

        const core::Json Recording = plana::test::ParseJsonText(RecordingText);
        CHECK(Recording["schema_version"] == 4);
        CHECK(Recording["ticks"].IsArray());
        CHECK(Recording["tuning"].Contains("animation"));
        CHECK(Recording["start_scene"]["entities"].IsArray());
        const std::string CrateUuid = test::UuidOfNamed(Session.Engine.GetWorld(), "Crate1");
        const core::Result<world::SceneEditSet> InstanceEdits =
            world::SceneEditSet::FromJson(Recording["start_instance_edits"]);
        REQUIRE(InstanceEdits);
        const auto* const CrateEdits = InstanceEdits->FindEntityEdits(test::ValueOf(core::Uuid::Parse(CrateUuid)));
        REQUIRE(CrateEdits != nullptr);
        CHECK(CrateEdits->ChangedFields.contains("MaterialOverride"));

        PlayScript(Session.Engine, 30);
        CHECK(Session.Engine.ComputeSimulationStateHash() != RecordedHash);
        const core::Json Played = Invoke(Dispatcher, "replay_play", {{"path", File.Logical}, {"run_to_end", true}});
        CHECK(Played["tick_count"] == Frames);
        CHECK(Played["warnings"].IsEmpty());
        CHECK(Played["status"]["phase"] == "finished");
        CHECK(Played["status"]["result"]["matches"] == true);
        CHECK(Session.Engine.ComputeSimulationStateHash() == RecordedHash);
        CHECK(Session.Engine.IsSimulationPaused());
        REQUIRE(Saved["start_tick"].IsNumber());
        CHECK(Session.Engine.GetStats().SimTicksExecuted == test::ValueOf(Saved["start_tick"].AsU64()) + Frames);

        Session.Engine.SetSimulationPaused(false);
        const core::Json Watched = Invoke(Dispatcher, "replay_play", {{"path", File.Logical}, {"watch_last_sec", 0.5}});
        REQUIRE(Watched["start_tick"].IsNumber());
        CHECK(Watched["watch_from_tick"] == test::ValueOf(Watched["start_tick"].AsU64()) + Frames - 30u);
        CHECK(Session.Engine.IsReplayActive());
        REQUIRE(Session.Engine.StepFrame());
        CHECK(Invoke(Dispatcher, "replay_inspect", core::Json::MakeObject())["tick"] == Frames - 30u);
        Session.Engine.SetSimulationPaused(true);
        REQUIRE(Session.Engine.StepFrame());
        CHECK(Invoke(Dispatcher, "replay_inspect", core::Json::MakeObject())["tick"] == Frames - 30u);
        Session.Engine.RequestSimulationStep(1);
        REQUIRE(Session.Engine.StepFrame());
        CHECK(Invoke(Dispatcher, "replay_inspect", core::Json::MakeObject())["tick"] == Frames - 29u);
        Session.Engine.SetSimulationPaused(false);
        Session.Engine.StepFrames(40);
        const core::Json Finished = Invoke(Dispatcher, "replay_inspect", core::Json::MakeObject());
        CHECK(Finished["phase"] == "finished");
        CHECK(Finished["result"]["matches"] == true);

        Session.Engine.SetSimulationPaused(false);
        Invoke(Dispatcher, "replay_play", {{"path", File.Logical}});
        CHECK(Invoke(Dispatcher, "replay_stop", core::Json::MakeObject())["stopped"] == true);
        CHECK_FALSE(Session.Engine.IsReplayActive());
        CHECK(Invoke(Dispatcher, "replay_inspect", core::Json::MakeObject())["phase"] == "stopped");
        CHECK(Invoke(Dispatcher, "replay_stop", core::Json::MakeObject())["stopped"] == false);

        CHECK(
            InvokeError(
                Dispatcher,
                "replay_play",
                {{"path", File.Logical}, {"run_to_end", true}, {"watch_last_sec", 1.0}}
            )
                .find("not both") != std::string::npos
        );
        CHECK(
            InvokeError(Dispatcher, "replay_play", {{"path", "capture/replays/missing.replay.json"}})
                .find("not an existing file") != std::string::npos
        );
    }

    {
        test::ThirdPersonSampleSession Session(test::SampleSessionStart::BeforeFirstTick);
        REQUIRE(Session.Initialized);
        agent::EditorCommandRegistry Commands(Session.Engine);
        agent::AgentDispatcher Dispatcher(Commands, "test");
        const ScopedReplayFile File(Session.Engine, "third_person_replay_copy");
        REQUIRE(Session.Engine.GetVfs().WriteTextAtomic(File.Logical, RecordingText));
        const core::Json Played = Invoke(Dispatcher, "replay_play", {{"path", File.Logical}, {"run_to_end", true}});
        CHECK(Played["status"]["result"]["matches"] == true);
        CHECK(Played["status"]["result"]["actual_state_hash"] == RecordedHash);

        const core::Json Resaved = Invoke(Dispatcher, "replay_save", {{"path", File.Logical}});
        CHECK(Resaved["end_state_hash"] == RecordedHash);
        CHECK(Resaved["tick_count"] == Frames);
        const core::Result<std::string> ResavedText = Session.Engine.GetVfs().ReadText(File.Logical);
        REQUIRE(ResavedText);
        CHECK(
            plana::test::ParseJsonText(*ResavedText)["start_instance_edits"] ==
            plana::test::ParseJsonText(RecordingText)["start_instance_edits"]
        );
    }
}

TEST_CASE("A scene opened paused plays like one opened running, and its replay matches", "[runtime][replay][slow]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    constexpr u64 Frames = 40;
    test::ThirdPersonSampleSession Running(test::SampleSessionStart::BeforeFirstTick);
    REQUIRE(Running.Initialized);
    PlayScript(Running.Engine, Frames);

    test::ThirdPersonSampleSession Paused(test::SampleSessionStart::BeforeFirstTick);
    REQUIRE(Paused.Initialized);
    runtime::Runtime& Engine = Paused.Engine;
    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.StepFrames(4) == 4u);
    CHECK_FALSE(Engine.GetWorld().FindEntityByName("PlayerMannequin").IsValid());
    Engine.SetSimulationPaused(false);
    PlayScript(Engine, Frames);
    for (const char* const Name : {"PlayerMannequin", "PlayerCamera", "Crate1", "Crate2", "Crate3"}) {
        INFO(Name);
        const auto Place = [Name](const runtime::Runtime& Session) {
            const world::World& World = Session.GetWorld();
            return World.TryGet<world::TransformComponent>(World.FindEntityByName(Name));
        };
        const world::TransformComponent* const Expected = Place(Running.Engine);
        const world::TransformComponent* const Actual = Place(Engine);
        REQUIRE(Expected != nullptr);
        REQUIRE(Actual != nullptr);
        CHECK(Actual->Position.DistanceTo(Expected->Position) == 0.0);
        CHECK(Actual->Rotation == Expected->Rotation);
    }

    const core::Result<core::Json> Recording = Engine.BuildInputRecording();
    REQUIRE(Recording);
    CHECK((*Recording)["tick_count"] == Frames);
    REQUIRE(Engine.StartReplay(*Recording, -1.0));
    REQUIRE(Engine.StepFrames(Frames) == Frames);
    CHECK(Engine.InspectReplay()["result"]["matches"] == true);
}

TEST_CASE(
    "Animated characters replay the same after a play drawn faster than it ticks or started paused",
    "[runtime][replay][anim]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    struct Start {
        std::string_view Name;
        u32 FrameHz = 60;
        u64 PausedFrames = 0;
    };
    constexpr u64 Ticks = 90;
    for (const Start& Case : {Start{.Name = "240 Hz", .FrameHz = 240}, Start{.Name = "paused", .PausedFrames = 5}}) {
        INFO(Case.Name);
        runtime::RuntimeConfig Config = test::InTestGame(
            test::MakeHeadlessConfig("plana-replay-animated", "game://scenes/humanoid_showcase.scene.json")
        );
        Config.DeterministicFrameDeltaSec = 1.0 / static_cast<f64>(Case.FrameHz);
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(Config));
        Engine.SetSimulationPaused(Case.PausedFrames > 0u);
        REQUIRE(Engine.StepFrames(Case.PausedFrames) == Case.PausedFrames);
        Engine.SetSimulationPaused(false);
        while (Engine.GetStats().SimTicksExecuted < Case.PausedFrames + Ticks) {
            REQUIRE(Engine.StepFrame());
        }
        const core::Result<core::Json> Recording = Engine.BuildInputRecording();
        REQUIRE(Recording);
        REQUIRE(Engine.StartReplay(*Recording, 0.0));
        REQUIRE(Engine.StepFrames(Ticks * 4u) == Ticks * 4u);
        CHECK(Engine.InspectReplay()["result"]["matches"] == true);
    }
}

TEST_CASE(
    "A game that records no input plays the same and has nothing to replay or rewind",
    "[runtime][replay][slow]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    constexpr u64 Frames = 100;
    const auto Play = [](runtime::Runtime& Engine) {
        PlayScript(Engine, 50);
        REQUIRE(Engine.PatchTuning("animation", core::Json{{"lod_half_rate_distance_m", 12.0}}));
        PlayScript(Engine, 50);
        return Engine.ComputeSimulationStateHash();
    };
    test::ThirdPersonSampleSession Recorded(test::SampleSessionStart::BeforeFirstTick);
    REQUIRE(Recorded.Initialized);
    test::ThirdPersonSampleSession Unrecorded(
        test::SampleSessionStart::BeforeFirstTick,
        runtime::InputRecordingMode::Off
    );
    REQUIRE(Unrecorded.Initialized);
    CHECK(Play(Unrecorded.Engine) == Play(Recorded.Engine));

    CHECK(plana::test::ValueOf(Recorded.Engine.BuildInputRecording())["tick_count"] == Frames);
    CHECK_FALSE(Unrecorded.Engine.BuildInputRecording().has_value());
    CHECK_FALSE(Unrecorded.Engine.RewindTo(0.5).has_value());
    CHECK(Unrecorded.Engine.GetRewindTimeline().LengthSec == 0.0);
}

TEST_CASE("Loading or clearing the scene stops a running replay", "[runtime][replay][slow]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    test::ThirdPersonSampleSession Session(test::SampleSessionStart::BeforeFirstTick);
    REQUIRE(Session.Initialized);
    runtime::Runtime& Engine = Session.Engine;
    PlayScript(Engine, 20);
    const core::Json Recording = plana::test::ValueOf(Engine.BuildInputRecording());

    REQUIRE(Engine.StartReplay(Recording, -1.0));
    REQUIRE(Engine.StepFrame());
    Engine.SetPlaySpeed(0.5);
    REQUIRE(Engine.StepFrame());
    const world::World& World = Engine.GetWorld();
    CHECK(
        World.TryGetResource<world::FrameTime>()->GameDeltaSec ==
        Catch::Approx(World.TryGetResource<world::FixedTime>()->DeltaSec)
    );
    REQUIRE(Engine.LoadScene("engine://scenes/default_sandbox.scene.json"));
    CHECK_FALSE(Engine.IsReplayActive());

    REQUIRE(Engine.StartReplay(Recording, -1.0));
    REQUIRE(Engine.IsReplayActive());
    Engine.ClearWorldScene("empty");
    CHECK_FALSE(Engine.IsReplayActive());
}

TEST_CASE("Replay makes the recorded tuning changes again at their ticks", "[runtime][replay][tuning][slow]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    test::ThirdPersonSampleSession Session(test::SampleSessionStart::BeforeFirstTick);
    REQUIRE(Session.Initialized);
    runtime::Runtime& Engine = Session.Engine;
    const auto Distance = [&Engine] {
        return Engine.GetWorld().GetTuning<anim::AnimationTuningParams>().LodHalfRateDistanceM;
    };
    const f32 StartDistance = Distance();

    PlayScript(Engine, 10);
    REQUIRE(Engine.PatchTuning("animation", core::Json{{"lod_half_rate_distance_m", StartDistance + 12.0}}));
    PlayScript(Engine, 10);
    core::Result<core::Json> Built = Engine.BuildInputRecording();
    REQUIRE(Built);
    const core::Json Recording = *std::move(Built);
    REQUIRE(Recording["repeated_changes"].Size() == 1u);
    CHECK(Recording["repeated_changes"][0]["tick"] == 10u);

    REQUIRE(Engine.PatchTuning("animation", core::Json{{"lod_half_rate_distance_m", StartDistance + 30.0}}));
    REQUIRE(Engine.StartReplay(Recording, -1.0));
    CHECK(Distance() == StartDistance);
    for (u32 Frame = 0; Frame < 200 && Engine.IsReplayActive(); ++Frame) {
        REQUIRE(Engine.StepFrame());
        const u64 NextTick = Engine.InspectReplay()["tick"].AsU64().value_or(0);
        INFO("next replay tick " << NextTick);
        if (NextTick <= 10u) {
            CHECK(Distance() == StartDistance);
        } else {
            CHECK(Distance() == StartDistance + 12.0f);
        }
    }
    CHECK_FALSE(Engine.IsReplayActive());
    CHECK(Distance() == StartDistance + 12.0f);

    core::Json Broken = Recording;
    Broken["repeated_changes"] = "none";
    CHECK(plana::test::FailureMessage(Engine.StartReplay(Broken, -1.0)).find("repeated_changes") != std::string::npos);
    Broken = Recording;
    Broken["start_scene"] = core::Json{{"entities", "none"}};
    CHECK_FALSE(Engine.StartReplay(Broken, -1.0));
    CHECK(Distance() == StartDistance + 12.0f);
}

TEST_CASE("Replay sends the requests sent from outside again at their ticks", "[runtime][replay][slow]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    test::ThirdPersonSampleSession Session(test::SampleSessionStart::BeforeFirstTick);
    REQUIRE(Session.Initialized);
    runtime::Runtime& Engine = Session.Engine;
    const core::Json Teleport{
        {"target", test::UuidOfNamed(Engine.GetWorld(), "PlayerMannequin")},
        {"position", {2.0, 1.0, -3.0}},
    };

    PlayScript(Engine, 10);
    REQUIRE(Engine.SendRecordedRequest("TeleportRequest", Teleport));
    PlayScript(Engine, 10);
    core::Result<core::Json> Built = Engine.BuildInputRecording();
    REQUIRE(Built);
    const core::Json Recording = *std::move(Built);
    REQUIRE(Recording["repeated_changes"].Size() == 1u);
    CHECK(Recording["repeated_changes"][0]["tick"] == 10u);
    CHECK(Recording["repeated_changes"][0]["request"] == "TeleportRequest");
    CHECK(Recording["unrepeated_changes"].IsEmpty());

    REQUIRE(Engine.StartReplay(Recording, -1.0));
    for (u32 Frame = 0; Frame < 200 && Engine.IsReplayActive(); ++Frame) {
        REQUIRE(Engine.StepFrame());
    }
    CHECK(Engine.InspectReplay()["result"]["matches"] == true);

    platform::ResolvedInputActions SecondPlayer{};
    SecondPlayer.MoveVector = core::Vec2{0.0f, 1.0f};
    REQUIRE(Engine.SubmitPlayerInput(1u, SecondPlayer));
    PlayScript(Engine, 1);
    Built = Engine.BuildInputRecording();
    REQUIRE(Built);
    const core::Json& Unrepeated = (*Built)["unrepeated_changes"];
    REQUIRE(Unrepeated.Size() == 1u);
    CHECK(Unrepeated[0]["change"] == "player_input");
}

TEST_CASE("Replay reports changes it does not repeat and refuses files it cannot play", "[runtime][replay]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    test::ThirdPersonSampleSession Session(test::SampleSessionStart::BeforeFirstTick);
    REQUIRE(Session.Initialized);
    runtime::Runtime& Engine = Session.Engine;

    PlayScript(Engine, 10);
    REQUIRE(Engine.PatchTuning("animation", core::Json::MakeObject()));
    const world::World& World = Engine.GetWorld();
    Engine.GetSceneEdits().RecordComponentRemoved(World, World.FindEntityByName("Crate1"), "Transform");
    PlayScript(Engine, 10);

    core::Result<core::Json> Built = Engine.BuildInputRecording();
    REQUIRE(Built);
    const core::Json Recording = *std::move(Built);
    const core::Json& Changes = Recording["unrepeated_changes"];
    REQUIRE(Changes.Size() == 1u);
    CHECK(Changes[0]["change"] == "scene_edit");
    REQUIRE(Recording["start_tick"].IsNumber());
    CHECK(Changes[0]["tick"] == test::ValueOf(Recording["start_tick"].AsU64()) + 10u);
    REQUIRE(Recording["repeated_changes"].Size() == 1u);
    CHECK(Recording["repeated_changes"][0]["domain"] == "animation");

    core::Result<core::Json> Started = Engine.StartReplay(Recording, -1.0);
    REQUIRE(Started);
    core::Json Result = *std::move(Started);
    CHECK_FALSE(Result["warnings"].IsEmpty());
    CHECK(Result["watch_from_tick"] == Result["start_tick"]);
    Engine.StopReplay();

    const auto RefusalFor = [&](const core::Json& File) {
        return plana::test::FailureMessage(Engine.StartReplay(File, -1.0));
    };
    CHECK(RefusalFor(core::Json::MakeArray()).find("JSON object") != std::string::npos);
    core::Json Broken = Recording;
    Broken.Erase("start_scene");
    CHECK(RefusalFor(Broken).find("start_scene") != std::string::npos);
    Broken = Recording;
    Broken["schema_version"] = 99;
    CHECK(RefusalFor(Broken).find("schema_version 99") != std::string::npos);
    Broken = Recording;
    Broken["fixed_timestep_sec"] = 0.01;
    CHECK(RefusalFor(Broken).find("same tick rate") != std::string::npos);
    Broken = Recording;
    Broken["ticks"] = core::Json::MakeArray();
    CHECK(RefusalFor(Broken).find("no ticks") != std::string::npos);
    Broken = Recording;
    Broken["ticks"] = plana::test::ParseJsonText(R"([{"count": 0}])");
    CHECK(RefusalFor(Broken).find("ticks[0].count") != std::string::npos);
    Broken = Recording;
    Broken.Erase("start_instance_edits");
    CHECK(RefusalFor(Broken).find("start_instance_edits") != std::string::npos);
    Broken = Recording;
    Broken["start_instance_edits"] = plana::test::ParseJsonText(
        R"({"entities": [{"uuid": "00000000-0000-4000-8000-0000000000ff", "removed_components": ["Mesh"]}]})"
    );
    CHECK(RefusalFor(Broken).find("is not in the scene") != std::string::npos);
    Broken = Recording;
    Broken["start_scene"] = core::Json{{"entities", "none"}};
    CHECK(RefusalFor(Broken).find("start_scene") != std::string::npos);

    core::Json Foreign = Recording;
    Foreign["tuning"]["no_such_domain"] = core::Json::MakeObject();
    Foreign["game_module"] = "other_game";
    Foreign["prefabs"] = {{"game://prefabs/no_such.prefab.json", "0000000000000000"}};
    Started = Engine.StartReplay(Foreign, 0.0);
    REQUIRE(Started);
    Result = *std::move(Started);
    const std::string Warnings = core::ToCompactJsonText(Result["warnings"]);
    CHECK(Warnings.find("no_such_domain") != std::string::npos);
    CHECK(Warnings.find("other_game") != std::string::npos);
    CHECK(Warnings.find("no_such.prefab.json") != std::string::npos);
}

TEST_CASE("Replay records the prefabs it used and warns when one changed since", "[runtime][replay][prefab]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const plana::test::ScopedTemporaryDirectory GameRoot("plana_replay_prefab");
    std::filesystem::create_directories(GameRoot.Path / "prefabs");
    const auto WritePrefab = [&](f64 Height) {
        const core::Json Prefab = {
            {"schema_version", 5},
            {"entities",
             core::Json::MakeArray({{
                 {"uuid", "6a1b2c3d-4e5f-4a6b-8c7d-9e0f1a2b3c4d"},
                 {"name", "Post"},
                 {"components", {{"Transform", {{"position", {0.0, Height, 0.0}}}}}},
             }})},
        };
        std::ofstream(GameRoot.Path / "prefabs" / "post.prefab.json") << plana::core::ToCanonicalJsonText(Prefab);
    };
    WritePrefab(1.0);

    runtime::RuntimeConfig Config = plana::test::MakeHeadlessConfig("plana-replay-prefab");
    Config.GameContentRootDirectory = GameRoot.Path.string();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    Engine.ClearWorldScene("replay_prefab");
    world::World& WorldRef = Engine.GetWorld();
    REQUIRE(
        world::SpawnPrefabNow(
            WorldRef,
            world::PendingPrefabSpawn{
                .Prefab = core::PrefabPath("game://prefabs/post.prefab.json"),
                .RootUuid = core::Uuid::NewRandom()
            }
        )
    );
    REQUIRE(Engine.StepFrames(3) == 3);

    core::Result<core::Json> Built = Engine.BuildInputRecording();
    REQUIRE(Built);
    const core::Json Recording = *std::move(Built);
    REQUIRE(Recording["prefabs"].Contains("game://prefabs/post.prefab.json"));

    core::Result<core::Json> Started = Engine.StartReplay(Recording, -1.0);
    REQUIRE(Started);
    CHECK(core::ToCompactJsonText((*Started)["warnings"]).find("post.prefab.json") == std::string::npos);
    Engine.StopReplay();

    WritePrefab(2.0);
    WorldRef.GetPrefabs().Clear();
    Started = Engine.StartReplay(Recording, -1.0);
    REQUIRE(Started);
    const std::string Warnings = core::ToCompactJsonText((*Started)["warnings"]);
    CHECK(Warnings.find("post.prefab.json") != std::string::npos);
    CHECK(Warnings.find("changed") != std::string::npos);
    Engine.StopReplay();
    Engine.Shutdown();
}
