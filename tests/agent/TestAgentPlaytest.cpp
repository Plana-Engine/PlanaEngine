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
        plana::core::Json Params{{"path", Path}};
        if (Runs != 1u) {
            Params["runs"] = Runs;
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
        {"tool", "world_query"},
        {"params", {{"name", "PlayerMannequin"}}},
        {"path", "/entities/0/components/CharacterControllerRuntime/using_crouch_shape"},
        {"equals", Crouched},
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
    CHECK(Report["passed"] == true);
    CHECK_FALSE(Report.Contains("failure"));
    CHECK(Report["scenario"] == "game://playtests/jump_blocks.playtest.json");
    REQUIRE(Report["steps"].Size() == 4u);
    for (const core::Json& Step : Report["steps"].Elements()) {
        CHECK(Step["ok"] == true);
    }
    CHECK(Report["steps"][2]["do"] == "MoveTo");
    CHECK(Report["goal"][0]["actual"] == true);
    CHECK(plana::test::ValueOf(Report["sim_sec"].AsF64()) > 1.0);
    CHECK(Report.Contains("frame_budget"));
    CHECK(plana::test::ValueOf(Report["frame_budget"]["target_frame_ms"].AsF64()) > 0.0);
    CHECK(plana::test::ValueOf(Report["frame_budget"]["tick_budget_ms"].AsF64()) > 0.0);
    CHECK(Report.Contains("performance"));
}

TEST_CASE("playtest_run: the First Person Sample scenario knocks the crates", "[agent][playtest]") {
    using namespace plana;
    games::first_person_sample::FirstPersonSampleModule Module;
    PlaytestSession Session(Module, "game://scenes/first_person_sample.scene.json");
    REQUIRE(Session.Initialized);

    const core::Json Response = Session.Run("game://playtests/knock_crates.playtest.json");
    INFO(core::ToCompactJsonText(Response));
    REQUIRE(Response.Contains("result"));
    CHECK(Response["result"]["passed"] == true);
    CHECK(Response["result"]["goal"].Size() == 2u);
}

TEST_CASE("playtest_run: the Horror Sample scenario escapes through the loading dock", "[agent][playtest]") {
    using namespace plana;
    games::horror_sample::HorrorSampleModule Module;
    PlaytestSession Session(Module, "game://scenes/horror_sample.scene.json");
    REQUIRE(Session.Initialized);

    const core::Json Response = Session.Run("game://playtests/escape.playtest.json");
    INFO(core::ToCompactJsonText(Response));
    REQUIRE(Response.Contains("result"));
    CHECK(Response["result"]["passed"] == true);
    CHECK_FALSE(Response["result"].Contains("failure"));

    // The first run ended in the Escaped state.
    const core::Json Again = Session.Run("game://playtests/escape.playtest.json");
    INFO(core::ToCompactJsonText(Again));
    CHECK(Again["result"]["passed"] == true);
}

TEST_CASE("playtest_run: a missed goal, fail_if and a timeout fail the report with the reason", "[agent][playtest]") {
    using namespace plana;
    games::third_person_sample::ThirdPersonSampleModule Module;
    PlaytestSession Session(Module, "game://scenes/third_person_sample.scene.json");
    REQUIRE(Session.Initialized);

    SECTION("the steps run but the goal is not met") {
        const core::Json Response = Session.RunWritten(
            "missed_goal",
            {
                {"schema_version", 1},
                {"title", "stand still"},
                {"steps", core::Json::MakeArray({{{"do", "Step"}, {"duration_sec", 0.2}}})},
                {"goal", core::Json::MakeArray({PlayerCrouchedCheck(true)})},
            }
        );
        INFO(core::ToCompactJsonText(Response));
        REQUIRE(Response.Contains("result"));
        CHECK(Response["result"]["passed"] == false);
        CHECK(Response["result"]["goal"][0]["actual"] == false);
        CHECK(Response["result"]["steps"][0]["ok"] == true);
        CHECK_FALSE(Response["result"]["failure"].Contains("step"));
    }

    SECTION("fail_if ends the run at the step where it turns true") {
        const core::Json Response = Session.RunWritten(
            "fail_if",
            {
                {"schema_version", 1},
                {"title", "the player stands, which fail_if forbids"},
                {"fail_if", core::Json::MakeArray({PlayerCrouchedCheck(false)})},
                {"steps",
                 core::Json::MakeArray(
                     {{{"do", "Step"}, {"duration_sec", 0.2}}, {{"do", "Step"}, {"duration_sec", 0.2}}}
                 )},
                {"goal", core::Json::MakeArray({PlayerCrouchedCheck(false)})},
            }
        );
        INFO(core::ToCompactJsonText(Response));
        REQUIRE(Response.Contains("result"));
        const core::Json& Report = Response["result"];
        CHECK(Report["passed"] == false);
        CHECK(Report["failure"]["step"] == 0);
        CHECK(Report["failure"]["reason"].AsString()->starts_with("fail_if[0] is true"));
        CHECK(Report["steps"].Size() == 1u);
    }

    SECTION("WaitUntil gives up after max_sec") {
        const core::Json Response = Session.RunWritten(
            "wait_timeout",
            {
                {"schema_version", 1},
                {"title", "wait for a crouch that never comes"},
                {"steps",
                 core::Json::MakeArray(
                     {{{"do", "WaitUntil"}, {"check", PlayerCrouchedCheck(true)}, {"max_sec", 0.5}}}
                 )},
                {"goal", core::Json::MakeArray({PlayerCrouchedCheck(true)})},
            }
        );
        INFO(core::ToCompactJsonText(Response));
        REQUIRE(Response.Contains("result"));
        const core::Json& Report = Response["result"];
        CHECK(Report["passed"] == false);
        CHECK(Report["failure"]["step"] == 0);
        CHECK(Report["failure"]["reason"].AsString()->find("stayed false") != std::string::npos);
        CHECK(plana::test::ValueOf(Report["frames"].AsU64()) >= 30u);
    }
}

TEST_CASE("playtest_run: a malformed scenario is refused before anything runs", "[agent][playtest]") {
    using namespace plana;
    games::third_person_sample::ThirdPersonSampleModule Module;
    PlaytestSession Session(Module, "game://scenes/third_person_sample.scene.json");
    REQUIRE(Session.Initialized);
    const u64 TickBefore = Session.Engine.GetStats().FramesExecuted;

    const core::Json Step = {{"do", "Step"}, {"duration_sec", 0.1}};
    const core::Json Goal = PlayerCrouchedCheck(true);
    const auto Scenario = [&](const core::Json& Steps, const core::Json& Goals) {
        return core::Json{
            {"schema_version", 1},
            {"title", "bad"},
            {"steps", Steps},
            {"goal", Goals},
        };
    };
    core::Json TwoCompares = Goal;
    TwoCompares["not_equals"] = false;
    core::Json NoSlash = Goal;
    NoSlash["path"] = "entities/0";
    const std::vector<core::Json> Cases = {
        Scenario(
            core::Json::MakeArray({{{"do", "Step"}, {"duration_sec", 0.1}, {"secs", 1}}}),
            core::Json::MakeArray({Goal})
        ),
        Scenario(core::Json::MakeArray({{{"do", "Jump"}}}), core::Json::MakeArray({Goal})),
        Scenario(core::Json::MakeArray({Step}), core::Json::MakeArray({TwoCompares})),
        Scenario(core::Json::MakeArray({Step}), core::Json::MakeArray({NoSlash})),
        Scenario(core::Json::MakeArray({{{"do", "Call"}, {"tool", "playtest_run"}}}), core::Json::MakeArray({Goal})),
        Scenario(core::Json::MakeArray({{{"do", "MoveTo"}}}), core::Json::MakeArray({Goal})),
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
        {"tool", "engine_state"},
        {"params", {{"subsystem", "game"}}},
        {"path", "/game_state"},
    };
    const auto StateIs = [&GameState](const char* Compare, const char* State) {
        Json Check = GameState;
        Check[Compare] = State;
        return Check;
    };
    const auto LobbyDoorOpen = [](bool Open) {
        return Json{
            {"tool", "world_query"},
            {"params", {{"name", "LobbyDoor"}}},
            {"path", "/entities/0/components/Door/open"},
            {"equals", Open},
        };
    };
    const Json Start = Json::MakeArray({
        {{"do", "Step"}, {"duration_sec", 0.1}, {"press_repeatedly", Json::MakeArray({"interact"})}},
        {{"do", "Check"}, {"check", StateIs("equals", "Playing")}},
        {{"do", "MoveTo"},
         {"position", Json::MakeArray({0.0, 0.0, 7.5})},
         {"input", {{"keys", Json::MakeArray({"KeyW", "LeftShift"})}}}},
    });
    const auto LookAndInteract = [](Json& Steps, const Json& Point) {
        Steps.PushBack({{"do", "LookAt"}, {"position", Point}});
        Steps.PushBack(
            {{"do", "Step"}, {"duration_sec", 1.0}, {"input", {{"actions", Json::MakeArray({"interact"})}}}}
        );
    };

    SECTION("the door the player aims at opens") {
        REQUIRE(Session.Engine.GetWorld().SendRequestJson("GameStateChangeRequest", {{"next", "Caught"}}));
        REQUIRE(Session.Engine.StepFrame());
        Json Steps = Json::MakeArray({{{"do", "Step"}, {"duration_sec", 0.1}}});
        for (const Json& Entry : Start.Elements()) {
            Steps.PushBack(Entry);
        }
        LookAndInteract(Steps, Json::MakeArray({0.0, 1.2, 6.0}));
        Steps.PushBack({{"do", "Check"}, {"check", LobbyDoorOpen(true)}});
        Steps.PushBack({{"do", "LookAt"}, {"entity", "LobbyDoor"}});
        Steps.PushBack({{"do", "Call"}, {"tool", "engine_state"}, {"params", {{"subsystem", "game"}}}});
        const Json Response = Session.RunWritten(
            "use_door",
            {
                {"schema_version", 1},
                {"title", "open the lobby door"},
                {"scene", "game://scenes/horror_sample.scene.json"},
                {"fail_if", Json::MakeArray({StateIs("equals", "Caught")})},
                {"steps", std::move(Steps)},
                {"goal",
                 Json::MakeArray({
                     LobbyDoorOpen(true),
                     {{"tool", "world_query"},
                      {"params", {{"with_components", {"Door"}}}},
                      {"path", "/entities"},
                      {"at_least", 2}},
                     {{"tool", "perf_inspect"}, {"path", "/frames_executed"}, {"at_most", 100000}},
                 })},
            }
        );
        INFO(core::ToCompactJsonText(Response));
        REQUIRE(Response.Contains("result"));
        CHECK(Response["result"]["passed"] == true);
    }

    SECTION("interacting while looking away leaves the door shut") {
        Json Steps = Start;
        LookAndInteract(Steps, Json::MakeArray({0.0, 3.0, 20.0}));
        Steps.PushBack({{"do", "Check"}, {"check", LobbyDoorOpen(true)}});
        const Json Response = Session.RunWritten(
            "use_wrong_aim",
            {
                {"schema_version", 1},
                {"title", "look the other way"},
                {"steps", std::move(Steps)},
                {"goal", Json::MakeArray({LobbyDoorOpen(true)})},
            }
        );
        INFO(core::ToCompactJsonText(Response));
        REQUIRE(Response.Contains("result"));
        const Json& Report = Response["result"];
        CHECK(Report["passed"] == false);
        CHECK(Report["failure"]["step"] == 5);
        CHECK(
            *Report["failure"]["reason"].AsString() ==
            "world_query /entities/0/components/Door/open is false, wanted equals true"
        );
        CHECK(Report["goal"][0]["actual"] == false);
    }

    SECTION("a Check that does not hold, and a MoveTo that cannot arrive, fail with the value and the distance") {
        const Json CheckResponse = Session.RunWritten(
            "check_fails",
            {
                {"schema_version", 1},
                {"title", "the round has not started"},
                {"steps", Json::MakeArray({{{"do", "Check"}, {"check", StateIs("not_equals", "Title")}}})},
                {"goal", Json::MakeArray({StateIs("equals", "Title")})},
            }
        );
        INFO(core::ToCompactJsonText(CheckResponse));
        REQUIRE(CheckResponse.Contains("result"));
        CHECK(
            *CheckResponse["result"]["failure"]["reason"].AsString() ==
            R"(engine_state /game_state is "Title", wanted not_equals "Title")"
        );

        const Json MoveResponse = Session.RunWritten(
            "move_blocked",
            {
                {"schema_version", 1},
                {"title", "run before the round starts"},
                {"steps",
                 Json::MakeArray(
                     {{{"do", "MoveTo"},
                       {"entity", "LobbyDoor"},
                       {"input", {{"keys", Json::MakeArray({"KeyW"})}}},
                       {"max_sec", 0.3}}}
                 )},
                {"goal", Json::MakeArray({StateIs("equals", "Title")})},
            }
        );
        INFO(core::ToCompactJsonText(MoveResponse));
        REQUIRE(MoveResponse.Contains("result"));
        CHECK(MoveResponse["result"]["failure"]["reason"].AsString()->starts_with("did not get within 0.3 m in 0.3 s"));
    }
}

TEST_CASE("playtest_run: a check reads with a query tool only", "[agent][playtest]") {
    using namespace plana;
    games::third_person_sample::ThirdPersonSampleModule Module;
    PlaytestSession Session(Module, "game://scenes/third_person_sample.scene.json");
    REQUIRE(Session.Initialized);
    const u64 FramesBefore = Session.Engine.GetStats().FramesExecuted;

    const core::Json Step = {{"do", "Step"}, {"duration_sec", 0.1}};
    for (const char* Tool : {"playtest_run", "sim_step", "entity_patch", "no_such_tool"}) {
        const core::Json Named{{"tool", Tool}, {"path", "/frames_executed"}, {"at_least", 0}};
        const std::vector<core::Json> Cases = {
            {{"schema_version", 1},
             {"title", "a goal names it"},
             {"steps", core::Json::MakeArray({Step})},
             {"goal", core::Json::MakeArray({Named})}},
            {{"schema_version", 1},
             {"title", "fail_if names it"},
             {"fail_if", core::Json::MakeArray({Named})},
             {"steps", core::Json::MakeArray({Step})},
             {"goal", core::Json::MakeArray({PlayerCrouchedCheck(false)})}},
            {{"schema_version", 1},
             {"title", "a Check step names it"},
             {"steps", core::Json::MakeArray({{{"do", "Check"}, {"check", Named}}})},
             {"goal", core::Json::MakeArray({PlayerCrouchedCheck(false)})}},
            {{"schema_version", 1},
             {"title", "a WaitUntil step names it"},
             {"steps", core::Json::MakeArray({{{"do", "WaitUntil"}, {"check", Named}}})},
             {"goal", core::Json::MakeArray({PlayerCrouchedCheck(false)})}},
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
    "playtest_run: MoveTo judges where the character stands after the last frame max_sec allows",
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
                {"schema_version", 1},
                {"title", "run to the foot of the first riser"},
                {"steps",
                 Json::MakeArray(
                     {{{"do", "Step"}, {"duration_sec", 0.5}},
                      {{"do", "MoveTo"},
                       {"position", Json::MakeArray({0.0, 0.0, -3.5})},
                       {"input", {{"move_axis", Json::MakeArray({0.0, 1.0})}}},
                       {"max_sec", MaxFrames.has_value() ? static_cast<f64>(*MaxFrames) * Result.FrameSec : 10.0}}}
                 )},
                {"goal", Json::MakeArray({PlayerCrouchedCheck(false)})},
            }
        );
        INFO(core::ToCompactJsonText(Response));
        REQUIRE(Response.Contains("result"));
        Result.Report = Response["result"];
        plana::agent::EditorCommandRegistry Commands(Session.Engine);
        plana::agent::AgentDispatcher Dispatcher(Commands, "test");
        const core::Result<Json> Player = Dispatcher.InvokeMethod("world_query", {{"name", "PlayerMannequin"}});
        REQUIRE(Player.has_value());
        const Json& Position = (*Player)["entities"][0]["components"]["Transform"]["position"];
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
            std::llround(Result.Report["steps"][1]["sim_sec"].AsF64().value_or(0.0) / Result.FrameSec)
        );
    };

    const MoveRun Free = Run(std::nullopt);
    INFO(core::ToCompactJsonText(Free.Report));
    REQUIRE(Free.Report["steps"][1]["ok"] == true);
    const u64 ArrivalFrames = MoveFrames(Free);
    const u64 Interval = static_cast<u64>(std::ceil(0.1 / Free.FrameSec - 1e-9));
    REQUIRE(ArrivalFrames >= 2u * Interval);

    SECTION("arriving on the last allowed interval passes") {
        const MoveRun Exact = Run(ArrivalFrames);
        INFO(core::ToCompactJsonText(Exact.Report));
        CHECK(Exact.Report["steps"][1]["ok"] == true);
        CHECK(MoveFrames(Exact) == ArrivalFrames);
    }

    SECTION("a run that stops short reports where the character stands at the end") {
        const MoveRun Short = Run(ArrivalFrames - Interval);
        INFO(core::ToCompactJsonText(Short.Report));
        CHECK(Short.Report["steps"][1]["ok"] == false);
        CHECK(MoveFrames(Short) == ArrivalFrames - Interval);
        CHECK(Short.Report["failure"]["reason"].AsString()->ends_with(Short.Feet));
    }
}

TEST_CASE("playtest_run: WaitUntil never runs past max_sec and judges its last frame", "[agent][playtest]") {
    using namespace plana;
    using core::Json;
    games::third_person_sample::ThirdPersonSampleModule Module;
    PlaytestSession Session(Module, "game://scenes/third_person_sample.scene.json");
    REQUIRE(Session.Initialized);
    REQUIRE(Session.Engine.GetConfig().GetDeterministicFrameSec() == Catch::Approx(1.0 / 60.0));
    const u64 FramesBefore = Session.Engine.GetStats().FramesExecuted;
    const auto WaitForFrame = [&](u64 Frame) {
        return Json{
            {"schema_version", 1},
            {"title", "wait for a frame"},
            {"steps",
             Json::MakeArray(
                 {{{"do", "WaitUntil"},
                   {"check",
                    {{"tool", "perf_inspect"}, {"path", "/frames_executed"}, {"at_least", FramesBefore + Frame}}},
                   {"max_sec", 0.05}}}
             )},
            {"goal", Json::MakeArray({PlayerCrouchedCheck(false)})},
        };
    };

    SECTION("a condition met on the last allowed frame passes") {
        const Json Response = Session.RunWritten("wait_last_frame", WaitForFrame(3u));
        INFO(core::ToCompactJsonText(Response));
        REQUIRE(Response.Contains("result"));
        CHECK(Response["result"]["passed"] == true);
        CHECK(Response["result"]["frames"] == 3u);
    }

    SECTION("a condition met one frame after the limit times out without running that frame") {
        const Json Response = Session.RunWritten("wait_past_limit", WaitForFrame(4u));
        INFO(core::ToCompactJsonText(Response));
        REQUIRE(Response.Contains("result"));
        CHECK(Response["result"]["passed"] == false);
        CHECK(Response["result"]["failure"]["reason"].AsString()->find("stayed") != std::string::npos);
        CHECK(Response["result"]["frames"] == 3u);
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
    const u64 TicksBefore = Session.Engine.GetStats().SimTicksExecuted;

    const Json Response = Session.RunWritten(
        "one_second",
        {
            {"schema_version", 1},
            {"title", "one second"},
            {"steps", Json::MakeArray({{{"do", "Step"}, {"duration_sec", 1.0}}})},
            {"goal", Json::MakeArray({PlayerCrouchedCheck(false)})},
        }
    );
    INFO(core::ToCompactJsonText(Response));
    REQUIRE(Response.Contains("result"));
    CHECK(Session.Engine.GetStats().SimTicksExecuted - TicksBefore == 60u);
    CHECK(plana::test::ValueOf(Response["result"]["sim_sec"].AsF64()) == Catch::Approx(1.0));
}

TEST_CASE("playtest_run: a check whose path names nothing is an error, not null", "[agent][playtest]") {
    using namespace plana;
    using core::Json;
    games::third_person_sample::ThirdPersonSampleModule Module;
    PlaytestSession Session(Module, "game://scenes/third_person_sample.scene.json");
    REQUIRE(Session.Initialized);
    const auto CheckStep = [](const Json& Check) {
        return Json{
            {"schema_version", 1},
            {"title", "check a path"},
            {"steps", Json::MakeArray({{{"do", "Check"}, {"check", Check}}})},
            {"goal", Json::MakeArray({PlayerCrouchedCheck(false)})},
        };
    };
    const Json Typo{
        {"tool", "world_query"},
        {"params", {{"name", "PlayerMannequin"}}},
        {"path", "/entities/0/components/CharacterControllerRuntime/using_crouch_shap"},
    };

    const std::vector<std::pair<const char*, Json>> Compares = {{"not_equals", true}, {"equals", Json{}}};
    for (const auto& [Compare, Value] : Compares) {
        Json Check = Typo;
        Check[Compare] = Value;
        const Json Response = Session.RunWritten("missing_path", CheckStep(Check));
        INFO(core::ToCompactJsonText(Response));
        REQUIRE(Response.Contains("result"));
        CHECK(Response["result"]["passed"] == false);
        CHECK(
            *Response["result"]["failure"]["reason"].AsString() ==
            "world_query /entities/0/components/CharacterControllerRuntime/using_crouch_shap: the path names nothing "
            "in the result"
        );
    }

    const Json Response = Session.RunWritten(
        "null_field",
        CheckStep(
            {{"tool", "engine_state"}, {"params", {{"subsystem", "game"}}}, {"path", "/game_state"}, {"equals", Json{}}}
        )
    );
    INFO(core::ToCompactJsonText(Response));
    REQUIRE(Response.Contains("result"));
    CHECK(Response["result"]["passed"] == true);
}

TEST_CASE(
    "playtest_run: soak runs reload the scene in one process, report frame_budget and catch leaked entities",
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
    CHECK(SoakReport["passed"] == true);
    REQUIRE(SoakReport.Contains("soak"));
    CHECK(SoakReport["soak"]["runs_requested"] == 3u);
    CHECK(SoakReport["soak"]["runs_completed"] == 3u);
    CHECK(SoakReport["soak"]["runs_passed"] == 3u);
    CHECK(SoakReport["soak"]["entity_count_stable"] == true);
    REQUIRE(SoakReport["soak"]["runs"].Size() == 3u);
    CHECK(SoakReport["soak"]["runs"][0]["frames"] == SoakReport["soak"]["runs"][1]["frames"]);
    CHECK(SoakReport["soak"]["runs"][1]["frames"] == SoakReport["soak"]["runs"][2]["frames"]);
    CHECK(SoakReport["soak"]["runs"][0]["alive_entities"] == SoakReport["soak"]["runs"][2]["alive_entities"]);
    CHECK(SoakReport.Contains("frame_budget"));

    const Json ZeroRuns = Session.Run("game://playtests/jump_blocks.playtest.json", 0u);
    CHECK(ZeroRuns.Contains("error"));

    games::horror_sample::HorrorSampleModule HorrorModule;
    PlaytestSession HorrorSession(HorrorModule, "game://scenes/horror_sample.scene.json");
    REQUIRE(HorrorSession.Initialized);
    const Json HorrorSoak = HorrorSession.Run("game://playtests/escape.playtest.json", 2u);
    INFO(core::ToCompactJsonText(HorrorSoak));
    REQUIRE(HorrorSoak.Contains("result"));
    CHECK(HorrorSoak["result"]["passed"] == true);
    CHECK(HorrorSoak["result"]["soak"]["runs_passed"] == 2u);
    CHECK(HorrorSoak["result"]["soak"]["entity_count_stable"] == true);
}
