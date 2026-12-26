#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestAgentTools.h"
#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestValueOf.h"
#include "ThirdPersonSampleSession.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/anim/AnimationTuning.h"
#include "plana/core/Json.h"
#include "plana/gameplay/GameModule.h"
#include "plana/gameplay/GameState.h"
#include "plana/platform/InputActionMap.h"
#include "plana/platform/InputFrame.h"
#include "plana/runtime/InputTickLog.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/Sound.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

// The same input for the same frame index every time it is played.
void PlayFrames(runtime::Runtime& Engine, u64 FirstFrame, u64 Count) {
    for (u64 Index = FirstFrame; Index < FirstFrame + Count; ++Index) {
        platform::InputFrame Frame{};
        Frame.Tick = Index;
        Frame.DeltaSec = 1.0f / 60.0f;
        Frame.SetKeyDown(platform::KeyCode::KeyW, Index >= 10u);
        Frame.SetKeyDown(platform::KeyCode::LeftShift, Index >= 50u && Index < 90u);
        Frame.SetKeyDown(platform::KeyCode::Space, Index == 70u);
        Frame.MoveAxis = core::Vec2{Index >= 30u ? 0.4f : 0.0f, 0.0f};
        Engine.GetPlatform().InjectInput(Frame);
        REQUIRE(Engine.StepFrames(1) == 1u);
    }
}

core::Json Rewind(agent::AgentDispatcher& Dispatcher, f64 TimeSec) {
    core::Json Result;
    i32 ErrorCode = 0;
    std::string Error;
    const bool Ok = test::InvokeTool(Dispatcher, "sim_rewind", {{"time_sec", TimeSec}}, Result, ErrorCode, Error);
    INFO("sim_rewind " << TimeSec << " -> " << Error);
    REQUIRE(Ok);
    return Result;
}

[[nodiscard]] core::Vec4 CrateTint(const runtime::Runtime& Engine) {
    const world::World& World = Engine.GetWorld();
    const auto* const Override = World.TryGet<world::MaterialOverrideComponent>(World.FindEntityByName("Crate1"));
    return Override != nullptr ? Override->TintColor : core::Vec4{1.0f, 1.0f, 1.0f, 1.0f};
}

}  // namespace

TEST_CASE(
    "Input tick log finds the tick count of a game time, leaving out the paused ticks after it",
    "[runtime][rewind]"
) {
    runtime::InputTickLog Log;
    Log.Reset(0);
    const f64 TickSec = 1.0 / 60.0;
    platform::ResolvedInputActions Walk{};
    Walk.MoveVector = core::Vec2{0.0f, 1.0f};
    const platform::ResolvedInputActions Idle{};
    const std::vector<std::pair<const platform::ResolvedInputActions*, f64>> Ticks = {
        {&Walk, TickSec},
        {&Walk, TickSec},
        {&Walk, TickSec},
        {&Idle, 0.0},
        {&Walk, TickSec},
        {&Walk, TickSec},
        {&Idle, TickSec * 0.25},
    };
    for (const auto& [Actions, DeltaSec] : Ticks) {
        REQUIRE(Log.Append(*Actions, DeltaSec));
    }

    CHECK(Log.GetSimTimeSec(0) == 0.0);
    CHECK(Log.GetSimTimeSec(3) == Catch::Approx(3.0 * TickSec));
    CHECK(Log.GetSimTimeSec(4) == Catch::Approx(3.0 * TickSec));
    CHECK(Log.GetSimTimeSec(7) == Catch::Approx(5.25 * TickSec));
    CHECK(Log.GetSimTimeSec(100) == Catch::Approx(5.25 * TickSec));

    CHECK(Log.CountTicksForSimTime(0.0) == 0u);
    CHECK(Log.CountTicksForSimTime(TickSec) == 1u);
    CHECK(Log.CountTicksForSimTime(3.0 * TickSec) == 3u);
    CHECK(Log.CountTicksForSimTime(3.5 * TickSec) == 5u);
    CHECK(Log.CountTicksForSimTime(5.25 * TickSec) == 7u);
    CHECK(Log.CountTicksForSimTime(60.0) == 7u);
}

TEST_CASE("Stepping through a recorded play meets every tick, whatever its length", "[runtime][rewind]") {
    runtime::InputTickLog Log;
    Log.Reset(0);
    const platform::ResolvedInputActions Idle{};
    for (const f64 TickSec : {0.25, 0.25, 0.5, 0.5}) {
        REQUIRE(Log.Append(Idle, TickSec));
    }
    CHECK(Log.FindPreviousTickSec(1.5) == Catch::Approx(1.0));
    CHECK(Log.FindPreviousTickSec(1.0) == Catch::Approx(0.5));
    CHECK(Log.FindPreviousTickSec(0.5) == Catch::Approx(0.25));
    CHECK(Log.FindPreviousTickSec(0.25) == Catch::Approx(0.0));
    CHECK(Log.FindPreviousTickSec(0.0) == Catch::Approx(0.0));
    CHECK(test::ValueOf(Log.FindNextTickSec(0.0)) == Catch::Approx(0.25));
    CHECK(test::ValueOf(Log.FindNextTickSec(0.5)) == Catch::Approx(1.0));
    CHECK(test::ValueOf(Log.FindNextTickSec(1.0)) == Catch::Approx(1.5));
    CHECK_FALSE(Log.FindNextTickSec(1.5).has_value());
}

TEST_CASE("Input tick log lists when each action was held or pressed, in game time", "[runtime][rewind]") {
    runtime::InputTickLog Log;
    Log.Reset(0);
    const f64 TickSec = 1.0 / 60.0;
    platform::ResolvedInputActions Walk{};
    Walk.MoveVector = core::Vec2{0.0f, 1.0f};
    platform::ResolvedInputActions WalkFire = Walk;
    WalkFire.ActionDown["fire"_id] = true;
    platform::ResolvedInputActions Fire{};
    Fire.ActionDown["fire"_id] = true;
    platform::ResolvedInputActions Jump{};
    Jump.ActionPressed["jump"_id] = true;
    const platform::ResolvedInputActions Idle{};
    const std::vector<std::pair<const platform::ResolvedInputActions*, f64>> Ticks = {
        {&Walk, TickSec},
        {&WalkFire, TickSec},
        {&Fire, 0.0},
        {&Fire, TickSec},
        {&Idle, TickSec},
        {&Jump, TickSec},
        {&Idle, TickSec},
    };
    for (const auto& [Actions, DeltaSec] : Ticks) {
        REQUIRE(Log.Append(*Actions, DeltaSec));
    }

    const std::vector<runtime::InputActionSpan> Spans = Log.ListActionSpans();
    REQUIRE(Spans.size() == 3u);
    CHECK(Spans[0].Action == "move"_id);
    CHECK(Spans[0].StartSec == 0.0);
    CHECK(Spans[0].EndSec == Catch::Approx(2.0 * TickSec));
    CHECK(Spans[1].Action == "fire"_id);
    CHECK(Spans[1].StartSec == Catch::Approx(TickSec));
    CHECK(Spans[1].EndSec == Catch::Approx(3.0 * TickSec));
    CHECK(Spans[2].Action == "jump"_id);
    CHECK(Spans[2].StartSec == Catch::Approx(4.0 * TickSec));
    CHECK(Spans[2].EndSec == Spans[2].StartSec);
}

TEST_CASE(
    "Rewind puts the simulation back at an earlier moment, and the same input then ends the same",
    "[runtime][replay][rewind][agent][slow]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    test::ThirdPersonSampleSession Session(test::SampleSessionStart::BeforeFirstTick);
    REQUIRE(Session.Initialized);
    runtime::Runtime& Engine = Session.Engine;
    agent::EditorCommandRegistry Commands(Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    const f64 TickSec = Engine.GetConfig().GetFixedTimestepSec();

    core::Json Patched;
    i32 ErrorCode = 0;
    std::string Error;
    REQUIRE(
        test::InvokeTool(
            Dispatcher,
            "entity_patch",
            {{"uuid", test::UuidOfNamed(Engine.GetWorld(), "Crate1")},
             {"components", {{"MaterialOverride", {{"tint_color", {0.8f, 0.4f, 0.2f, 1.0f}}}}}}},
            Patched,
            ErrorCode,
            Error
        )
    );
    const core::Vec4 Tint = CrateTint(Engine);
    const usize EditedEntities = Engine.GetSceneEdits().GetEntityCount();
    REQUIRE(EditedEntities > 0u);

    PlayFrames(Engine, 0, 60);
    const std::string HashAt60 = Engine.ComputeSimulationStateHash();
    PlayFrames(Engine, 60, 60);
    const std::string HashAt120 = Engine.ComputeSimulationStateHash();
    REQUIRE(HashAt60 != HashAt120);
    CHECK(Engine.GetRewindTimeline().LengthSec == Catch::Approx(120.0 * TickSec));
    const runtime::RecordedPlay Played = Engine.DescribeRecordedPlay();
    CHECK(Played.LengthSec == Catch::Approx(120.0 * TickSec));
    CHECK_FALSE(Played.Inputs.empty());

    const core::Json Back = Rewind(Dispatcher, 60.0 * TickSec);
    CHECK(test::ValueOf(Back["time_sec"].AsF64()) == Catch::Approx(60.0 * TickSec));
    CHECK(test::ValueOf(Back["length_sec"].AsF64()) == Catch::Approx(120.0 * TickSec));
    CHECK(Engine.IsSimulationPaused());
    CHECK_FALSE(Engine.GetRewindTimeline().Seeking);
    CHECK(Engine.ComputeSimulationStateHash() == HashAt60);
    CHECK(Engine.GetSceneEdits().GetEntityCount() == EditedEntities);
    CHECK(CrateTint(Engine) == Tint);
    // The timeline still holds the whole play while the playhead is in its middle.
    const runtime::RecordedPlay Kept = Engine.DescribeRecordedPlay();
    CHECK(Kept.LengthSec == Played.LengthSec);
    CHECK(Kept.Inputs.size() == Played.Inputs.size());

    // Paused frames do not drop the later moments: forward again to where play stopped.
    REQUIRE(Engine.StepFrames(3) == 3u);
    Rewind(Dispatcher, 120.0 * TickSec);
    CHECK(Engine.ComputeSimulationStateHash() == HashAt120);

    // Back to the start: the scene as it opened, with the unsaved edit.
    Rewind(Dispatcher, 0.0);
    CHECK(Engine.GetRewindTimeline().CurrentSec == 0.0);
    CHECK(CrateTint(Engine) == Tint);

    // Playing the same input on from an earlier moment ends where the first play ended.
    Rewind(Dispatcher, 60.0 * TickSec);
    Engine.SetSimulationPaused(false);
    PlayFrames(Engine, 60, 60);
    CHECK(Engine.ComputeSimulationStateHash() == HashAt120);

    // That play replaced what came after the moment rewound to, and a second rewind goes back over it the same way.
    Rewind(Dispatcher, 30.0 * TickSec);
    Engine.SetSimulationPaused(false);
    PlayFrames(Engine, 200, 10);
    CHECK(Engine.GetRewindTimeline().LengthSec == Catch::Approx(40.0 * TickSec));
    const std::string BranchHash = Engine.ComputeSimulationStateHash();
    Rewind(Dispatcher, 35.0 * TickSec);
    Rewind(Dispatcher, 40.0 * TickSec);
    CHECK(Engine.ComputeSimulationStateHash() == BranchHash);
    CHECK(CrateTint(Engine) == Tint);
}

TEST_CASE("Rewind refuses before any game time has passed", "[runtime][rewind][agent]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    test::ThirdPersonSampleSession Session(test::SampleSessionStart::BeforeFirstTick);
    REQUIRE(Session.Initialized);
    agent::EditorCommandRegistry Commands(Session.Engine);
    agent::AgentDispatcher Dispatcher(Commands, "test");
    Session.Engine.SetSimulationPaused(true);
    REQUIRE(Session.Engine.StepFrames(2) == 2u);

    core::Json Result;
    i32 ErrorCode = 0;
    std::string Error;
    CHECK_FALSE(test::InvokeTool(Dispatcher, "sim_rewind", {{"time_sec", 0.0}}, Result, ErrorCode, Error));
    CHECK(Error.find("nothing to rewind") != std::string::npos);
    CHECK(Session.Engine.GetRewindTimeline().LengthSec == 0.0);
}

TEST_CASE(
    "Rewind replays from the nearest keyframe and ends where replaying from the scene start ends",
    "[runtime][replay][rewind][snapshot][slow]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    test::ThirdPersonSampleSession Session(test::SampleSessionStart::BeforeFirstTick);
    REQUIRE(Session.Initialized);
    runtime::Runtime& Engine = Session.Engine;
    const f64 TickSec = Engine.GetConfig().GetFixedTimestepSec();
    const auto RewindTo = [&](f64 TimeSec) {
        core::Result<core::Json> Started = Engine.RewindTo(TimeSec);
        REQUIRE(Started);
        for (i32 Frame = 0; Frame < 1000 && Engine.GetRewindTimeline().Seeking; ++Frame) {
            REQUIRE(Engine.StepFrames(1) == 1u);
        }
        REQUIRE_FALSE(Engine.GetRewindTimeline().Seeking);
        return *std::move(Started);
    };

    PlayFrames(Engine, 0, 300);
    const std::string HashAt300 = Engine.ComputeSimulationStateHash();
    PlayFrames(Engine, 300, 150);
    const std::string HashAt450 = Engine.ComputeSimulationStateHash();
    PlayFrames(Engine, 450, 150);
    const std::string HashAt600 = Engine.ComputeSimulationStateHash();

    const core::Json Back = RewindTo(450.0 * TickSec);
    const f64 FromSec = test::ValueOf(Back["from_keyframe_sec"].AsF64());
    CHECK(FromSec > 300.0 * TickSec);
    CHECK(FromSec <= 450.0 * TickSec);
    CHECK(test::ValueOf(Back["tick_count"].AsU64()) < 150u);
    CHECK(Engine.ComputeSimulationStateHash() == HashAt450);

    RewindTo(300.0 * TickSec);
    CHECK(Engine.ComputeSimulationStateHash() == HashAt300);
    RewindTo(600.0 * TickSec);
    CHECK(Engine.ComputeSimulationStateHash() == HashAt600);

    // Playing on from a restored keyframe reads only what the keyframe put back.
    RewindTo(300.0 * TickSec);
    Engine.SetSimulationPaused(false);
    PlayFrames(Engine, 300, 300);
    CHECK(Engine.ComputeSimulationStateHash() == HashAt600);

    const core::Json BackAgain = RewindTo(450.0 * TickSec);
    CHECK(test::ValueOf(BackAgain["from_keyframe_sec"].AsF64()) > 300.0 * TickSec);
    CHECK(Engine.ComputeSimulationStateHash() == HashAt450);

    // A moment before the first keyframe loads the scene again; the keyframes still work after it.
    CHECK_FALSE(RewindTo(2.0 * TickSec).Contains("from_keyframe_sec"));
    CHECK(RewindTo(450.0 * TickSec).Contains("from_keyframe_sec"));
    CHECK(Engine.ComputeSimulationStateHash() == HashAt450);
    RewindTo(600.0 * TickSec);
    CHECK(Engine.ComputeSimulationStateHash() == HashAt600);
}

TEST_CASE(
    "Without keyframes rewind replays from the scene start and ends at the same state",
    "[runtime][replay][rewind][snapshot][slow]"
) {
    const test::ScopedConsoleSilence ConsoleSilence;
    const auto RewindAfterPlay = [](runtime::InputRecordingMode Recording) {
        test::ThirdPersonSampleSession Session(test::SampleSessionStart::BeforeFirstTick, Recording);
        REQUIRE(Session.Initialized);
        runtime::Runtime& Engine = Session.Engine;
        PlayFrames(Engine, 0, 240);
        core::Result<core::Json> Started = Engine.RewindTo(200.0 * Engine.GetConfig().GetFixedTimestepSec());
        REQUIRE(Started);
        for (i32 Frame = 0; Frame < 1000 && Engine.GetRewindTimeline().Seeking; ++Frame) {
            REQUIRE(Engine.StepFrames(1) == 1u);
        }
        CHECK(Started->Contains("from_keyframe_sec") == (Recording == runtime::InputRecordingMode::InputAndKeyframes));
        return Engine.ComputeSimulationStateHash();
    };
    CHECK(
        RewindAfterPlay(runtime::InputRecordingMode::InputOnly) ==
        RewindAfterPlay(runtime::InputRecordingMode::InputAndKeyframes)
    );
}

TEST_CASE("Rewind puts back when an ambient sound plays next", "[runtime][rewind][snapshot][audio]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-rewind-ambient");
    Config.InputRecording = runtime::InputRecordingMode::InputAndKeyframes;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    world::World& World = Engine.GetWorld();
    const world::EntityId Pipe = World.Spawn("Pipe");
    World.AddOrReplace<world::TransformComponent>(Pipe);
    World.AddOrReplace<world::AmbientSoundComponent>(Pipe) = world::AmbientSoundComponent{
        .Cue = core::SoundCuePath("engine://audio/blip.soundcue.json"),
        .Looping = false,
        .MinIntervalSec = 0.3f,
        .MaxIntervalSec = 1.5f,
    };
    const auto WaitSec = [&] {
        return test::ValueOf(std::as_const(World).Get<world::AmbientSoundRuntimeComponent>(Pipe).WaitSec);
    };
    REQUIRE(Engine.StepFrames(200) == 200u);
    const f32 WaitAt200 = WaitSec();
    REQUIRE(Engine.StepFrames(100) == 100u);
    const f32 WaitAt300 = WaitSec();

    const core::Result<core::Json> Started = Engine.RewindTo(200.0 * Engine.GetConfig().GetFixedTimestepSec());
    REQUIRE(Started);
    REQUIRE(Started->Contains("from_keyframe_sec"));
    for (i32 Frame = 0; Frame < 1000 && Engine.GetRewindTimeline().Seeking; ++Frame) {
        REQUIRE(Engine.StepFrames(1) == 1u);
    }
    CHECK(WaitSec() == WaitAt200);
    Engine.SetSimulationPaused(false);
    REQUIRE(Engine.StepFrames(100) == 100u);
    CHECK(WaitSec() == WaitAt300);
}

TEST_CASE("Rewind past the limit of the recording names the part that was recorded", "[runtime][rewind][slow]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-rewind-full-log");
    Config.Project.FixedTickHz = 10;
    Config.DeterministicFrameDeltaSec = 0.5;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    constexpr u64 FramesOfAnHour = 7200;
    REQUIRE(Engine.StepFrames(FramesOfAnHour + 10u) == FramesOfAnHour + 10u);
    CHECK(Engine.GetRewindTimeline().CurrentSec == Catch::Approx(3605.0));
    Engine.SetSimulationPaused(true);

    const core::Result<core::Json> TooLate = Engine.RewindTo(3604.0);
    REQUIRE_FALSE(TooLate);
    CHECK(TooLate.error().Message.contains("only the first 3600"));
    CHECK(Engine.GetRewindTimeline().CurrentSec == Catch::Approx(3605.0));
    CHECK(Engine.RewindTo(1.0));
}

namespace {

enum class RoundState : u8 { First, Second };

class RoundModule final : public gameplay::IGameModule {
public:
    [[nodiscard]] std::string_view GetName() const noexcept override {
        return "round_test";
    }

    void OnRegisterComponents(gameplay::GameComponentRegistrar& Components) override {
        Components.RegisterGameState(RoundState::First);
    }
};

}  // namespace

TEST_CASE("Rewind to the first tick keeps the state the scene was loaded with", "[runtime][replay][rewind]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    RoundModule Module;
    runtime::RuntimeConfig Config =
        test::MakeHeadlessConfig("plana-rewind-first-tick", "engine://scenes/default_sandbox.scene.json");
    Config.DeterministicClock = true;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config, &Module));
    const world::World& World = Engine.GetWorld();
    const core::StringId Second = gameplay::GameStateName(RoundState::Second);
    REQUIRE(Engine.StepFrames(5) == 5u);
    Engine.GetWorld().SendRequest(gameplay::SceneLoadRequest{.NextState = Second});
    REQUIRE(Engine.StepFrames(10) == 10u);
    REQUIRE(World.TryGetResource<gameplay::GameStateResource>()->Current == Second);

    REQUIRE(Engine.RewindTo(0.0));
    for (i32 Frame = 0; Frame < 1000 && Engine.GetRewindTimeline().Seeking; ++Frame) {
        REQUIRE(Engine.StepFrame());
    }
    REQUIRE_FALSE(Engine.GetRewindTimeline().Seeking);
    Engine.SetSimulationPaused(false);
    REQUIRE(Engine.StepFrames(5) == 5u);
    CHECK(World.TryGetResource<gameplay::GameStateResource>()->Current == Second);
}

TEST_CASE("A rewind replays with the tuning of that time and ends with the live tuning", "[runtime][rewind][tuning]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const auto Recording =
        GENERATE(runtime::InputRecordingMode::InputOnly, runtime::InputRecordingMode::InputAndKeyframes);
    test::ThirdPersonSampleSession Session(test::SampleSessionStart::BeforeFirstTick, Recording);
    REQUIRE(Session.Initialized);
    runtime::Runtime& Engine = Session.Engine;
    const f64 TickSec = Engine.GetConfig().GetFixedTimestepSec();
    const auto Tuning = [&Engine] {
        return Engine.GetWorld().GetTuning<anim::AnimationTuningParams>();
    };
    const auto SetDistance = [&Engine](f32 Meters) {
        REQUIRE(Engine.PatchTuning("animation", core::Json{{"lod_half_rate_distance_m", Meters}}));
    };
    const auto Seek = [&Engine] {
        for (i32 Frame = 0; Frame < 1000 && Engine.GetRewindTimeline().Seeking; ++Frame) {
            REQUIRE(Engine.StepFrames(1) == 1u);
        }
        REQUIRE_FALSE(Engine.GetRewindTimeline().Seeking);
    };
    const f32 StartDistance = Tuning().LodHalfRateDistanceM;
    PlayFrames(Engine, 0, 240);
    SetDistance(33.0f);
    PlayFrames(Engine, 240, 60);

    REQUIRE(Engine.RewindTo(200.0 * TickSec));
    CHECK(Tuning().LodHalfRateDistanceM == StartDistance);
    SECTION("after the last replayed tick") {
        Seek();
        CHECK(Tuning().LodHalfRateDistanceM == 33.0f);
    }
    SECTION("after a second rewind that starts before the first one ends") {
        REQUIRE(Engine.RewindTo(100.0 * TickSec));
        CHECK(Tuning().LodHalfRateDistanceM == StartDistance);
        Seek();
        CHECK(Tuning().LodHalfRateDistanceM == 33.0f);
    }
    SECTION("after a rewind that is stopped") {
        Engine.StopReplay();
        CHECK(Tuning().LodHalfRateDistanceM == 33.0f);
    }
    SECTION("with a change made while the rewind runs") {
        const f32 Quarter = Tuning().LodQuarterRateDistanceM + 5.0f;
        REQUIRE(Engine.PatchTuning("animation", core::Json{{"lod_quarter_rate_distance_m", Quarter}}));
        Seek();
        CHECK(Tuning().LodHalfRateDistanceM == 33.0f);
        CHECK(Tuning().LodQuarterRateDistanceM == Quarter);
    }
    SECTION("in the recording that goes on from there") {
        Seek();
        const core::Result<core::Json> Built = Engine.BuildInputRecording();
        REQUIRE(Built);
        const core::Json& Changes = (*Built)["repeated_changes"];
        REQUIRE(Changes.Size() == 1u);
        CHECK(Changes[0]["tick"] == 200u);
    }
}
