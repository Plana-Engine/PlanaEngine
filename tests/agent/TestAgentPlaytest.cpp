#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cmath>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestPlayerJoin.h"
#include "TestRuntimeConfig.h"
#include "TestValueOf.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/gameplay/GameModule.h"
#include "plana/games/first_person_sample/FirstPersonSampleModule.h"
#include "plana/games/horror_sample/HorrorSampleModule.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace {

class PlaytestSession final {
public:
    PlaytestSession(plana::gameplay::IGameModule& Module, std::string_view Scene, plana::f64 FrameSec = 0.0) {
        plana::runtime::RuntimeConfig Config = plana::test::MakeHeadlessConfig("plana-agent-playtest", Scene);
        Config.WorkerThreads = 2;
        Config.DeterministicFrameDeltaSec = FrameSec;
        Initialized = Engine.Initialize(Config, &Module).has_value();
        if (Initialized) {
            plana::test::StepJoinTick(Engine);
        }
    }
    ~PlaytestSession() {
        Engine.Shutdown();
    }
    PlaytestSession(const PlaytestSession&) = delete;
    PlaytestSession& operator=(const PlaytestSession&) = delete;

    [[nodiscard]] plana::core::Json Run(std::string_view Path, plana::u32 Runs = 1u) {
        plana::agent::EditorCommandRegistry Commands(Engine);
        plana::agent::AgentDispatcher Dispatcher(Commands, "test");
        plana::core::Json Params{{"Path", Path}};
        if (Runs != 1u) {
            Params["Runs"] = Runs;
        }
        return Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", "playtest_run"},
            {"params", std::move(Params)},
        });
    }

    [[nodiscard]] plana::core::Json RunWritten(std::string_view Name, const plana::core::Json& Scenario) {
        const std::string Path = std::string("capture/playtest_tests/") + std::string(Name) + ".playtest.json";
        REQUIRE(Engine.GetVfs().WriteTextAtomic(Path, plana::core::ToCanonicalJsonText(Scenario)));
        return Run(Path);
    }

    plana::test::ScopedConsoleSilence Silence;
    plana::runtime::Runtime Engine;
    bool Initialized = false;
};

[[nodiscard]] plana::core::Json PlayerCrouchedCheck(bool Crouched) {
    return {
        {"Tool", "world_query"},
        {"Params", {{"Name", "PlayerMannequin"}}},
        {"Path", "/Entities/0/Components/CharacterControllerRuntime/UsingCrouchShape"},
        {"Equals", Crouched},
    };
}

}  // namespace

TEST_CASE("playtest_run: the Third Person Sample scenario hops onto the higher block", "[agent][playtest]") {
    using namespace plana;
    games::third_person_sample::ThirdPersonSampleModule Module;
    PlaytestSession Session(Module, "game://scenes/third_person_sample.scene.json");
    REQUIRE(Session.Initialized);

    const core::Json Response = Session.Run("game://playtests/jump_blocks.playtest.json");
    INFO(core::ToCompactJsonText(Response));
    REQUIRE(Response.Contains("result"));
    const core::Json& Report = Response["result"];
    CHECK(Report["Passed"] == true);
    CHECK_FALSE(Report.Contains("Failure"));
    CHECK(Report["Scenario"] == "game://playtests/jump_blocks.playtest.json");
    REQUIRE(Report["Steps"].Size() == 4u);
    for (const core::Json& Step : Report["Steps"].Elements()) {
        CHECK(Step["Ok"] == true);
    }
    CHECK(Report["Steps"][2]["Do"] == "MoveTo");
    CHECK(Report["Goal"][0]["Actual"] == true);
    CHECK(plana::test::ValueOf(Report["SimSec"].AsF64()) > 1.0);
    CHECK(Report.Contains("FrameBudget"));
    CHECK(plana::test::ValueOf(Report["FrameBudget"]["TargetFrameMs"].AsF64()) > 0.0);
    CHECK(plana::test::ValueOf(Report["FrameBudget"]["TickBudgetMs"].AsF64()) > 0.0);
    CHECK(Report.Contains("Performance"));
}

TEST_CASE("playtest_run: the First Person Sample scenario knocks the crates", "[agent][playtest]") {
    using namespace plana;
    games::first_person_sample::FirstPersonSampleModule Module;
    PlaytestSession Session(Module, "game://scenes/first_person_sample.scene.json");
    REQUIRE(Session.Initialized);

    const core::Json Response = Session.Run("game://playtests/knock_crates.playtest.json");
    INFO(core::ToCompactJsonText(Response));
    REQUIRE(Response.Contains("result"));
    CHECK(Response["result"]["Passed"] == true);
    CHECK(Response["result"]["Goal"].Size() == 2u);
}

TEST_CASE("playtest_run: the Horror Sample scenario escapes through the loading dock", "[agent][playtest]") {
    using namespace plana;
    games::horror_sample::HorrorSampleModule Module;
    PlaytestSession Session(Module, "game://scenes/horror_sample.scene.json");
    REQUIRE(Session.Initialized);

    const core::Json Response = Session.Run("game://playtests/escape.playtest.json");
    INFO(core::ToCompactJsonText(Response));
    REQUIRE(Response.Contains("result"));
    CHECK(Response["result"]["Passed"] == true);
    CHECK_FALSE(Response["result"].Contains("Failure"));

    // The first run ended in the Escaped state.
    const core::Json Again = Session.Run("game://playtests/escape.playtest.json");
    INFO(core::ToCompactJsonText(Again));
    CHECK(Again["result"]["Passed"] == true);
}

TEST_CASE("playtest_run: a missed goal, FailIf and a timeout fail the report with the reason", "[agent][playtest]") {
    using namespace plana;
    games::third_person_sample::ThirdPersonSampleModule Module;
    PlaytestSession Session(Module, "game://scenes/third_person_sample.scene.json");
    REQUIRE(Session.Initialized);

    SECTION("the steps run but the goal is not met") {
        const core::Json Response = Session.RunWritten(
            "missed_goal",
            {
                {"SchemaVersion", 1},
                {"Title", "stand still"},
                {"Steps", core::Json::MakeArray({{{"Do", "Step"}, {"DurationSec", 0.2}}})},
                {"Goal", core::Json::MakeArray({PlayerCrouchedCheck(true)})},
            }
        );
        INFO(core::ToCompactJsonText(Response));
        REQUIRE(Response.Contains("result"));
        CHECK(Response["result"]["Passed"] == false);
        CHECK(Response["result"]["Goal"][0]["Actual"] == false);
        CHECK(Response["result"]["Steps"][0]["Ok"] == true);
        CHECK_FALSE(Response["result"]["Failure"].Contains("Step"));
    }

    SECTION("FailIf ends the run at the step where it turns true") {
        const core::Json Response = Session.RunWritten(
            "fail_if",
            {
                {"SchemaVersion", 1},
                {"Title", "the player stands, which FailIf forbids"},
                {"FailIf", core::Json::MakeArray({PlayerCrouchedCheck(false)})},
                {"Steps",
                 core::Json::MakeArray(
                     {{{"Do", "Step"}, {"DurationSec", 0.2}}, {{"Do", "Step"}, {"DurationSec", 0.2}}}
                 )},
                {"Goal", core::Json::MakeArray({PlayerCrouchedCheck(false)})},
            }
        );
        INFO(core::ToCompactJsonText(Response));
        REQUIRE(Response.Contains("result"));
        const core::Json& Report = Response["result"];
        CHECK(Report["Passed"] == false);
        CHECK(Report["Failure"]["Step"] == 0);
        CHECK(Report["Failure"]["Reason"].AsString()->starts_with("FailIf[0] is true"));
        CHECK(Report["Steps"].Size() == 1u);
    }

    SECTION("WaitUntil gives up after MaxSec") {
        const core::Json Response = Session.RunWritten(
            "wait_timeout",
            {
                {"SchemaVersion", 1},
                {"Title", "wait for a crouch that never comes"},
                {"Steps",
                 core::Json::MakeArray({{{"Do", "WaitUntil"}, {"Check", PlayerCrouchedCheck(true)}, {"MaxSec", 0.5}}})},
                {"Goal", core::Json::MakeArray({PlayerCrouchedCheck(true)})},
            }
        );
        INFO(core::ToCompactJsonText(Response));
        REQUIRE(Response.Contains("result"));
        const core::Json& Report = Response["result"];
        CHECK(Report["Passed"] == false);
        CHECK(Report["Failure"]["Step"] == 0);
        CHECK(Report["Failure"]["Reason"].AsString()->find("stayed false") != std::string::npos);
        CHECK(plana::test::ValueOf(Report["Frames"].AsU64()) >= 30u);
    }
}

TEST_CASE("playtest_run: a malformed scenario is refused before anything runs", "[agent][playtest]") {
    using namespace plana;
    games::third_person_sample::ThirdPersonSampleModule Module;
    PlaytestSession Session(Module, "game://scenes/third_person_sample.scene.json");
    REQUIRE(Session.Initialized);
    const u64 TickBefore = Session.Engine.GetStats().FramesExecuted;

    const core::Json Step = {{"Do", "Step"}, {"DurationSec", 0.1}};
    const core::Json Goal = PlayerCrouchedCheck(true);
    const auto Scenario = [&](const core::Json& Steps, const core::Json& Goals) {
        return core::Json{
            {"SchemaVersion", 1},
            {"Title", "bad"},
            {"Steps", Steps},
            {"Goal", Goals},
        };
    };
    core::Json TwoCompares = Goal;
    TwoCompares["NotEquals"] = false;
    core::Json NoSlash = Goal;
    NoSlash["Path"] = "entities/0";
    const std::vector<core::Json> Cases = {
        Scenario(
            core::Json::MakeArray({{{"Do", "Step"}, {"DurationSec", 0.1}, {"Secs", 1}}}),
            core::Json::MakeArray({Goal})
        ),
        Scenario(core::Json::MakeArray({{{"Do", "Jump"}}}), core::Json::MakeArray({Goal})),
        Scenario(core::Json::MakeArray({Step}), core::Json::MakeArray({TwoCompares})),
        Scenario(core::Json::MakeArray({Step}), core::Json::MakeArray({NoSlash})),
        Scenario(core::Json::MakeArray({{{"Do", "Call"}, {"Tool", "playtest_run"}}}), core::Json::MakeArray({Goal})),
        Scenario(core::Json::MakeArray({{{"Do", "MoveTo"}}}), core::Json::MakeArray({Goal})),
        Scenario(core::Json::MakeArray({Step}), core::Json::MakeArray()),
    };
    for (const core::Json& Case : Cases) {
        const core::Json Response = Session.RunWritten("malformed", Case);
        INFO(core::ToCompactJsonText(Case) << " -> " << core::ToCompactJsonText(Response));
        CHECK(Response.Contains("error"));
    }
    CHECK(Session.Run("game://scenes/third_person_sample.scene.json").Contains("error"));
    CHECK(Session.Engine.GetStats().FramesExecuted == TickBefore);
}

TEST_CASE("playtest_run: LookAt then interact opens only the entity the player looks at", "[agent][playtest]") {
    using namespace plana;
    using core::Json;
    games::horror_sample::HorrorSampleModule Module;
    PlaytestSession Session(Module, "game://scenes/horror_sample.scene.json");
    REQUIRE(Session.Initialized);
    const Json GameState{
        {"Tool", "engine_state"},
        {"Params", {{"Subsystem", "game"}}},
        {"Path", "/GameState"},
    };
    const auto StateIs = [&GameState](const char* Compare, const char* State) {
        Json Check = GameState;
        Check[Compare] = State;
        return Check;
    };
    const auto LobbyDoorOpen = [](bool Open) {
        return Json{
            {"Tool", "world_query"},
            {"Params", {{"Name", "LobbyDoor"}}},
            {"Path", "/Entities/0/Components/Door/Open"},
            {"Equals", Open},
        };
    };
    const Json Start = Json::MakeArray({
        {{"Do", "Step"}, {"DurationSec", 0.1}, {"PressRepeatedly", Json::MakeArray({"interact"})}},
        {{"Do", "Check"}, {"Check", StateIs("Equals", "Playing")}},
        {{"Do", "MoveTo"},
         {"Position", Json::MakeArray({0.0, 0.0, 7.5})},
         {"Input", {{"Keys", Json::MakeArray({"KeyW", "LeftShift"})}}}},
    });
    const auto LookAndInteract = [](Json& Steps, const Json& Point) {
        Steps.PushBack({{"Do", "LookAt"}, {"Position", Point}});
        Steps.PushBack({{"Do", "Step"}, {"DurationSec", 1.0}, {"Input", {{"Actions", Json::MakeArray({"interact"})}}}});
    };

    SECTION("the door the player aims at opens") {
        REQUIRE(Session.Engine.GetWorld().SendRequestJson("GameStateChangeRequest", {{"Next", "Caught"}}));
        REQUIRE(Session.Engine.StepFrame());
        Json Steps = Json::MakeArray({{{"Do", "Step"}, {"DurationSec", 0.1}}});
        for (const Json& Entry : Start.Elements()) {
            Steps.PushBack(Entry);
        }
        LookAndInteract(Steps, Json::MakeArray({0.0, 1.2, 6.0}));
        Steps.PushBack({{"Do", "Check"}, {"Check", LobbyDoorOpen(true)}});
        Steps.PushBack({{"Do", "LookAt"}, {"Entity", "LobbyDoor"}});
        Steps.PushBack({{"Do", "Call"}, {"Tool", "engine_state"}, {"Params", {{"Subsystem", "game"}}}});
        const Json Response = Session.RunWritten(
            "use_door",
            {
                {"SchemaVersion", 1},
                {"Title", "open the lobby door"},
                {"Scene", "game://scenes/horror_sample.scene.json"},
                {"FailIf", Json::MakeArray({StateIs("Equals", "Caught")})},
                {"Steps", std::move(Steps)},
                {"Goal",
                 Json::MakeArray({
                     LobbyDoorOpen(true),
                     {{"Tool", "world_query"},
                      {"Params", {{"WithComponents", {"Door"}}}},
                      {"Path", "/Entities"},
                      {"AtLeast", 2}},
                     {{"Tool", "perf_inspect"}, {"Path", "/FramesExecuted"}, {"AtMost", 100000}},
                 })},
            }
        );
        INFO(core::ToCompactJsonText(Response));
        REQUIRE(Response.Contains("result"));
        CHECK(Response["result"]["Passed"] == true);
    }

    SECTION("interacting while looking away leaves the door shut") {
        Json Steps = Start;
        LookAndInteract(Steps, Json::MakeArray({0.0, 3.0, 20.0}));
        Steps.PushBack({{"Do", "Check"}, {"Check", LobbyDoorOpen(true)}});
        const Json Response = Session.RunWritten(
            "use_wrong_aim",
            {
                {"SchemaVersion", 1},
                {"Title", "look the other way"},
                {"Steps", std::move(Steps)},
                {"Goal", Json::MakeArray({LobbyDoorOpen(true)})},
            }
        );
        INFO(core::ToCompactJsonText(Response));
        REQUIRE(Response.Contains("result"));
        const Json& Report = Response["result"];
        CHECK(Report["Passed"] == false);
        CHECK(Report["Failure"]["Step"] == 5);
        CHECK(
            *Report["Failure"]["Reason"].AsString() ==
            "world_query /Entities/0/Components/Door/Open is false, wanted Equals true"
        );
        CHECK(Report["Goal"][0]["Actual"] == false);
    }

    SECTION("a Check that does not hold, and a MoveTo that cannot arrive, fail with the value and the distance") {
        const Json CheckResponse = Session.RunWritten(
            "check_fails",
            {
                {"SchemaVersion", 1},
                {"Title", "the round has not started"},
                {"Steps", Json::MakeArray({{{"Do", "Check"}, {"Check", StateIs("NotEquals", "Title")}}})},
                {"Goal", Json::MakeArray({StateIs("Equals", "Title")})},
            }
        );
        INFO(core::ToCompactJsonText(CheckResponse));
        REQUIRE(CheckResponse.Contains("result"));
        CHECK(
            *CheckResponse["result"]["Failure"]["Reason"].AsString() ==
            R"(engine_state /GameState is "Title", wanted NotEquals "Title")"
        );

        const Json MoveResponse = Session.RunWritten(
            "move_blocked",
            {
                {"SchemaVersion", 1},
                {"Title", "run before the round starts"},
                {"Steps",
                 Json::MakeArray(
                     {{{"Do", "MoveTo"},
                       {"Entity", "LobbyDoor"},
                       {"Input", {{"Keys", Json::MakeArray({"KeyW"})}}},
                       {"MaxSec", 0.3}}}
                 )},
                {"Goal", Json::MakeArray({StateIs("Equals", "Title")})},
            }
        );
        INFO(core::ToCompactJsonText(MoveResponse));
        REQUIRE(MoveResponse.Contains("result"));
        CHECK(MoveResponse["result"]["Failure"]["Reason"].AsString()->starts_with("did not get within 0.3 m in 0.3 s"));
    }
}

TEST_CASE("playtest_run: a check reads with a query tool only", "[agent][playtest]") {
    using namespace plana;
    games::third_person_sample::ThirdPersonSampleModule Module;
    PlaytestSession Session(Module, "game://scenes/third_person_sample.scene.json");
    REQUIRE(Session.Initialized);
    const u64 FramesBefore = Session.Engine.GetStats().FramesExecuted;

    const core::Json Step = {{"Do", "Step"}, {"DurationSec", 0.1}};
    for (const char* Tool : {"playtest_run", "sim_step", "entity_patch", "no_such_tool"}) {
        const core::Json Named{{"Tool", Tool}, {"Path", "/FramesExecuted"}, {"AtLeast", 0}};
        const std::vector<core::Json> Cases = {
            {{"SchemaVersion", 1},
             {"Title", "a goal names it"},
             {"Steps", core::Json::MakeArray({Step})},
             {"Goal", core::Json::MakeArray({Named})}},
            {{"SchemaVersion", 1},
             {"Title", "FailIf names it"},
             {"FailIf", core::Json::MakeArray({Named})},
             {"Steps", core::Json::MakeArray({Step})},
             {"Goal", core::Json::MakeArray({PlayerCrouchedCheck(false)})}},
            {{"SchemaVersion", 1},
             {"Title", "a Check step names it"},
             {"Steps", core::Json::MakeArray({{{"Do", "Check"}, {"Check", Named}}})},
             {"Goal", core::Json::MakeArray({PlayerCrouchedCheck(false)})}},
            {{"SchemaVersion", 1},
             {"Title", "a WaitUntil step names it"},
             {"Steps", core::Json::MakeArray({{{"Do", "WaitUntil"}, {"Check", Named}}})},
             {"Goal", core::Json::MakeArray({PlayerCrouchedCheck(false)})}},
        };
        for (const core::Json& Case : Cases) {
            const core::Json Response = Session.RunWritten("check_tool", Case);
            INFO(core::ToCompactJsonText(Case) << " -> " << core::ToCompactJsonText(Response));
            REQUIRE(Response.Contains("error"));
            CHECK(core::ToCompactJsonText(Response["error"]).find(std::string("'") + Tool + "'") != std::string::npos);
        }
    }
    CHECK(Session.Engine.GetStats().FramesExecuted == FramesBefore);
}

TEST_CASE(
    "playtest_run: MoveTo judges where the character stands after the last frame MaxSec allows",
    "[agent][playtest]"
) {
    using namespace plana;
    using core::Json;
    struct MoveRun {
        Json Report;
        f64 FrameSec = 0.0;
        std::string Feet;
    };
    const auto Run = [](std::optional<u64> MaxFrames) {
        games::third_person_sample::ThirdPersonSampleModule Module;
        PlaytestSession Session(Module, "game://scenes/third_person_sample.scene.json");
        REQUIRE(Session.Initialized);
        MoveRun Result;
        Result.FrameSec = Session.Engine.GetConfig().GetDeterministicFrameSec();
        const Json Response = Session.RunWritten(
            "move_to_limit",
            {
                {"SchemaVersion", 1},
                {"Title", "run to the foot of the first riser"},
                {"Steps",
                 Json::MakeArray(
                     {{{"Do", "Step"}, {"DurationSec", 0.5}},
                      {{"Do", "MoveTo"},
                       {"Position", Json::MakeArray({0.0, 0.0, -3.5})},
                       {"Input", {{"MoveAxis", Json::MakeArray({0.0, 1.0})}}},
                       {"MaxSec", MaxFrames.has_value() ? static_cast<f64>(*MaxFrames) * Result.FrameSec : 10.0}}}
                 )},
                {"Goal", Json::MakeArray({PlayerCrouchedCheck(false)})},
            }
        );
        INFO(core::ToCompactJsonText(Response));
        REQUIRE(Response.Contains("result"));
        Result.Report = Response["result"];
        plana::agent::EditorCommandRegistry Commands(Session.Engine);
        plana::agent::AgentDispatcher Dispatcher(Commands, "test");
        const core::Result<Json> Player = Dispatcher.InvokeMethod("world_query", {{"Name", "PlayerMannequin"}});
        REQUIRE(Player.has_value());
        const Json& Position = (*Player)["Entities"][0]["Components"]["Transform"]["Position"];
        Result.Feet = std::format(
            "at [{:.2f}, {:.2f}, {:.2f}]",
            Position[0].AsF64().value_or(0.0),
            Position[1].AsF64().value_or(0.0),
            Position[2].AsF64().value_or(0.0)
        );
        return Result;
    };
    const auto MoveFrames = [](const MoveRun& Result) {
        return static_cast<u64>(
            std::llround(Result.Report["Steps"][1]["SimSec"].AsF64().value_or(0.0) / Result.FrameSec)
        );
    };

    const MoveRun Free = Run(std::nullopt);
    INFO(core::ToCompactJsonText(Free.Report));
    REQUIRE(Free.Report["Steps"][1]["Ok"] == true);
    const u64 ArrivalFrames = MoveFrames(Free);
    const u64 Interval = static_cast<u64>(std::ceil(0.1 / Free.FrameSec - 1e-9));
    REQUIRE(ArrivalFrames >= 2u * Interval);

    SECTION("arriving on the last allowed interval passes") {
        const MoveRun Exact = Run(ArrivalFrames);
        INFO(core::ToCompactJsonText(Exact.Report));
        CHECK(Exact.Report["Steps"][1]["Ok"] == true);
        CHECK(MoveFrames(Exact) == ArrivalFrames);
    }

    SECTION("a run that stops short reports where the character stands at the end") {
        const MoveRun Short = Run(ArrivalFrames - Interval);
        INFO(core::ToCompactJsonText(Short.Report));
        CHECK(Short.Report["Steps"][1]["Ok"] == false);
        CHECK(MoveFrames(Short) == ArrivalFrames - Interval);
        CHECK(Short.Report["Failure"]["Reason"].AsString()->ends_with(Short.Feet));
    }
}

TEST_CASE("playtest_run: WaitUntil never runs past MaxSec and judges its last frame", "[agent][playtest]") {
    using namespace plana;
    using core::Json;
    games::third_person_sample::ThirdPersonSampleModule Module;
    PlaytestSession Session(Module, "game://scenes/third_person_sample.scene.json");
    REQUIRE(Session.Initialized);
    REQUIRE(Session.Engine.GetConfig().GetDeterministicFrameSec() == Catch::Approx(1.0 / 60.0));
    const u64 FramesBefore = Session.Engine.GetStats().FramesExecuted;
    const auto WaitForFrame = [&](u64 Frame) {
        return Json{
            {"SchemaVersion", 1},
            {"Title", "wait for a frame"},
            {"Steps",
             Json::MakeArray(
                 {{{"Do", "WaitUntil"},
                   {"Check",
                    {{"Tool", "perf_inspect"}, {"Path", "/FramesExecuted"}, {"AtLeast", FramesBefore + Frame}}},
                   {"MaxSec", 0.05}}}
             )},
            {"Goal", Json::MakeArray({PlayerCrouchedCheck(false)})},
        };
    };

    SECTION("a condition met on the last allowed frame passes") {
        const Json Response = Session.RunWritten("wait_last_frame", WaitForFrame(3u));
        INFO(core::ToCompactJsonText(Response));
        REQUIRE(Response.Contains("result"));
        CHECK(Response["result"]["Passed"] == true);
        CHECK(Response["result"]["Frames"] == 3u);
    }

    SECTION("a condition met one frame after the limit times out without running that frame") {
        const Json Response = Session.RunWritten("wait_past_limit", WaitForFrame(4u));
        INFO(core::ToCompactJsonText(Response));
        REQUIRE(Response.Contains("result"));
        CHECK(Response["result"]["Passed"] == false);
        CHECK(Response["result"]["Failure"]["Reason"].AsString()->find("stayed") != std::string::npos);
        CHECK(Response["result"]["Frames"] == 3u);
    }
}

TEST_CASE("playtest_run: seconds are simulated ones at any frame rate, paused or not", "[agent][playtest]") {
    using namespace plana;
    using core::Json;
    const f64 FramesPerSec = GENERATE(30.0, 144.0);
    const bool Paused = GENERATE(false, true);
    INFO(FramesPerSec << " frames per second, paused " << Paused);
    games::third_person_sample::ThirdPersonSampleModule Module;
    PlaytestSession Session(Module, "game://scenes/third_person_sample.scene.json", 1.0 / FramesPerSec);
    REQUIRE(Session.Initialized);
    Session.Engine.SetSimulationPaused(Paused);
    const u64 TicksBefore = Session.Engine.GetSimTick();

    const Json Response = Session.RunWritten(
        "one_second",
        {
            {"SchemaVersion", 1},
            {"Title", "one second"},
            {"Steps", Json::MakeArray({{{"Do", "Step"}, {"DurationSec", 1.0}}})},
            {"Goal", Json::MakeArray({PlayerCrouchedCheck(false)})},
        }
    );
    INFO(core::ToCompactJsonText(Response));
    REQUIRE(Response.Contains("result"));
    CHECK(Session.Engine.GetSimTick() - TicksBefore == 60u);
    CHECK(plana::test::ValueOf(Response["result"]["SimSec"].AsF64()) == Catch::Approx(1.0));
}

TEST_CASE("playtest_run: a check whose path names nothing is an error, not null", "[agent][playtest]") {
    using namespace plana;
    using core::Json;
    games::third_person_sample::ThirdPersonSampleModule Module;
    PlaytestSession Session(Module, "game://scenes/third_person_sample.scene.json");
    REQUIRE(Session.Initialized);
    const auto CheckStep = [](const Json& Check) {
        return Json{
            {"SchemaVersion", 1},
            {"Title", "check a path"},
            {"Steps", Json::MakeArray({{{"Do", "Check"}, {"Check", Check}}})},
            {"Goal", Json::MakeArray({PlayerCrouchedCheck(false)})},
        };
    };
    const Json Typo{
        {"Tool", "world_query"},
        {"Params", {{"Name", "PlayerMannequin"}}},
        {"Path", "/Entities/0/Components/CharacterControllerRuntime/UsingCrouchShap"},
    };

    const std::vector<std::pair<const char*, Json>> Compares = {{"NotEquals", true}, {"Equals", Json{}}};
    for (const auto& [Compare, Value] : Compares) {
        Json Check = Typo;
        Check[Compare] = Value;
        const Json Response = Session.RunWritten("missing_path", CheckStep(Check));
        INFO(core::ToCompactJsonText(Response));
        REQUIRE(Response.Contains("result"));
        CHECK(Response["result"]["Passed"] == false);
        CHECK(
            *Response["result"]["Failure"]["Reason"].AsString() ==
            "world_query /Entities/0/Components/CharacterControllerRuntime/UsingCrouchShap: the path names nothing "
            "in the result"
        );
    }

    const Json Response = Session.RunWritten(
        "null_field",
        CheckStep(
            {{"Tool", "engine_state"}, {"Params", {{"Subsystem", "game"}}}, {"Path", "/GameState"}, {"Equals", Json{}}}
        )
    );
    INFO(core::ToCompactJsonText(Response));
    REQUIRE(Response.Contains("result"));
    CHECK(Response["result"]["Passed"] == true);
}

TEST_CASE(
    "playtest_run: soak runs reload the scene in one process, report FrameBudget and catch leaked entities",
    "[agent][playtest]"
) {
    using namespace plana;
    using core::Json;
    games::third_person_sample::ThirdPersonSampleModule Module;
    PlaytestSession Session(Module, "game://scenes/third_person_sample.scene.json");
    REQUIRE(Session.Initialized);

    const Json SoakResponse = Session.Run("game://playtests/jump_blocks.playtest.json", 3u);
    INFO(core::ToCompactJsonText(SoakResponse));
    REQUIRE(SoakResponse.Contains("result"));
    const Json& SoakReport = SoakResponse["result"];
    CHECK(SoakReport["Passed"] == true);
    REQUIRE(SoakReport.Contains("Soak"));
    CHECK(SoakReport["Soak"]["RunsRequested"] == 3u);
    CHECK(SoakReport["Soak"]["RunsCompleted"] == 3u);
    CHECK(SoakReport["Soak"]["RunsPassed"] == 3u);
    CHECK(SoakReport["Soak"]["EntityCountStable"] == true);
    REQUIRE(SoakReport["Soak"]["Runs"].Size() == 3u);
    CHECK(SoakReport["Soak"]["Runs"][0]["Frames"] == SoakReport["Soak"]["Runs"][1]["Frames"]);
    CHECK(SoakReport["Soak"]["Runs"][1]["Frames"] == SoakReport["Soak"]["Runs"][2]["Frames"]);
    CHECK(SoakReport["Soak"]["Runs"][0]["AliveEntities"] == SoakReport["Soak"]["Runs"][2]["AliveEntities"]);
    CHECK(SoakReport.Contains("FrameBudget"));

    const Json ZeroRuns = Session.Run("game://playtests/jump_blocks.playtest.json", 0u);
    CHECK(ZeroRuns.Contains("error"));

    games::horror_sample::HorrorSampleModule HorrorModule;
    PlaytestSession HorrorSession(HorrorModule, "game://scenes/horror_sample.scene.json");
    REQUIRE(HorrorSession.Initialized);
    const Json HorrorSoak = HorrorSession.Run("game://playtests/escape.playtest.json", 2u);
    INFO(core::ToCompactJsonText(HorrorSoak));
    REQUIRE(HorrorSoak.Contains("result"));
    CHECK(HorrorSoak["result"]["Passed"] == true);
    CHECK(HorrorSoak["result"]["Soak"]["RunsPassed"] == 2u);
    CHECK(HorrorSoak["result"]["Soak"]["EntityCountStable"] == true);
}
