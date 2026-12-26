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
    CHECK(Json[0]["Count"] == 3);
    CHECK(Json[0]["Down"] == core::Json{"sprint"});
    CHECK_FALSE(Json[0].Contains("SimDeltaSec"));
    CHECK_FALSE(Json[0].Contains("Context"));
    CHECK(Json[1]["Context"] == "Vehicle");
    CHECK(Json[1]["UiOverlay"] == true);
    CHECK_FALSE(Json[0].Contains("WindowFocused"));
    CHECK(Json[1]["WindowFocused"] == false);
    CHECK(Json[1]["Pressed"] == core::Json{"jump"});
    CHECK(Json[1]["Released"] == core::Json{"sprint"});
    CHECK_FALSE(Json[0].Contains("Pointer"));
    CHECK(Json[1]["SimDeltaSec"] == 0.0);
    CHECK(Json[2] == core::Json{{"Count", 2}});
    CHECK(Json[3]["Move"].IsArray());
    CHECK(Json[3].Contains("SimDeltaSec"));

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
        CHECK(ErrorForText("[1]").find("Ticks[0]") != std::string::npos);
        CHECK(ErrorForText(R"([{"Count": 1, "jump": true}])").find("unknown key") != std::string::npos);
        CHECK(ErrorForText(R"([{"Count": 0}])").find("Count") != std::string::npos);
        CHECK(ErrorForText(R"([{"Count": 1, "SimDeltaSec": -1.0}])").find("SimDeltaSec") != std::string::npos);
        CHECK(ErrorForText(R"([{"Count": 1, "UiOverlay": 1}])").find("UiOverlay") != std::string::npos);
        CHECK(ErrorForText(R"([{"Count": 1, "Move": [1.0]}])").find("Move") != std::string::npos);
        CHECK(ErrorForText(R"([{"Count": 1, "Look": "left"}])").find("Look") != std::string::npos);
        CHECK(ErrorForText(R"([{"Count": 1, "Down": [1]}])").find("Down") != std::string::npos);
        CHECK(ErrorForText(R"([{"Count": 1, "Pressed": "jump"}])").find("Pressed") != std::string::npos);
        CHECK(
            ErrorForText(R"([{"Count": 1, "Pointer": {"Pixels": [1.0, 2.0]}}])").find("RayOrigin") != std::string::npos
        );
        CHECK(ErrorForText(R"([{"Count": 1, "Axes": [1.0]}])").find("Axes") != std::string::npos);
        CHECK(ErrorForText(R"([{"Count": 1, "Axes": {"throttle": "full"}}])").find("throttle") != std::string::npos);

        runtime::InputTickLog Script;
        REQUIRE(Script.FromJson(
            plana::test::ParseJsonText(R"([{"Count": 120, "Move": [0.0, 1.0]}, {"Count": 1, "Pressed": ["jump"]}])"),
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
            InvokeError(Dispatcher, "replay_save", {{"Path", File.Logical}}).find("nothing recorded") !=
            std::string::npos
        );
        const world::EntityId Crate = Session.Engine.GetWorld().FindEntityByName("Crate1");
        REQUIRE(Crate.IsValid());
        Invoke(
            Dispatcher,
            "entity_patch",
            {{"Uuid", test::UuidOfNamed(Session.Engine.GetWorld(), "Crate1")},
             {"Components", {{"MaterialOverride", {{"TintColor", {0.8f, 0.4f, 0.2f, 1.0f}}}}}}}
        );

        PlayScript(Session.Engine, Frames);
        const core::Json Status = Invoke(Dispatcher, "replay_inspect", core::Json::MakeObject());
        CHECK(Status["Phase"] == "idle");
        CHECK(Status["Recording"]["TickCount"] == Frames);
        CHECK(Status["Recording"]["UnrepeatedChanges"].IsEmpty());

        CHECK(
            InvokeError(Dispatcher, "replay_save", {{"Path", "capture/replays/x.json"}}).find(".replay.json") !=
            std::string::npos
        );
        CHECK(
            InvokeError(Dispatcher, "replay_save", {{"Path", "C:/x.replay.json"}}).find("writable") != std::string::npos
        );
        Saved = Invoke(Dispatcher, "replay_save", {{"Path", File.Logical}});
        CHECK(Saved["TickCount"] == Frames);
        CHECK(Saved["ScenePath"] == "game://scenes/third_person_sample.scene.json");
        CHECK(Saved["Truncated"] == false);
        RecordedHash = *Saved["EndStateHash"].AsString();
        CHECK(RecordedHash == Session.Engine.ComputeSimulationStateHash());
        CHECK(RecordedHash.starts_with("fnv1a64:"));
        const core::Result<std::string> RecordingRead = Session.Engine.GetVfs().ReadText(File.Logical);
        REQUIRE(RecordingRead);
        RecordingText = *RecordingRead;

        const core::Json Recording = plana::test::ParseJsonText(RecordingText);
        CHECK(Recording["SchemaVersion"] == 4);
        CHECK(Recording["Ticks"].IsArray());
        CHECK(Recording["Tuning"].Contains("animation"));
        CHECK(Recording["StartScene"]["Entities"].IsArray());
        const std::string CrateUuid = test::UuidOfNamed(Session.Engine.GetWorld(), "Crate1");
        const core::Result<world::SceneEditSet> InstanceEdits =
            world::SceneEditSet::FromJson(Recording["StartInstanceEdits"]);
        REQUIRE(InstanceEdits);
        const auto* const CrateEdits = InstanceEdits->FindEntityEdits(test::ValueOf(core::Uuid::Parse(CrateUuid)));
        REQUIRE(CrateEdits != nullptr);
        CHECK(CrateEdits->ChangedFields.contains("MaterialOverride"));

        PlayScript(Session.Engine, 30);
        CHECK(Session.Engine.ComputeSimulationStateHash() != RecordedHash);
        const core::Json Played = Invoke(Dispatcher, "replay_play", {{"Path", File.Logical}, {"RunToEnd", true}});
        CHECK(Played["TickCount"] == Frames);
        CHECK(Played["Warnings"].IsEmpty());
        CHECK(Played["Status"]["Phase"] == "finished");
        CHECK(Played["Status"]["Result"]["Matches"] == true);
        CHECK(Session.Engine.ComputeSimulationStateHash() == RecordedHash);
        CHECK(Session.Engine.IsSimulationPaused());
        REQUIRE(Saved["StartTick"].IsNumber());
        CHECK(Session.Engine.GetStats().SimTicksExecuted == test::ValueOf(Saved["StartTick"].AsU64()) + Frames);

        Session.Engine.SetSimulationPaused(false);
        const core::Json Watched = Invoke(Dispatcher, "replay_play", {{"Path", File.Logical}, {"WatchLastSec", 0.5}});
        REQUIRE(Watched["StartTick"].IsNumber());
        CHECK(Watched["WatchFromTick"] == test::ValueOf(Watched["StartTick"].AsU64()) + Frames - 30u);
        CHECK(Session.Engine.IsReplayActive());
        REQUIRE(Session.Engine.StepFrame());
        CHECK(Invoke(Dispatcher, "replay_inspect", core::Json::MakeObject())["Tick"] == Frames - 30u);
        Session.Engine.SetSimulationPaused(true);
        REQUIRE(Session.Engine.StepFrame());
        CHECK(Invoke(Dispatcher, "replay_inspect", core::Json::MakeObject())["Tick"] == Frames - 30u);
        Session.Engine.RequestSimulationStep(1);
        REQUIRE(Session.Engine.StepFrame());
        CHECK(Invoke(Dispatcher, "replay_inspect", core::Json::MakeObject())["Tick"] == Frames - 29u);
        Session.Engine.SetSimulationPaused(false);
        Session.Engine.StepFrames(40);
        const core::Json Finished = Invoke(Dispatcher, "replay_inspect", core::Json::MakeObject());
        CHECK(Finished["Phase"] == "finished");
        CHECK(Finished["Result"]["Matches"] == true);

        Session.Engine.SetSimulationPaused(false);
        Invoke(Dispatcher, "replay_play", {{"Path", File.Logical}});
        CHECK(Invoke(Dispatcher, "replay_stop", core::Json::MakeObject())["Stopped"] == true);
        CHECK_FALSE(Session.Engine.IsReplayActive());
        CHECK(Invoke(Dispatcher, "replay_inspect", core::Json::MakeObject())["Phase"] == "stopped");
        CHECK(Invoke(Dispatcher, "replay_stop", core::Json::MakeObject())["Stopped"] == false);

        CHECK(
            InvokeError(Dispatcher, "replay_play", {{"Path", File.Logical}, {"RunToEnd", true}, {"WatchLastSec", 1.0}})
                .find("not both") != std::string::npos
        );
        CHECK(
            InvokeError(Dispatcher, "replay_play", {{"Path", "capture/replays/missing.replay.json"}})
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
        const core::Json Played = Invoke(Dispatcher, "replay_play", {{"Path", File.Logical}, {"RunToEnd", true}});
        CHECK(Played["Status"]["Result"]["Matches"] == true);
        CHECK(Played["Status"]["Result"]["ActualStateHash"] == RecordedHash);

        const core::Json Resaved = Invoke(Dispatcher, "replay_save", {{"Path", File.Logical}});
        CHECK(Resaved["EndStateHash"] == RecordedHash);
        CHECK(Resaved["TickCount"] == Frames);
        const core::Result<std::string> ResavedText = Session.Engine.GetVfs().ReadText(File.Logical);
        REQUIRE(ResavedText);
        CHECK(
            plana::test::ParseJsonText(*ResavedText)["StartInstanceEdits"] ==
            plana::test::ParseJsonText(RecordingText)["StartInstanceEdits"]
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
    CHECK((*Recording)["TickCount"] == Frames);
    REQUIRE(Engine.StartReplay(*Recording, -1.0));
    REQUIRE(Engine.StepFrames(Frames) == Frames);
    CHECK(Engine.InspectReplay()["Result"]["Matches"] == true);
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
        CHECK(Engine.InspectReplay()["Result"]["Matches"] == true);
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
        REQUIRE(Engine.PatchTuning("animation", core::Json{{"LodHalfRateDistanceM", 12.0}}));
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

    CHECK(plana::test::ValueOf(Recorded.Engine.BuildInputRecording())["TickCount"] == Frames);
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
    REQUIRE(Engine.PatchTuning("animation", core::Json{{"LodHalfRateDistanceM", StartDistance + 12.0}}));
    PlayScript(Engine, 10);
    core::Result<core::Json> Built = Engine.BuildInputRecording();
    REQUIRE(Built);
    const core::Json Recording = *std::move(Built);
    REQUIRE(Recording["RepeatedChanges"].Size() == 1u);
    CHECK(Recording["RepeatedChanges"][0]["Tick"] == 10u);

    REQUIRE(Engine.PatchTuning("animation", core::Json{{"LodHalfRateDistanceM", StartDistance + 30.0}}));
    REQUIRE(Engine.StartReplay(Recording, -1.0));
    CHECK(Distance() == StartDistance);
    for (u32 Frame = 0; Frame < 200 && Engine.IsReplayActive(); ++Frame) {
        REQUIRE(Engine.StepFrame());
        const u64 NextTick = Engine.InspectReplay()["Tick"].AsU64().value_or(0);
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
    Broken["RepeatedChanges"] = "none";
    CHECK(plana::test::FailureMessage(Engine.StartReplay(Broken, -1.0)).find("RepeatedChanges") != std::string::npos);
    Broken = Recording;
    Broken["StartScene"] = core::Json{{"Entities", "none"}};
    CHECK_FALSE(Engine.StartReplay(Broken, -1.0));
    CHECK(Distance() == StartDistance + 12.0f);
}

TEST_CASE("Replay sends the requests sent from outside again at their ticks", "[runtime][replay][slow]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    test::ThirdPersonSampleSession Session(test::SampleSessionStart::BeforeFirstTick);
    REQUIRE(Session.Initialized);
    runtime::Runtime& Engine = Session.Engine;
    const core::Json Teleport{
        {"Target", test::UuidOfNamed(Engine.GetWorld(), "PlayerMannequin")},
        {"Position", {2.0, 1.0, -3.0}},
    };

    PlayScript(Engine, 10);
    REQUIRE(Engine.SendRecordedRequest("TeleportRequest", Teleport));
    PlayScript(Engine, 10);
    core::Result<core::Json> Built = Engine.BuildInputRecording();
    REQUIRE(Built);
    const core::Json Recording = *std::move(Built);
    REQUIRE(Recording["RepeatedChanges"].Size() == 1u);
    CHECK(Recording["RepeatedChanges"][0]["Tick"] == 10u);
    CHECK(Recording["RepeatedChanges"][0]["Request"] == "TeleportRequest");
    CHECK(Recording["UnrepeatedChanges"].IsEmpty());

    REQUIRE(Engine.StartReplay(Recording, -1.0));
    for (u32 Frame = 0; Frame < 200 && Engine.IsReplayActive(); ++Frame) {
        REQUIRE(Engine.StepFrame());
    }
    CHECK(Engine.InspectReplay()["Result"]["Matches"] == true);

    platform::ResolvedInputActions SecondPlayer{};
    SecondPlayer.MoveVector = core::Vec2{0.0f, 1.0f};
    REQUIRE(Engine.SubmitPlayerInput(1u, SecondPlayer));
    PlayScript(Engine, 1);
    Built = Engine.BuildInputRecording();
    REQUIRE(Built);
    const core::Json& Unrepeated = (*Built)["UnrepeatedChanges"];
    REQUIRE(Unrepeated.Size() == 1u);
    CHECK(Unrepeated[0]["Change"] == "player_input");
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
    const core::Json& Changes = Recording["UnrepeatedChanges"];
    REQUIRE(Changes.Size() == 1u);
    CHECK(Changes[0]["Change"] == "scene_edit");
    REQUIRE(Recording["StartTick"].IsNumber());
    CHECK(Changes[0]["Tick"] == test::ValueOf(Recording["StartTick"].AsU64()) + 10u);
    REQUIRE(Recording["RepeatedChanges"].Size() == 1u);
    CHECK(Recording["RepeatedChanges"][0]["Domain"] == "animation");

    core::Result<core::Json> Started = Engine.StartReplay(Recording, -1.0);
    REQUIRE(Started);
    core::Json Result = *std::move(Started);
    CHECK_FALSE(Result["Warnings"].IsEmpty());
    CHECK(Result["WatchFromTick"] == Result["StartTick"]);
    Engine.StopReplay();

    const auto RefusalFor = [&](const core::Json& File) {
        return plana::test::FailureMessage(Engine.StartReplay(File, -1.0));
    };
    CHECK(RefusalFor(core::Json::MakeArray()).find("JSON object") != std::string::npos);
    core::Json Broken = Recording;
    Broken.Erase("StartScene");
    CHECK(RefusalFor(Broken).find("StartScene") != std::string::npos);
    Broken = Recording;
    Broken["SchemaVersion"] = 99;
    CHECK(RefusalFor(Broken).find("SchemaVersion 99") != std::string::npos);
    Broken = Recording;
    Broken["FixedTimestepSec"] = 0.01;
    CHECK(RefusalFor(Broken).find("same tick rate") != std::string::npos);
    Broken = Recording;
    Broken["Ticks"] = core::Json::MakeArray();
    CHECK(RefusalFor(Broken).find("no ticks") != std::string::npos);
    Broken = Recording;
    Broken["Ticks"] = plana::test::ParseJsonText(R"([{"Count": 0}])");
    CHECK(RefusalFor(Broken).find("Ticks[0].Count") != std::string::npos);
    Broken = Recording;
    Broken.Erase("StartInstanceEdits");
    CHECK(RefusalFor(Broken).find("StartInstanceEdits") != std::string::npos);
    Broken = Recording;
    Broken["StartInstanceEdits"] = plana::test::ParseJsonText(
        R"({"Entities": [{"Uuid": "00000000-0000-4000-8000-0000000000ff", "RemovedComponents": ["Mesh"]}]})"
    );
    CHECK(RefusalFor(Broken).find("is not in the scene") != std::string::npos);
    Broken = Recording;
    Broken["StartScene"] = core::Json{{"Entities", "none"}};
    CHECK(RefusalFor(Broken).find("StartScene") != std::string::npos);

    core::Json Foreign = Recording;
    Foreign["Tuning"]["no_such_domain"] = core::Json::MakeObject();
    Foreign["GameModule"] = "other_game";
    Foreign["Prefabs"] = {{"game://prefabs/no_such.prefab.json", "0000000000000000"}};
    Started = Engine.StartReplay(Foreign, 0.0);
    REQUIRE(Started);
    Result = *std::move(Started);
    const std::string Warnings = core::ToCompactJsonText(Result["Warnings"]);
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
            {"SchemaVersion", 5},
            {"Entities",
             core::Json::MakeArray({{
                 {"Uuid", "6a1b2c3d-4e5f-4a6b-8c7d-9e0f1a2b3c4d"},
                 {"Name", "Post"},
                 {"Components", {{"Transform", {{"Position", {0.0, Height, 0.0}}}}}},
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
    REQUIRE(Recording["Prefabs"].Contains("game://prefabs/post.prefab.json"));

    core::Result<core::Json> Started = Engine.StartReplay(Recording, -1.0);
    REQUIRE(Started);
    CHECK(core::ToCompactJsonText((*Started)["Warnings"]).find("post.prefab.json") == std::string::npos);
    Engine.StopReplay();

    WritePrefab(2.0);
    WorldRef.GetPrefabs().Clear();
    Started = Engine.StartReplay(Recording, -1.0);
    REQUIRE(Started);
    const std::string Warnings = core::ToCompactJsonText((*Started)["Warnings"]);
    CHECK(Warnings.find("post.prefab.json") != std::string::npos);
    CHECK(Warnings.find("changed") != std::string::npos);
    Engine.StopReplay();
    Engine.Shutdown();
}
