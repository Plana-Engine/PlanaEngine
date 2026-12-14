#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestPlayerJoin.h"
#include "TestRuntimeConfig.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/gameplay/GameModule.h"
#include "plana/games/first_person_sample/FirstPersonSampleModule.h"
#include "plana/games/horror_sample/HorrorSampleModule.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"

// playtest_run: scenario files played through the agent tools, and the report they give.

namespace {

// A sample game running headless with its player joined, and a dispatcher for its tools.
class PlaytestSession final {
public:
    PlaytestSession(plana::gameplay::IGameModule& Module, std::string_view Scene) {
        plana::runtime::RuntimeConfig Config = plana::test::MakeHeadlessConfig("plana-agent-playtest", Scene);
        Config.GameModule = &Module;
        Config.WorkerThreads = 2;
        Initialized = Engine.Initialize(Config).has_value();
        if (Initialized) {
            plana::test::StepJoinTick(Engine);
        }
    }
    ~PlaytestSession() {
        Engine.Shutdown();
    }
    PlaytestSession(const PlaytestSession&) = delete;
    PlaytestSession& operator=(const PlaytestSession&) = delete;

    // The JSON-RPC response of playtest_run on Path.
    [[nodiscard]] plana::core::Json Run(std::string_view Path) {
        plana::agent::AgentDispatcher Dispatcher(Engine);
        return Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", 1},
            {"method", "playtest_run"},
            {"params", {{"path", Path}}},
        });
    }

    // Writes Scenario to captures/playtest_tests/<Name>.playtest.json and plays it.
    [[nodiscard]] plana::core::Json RunWritten(std::string_view Name, const plana::core::Json& Scenario) {
        const std::string Path = std::string("captures/playtest_tests/") + std::string(Name) + ".playtest.json";
        REQUIRE(Engine.GetVfs().WriteTextAtomic(Path, plana::core::ToCanonicalJsonText(Scenario)));
        return Run(Path);
    }

    plana::test::ScopedConsoleSilence Silence;
    plana::runtime::Runtime Engine;
    bool Initialized = false;
};

[[nodiscard]] plana::core::Json PlayerFinishedCheck(bool Finished) {
    return {
        {"tool", "world_query"},
        {"params", {{"name", "PlayerMannequin"}}},
        {"path", "/entities/0/components/CourseRunner/finished"},
        {"equals", Finished},
    };
}

}  // namespace

TEST_CASE("playtest_run: the Third Person Sample course scenario reaches the goal", "[agent][playtest]") {
    using namespace plana;
    games::third_person_sample::ThirdPersonSampleModule Module;
    PlaytestSession Session(Module, "game://scenes/third_person_sample.scene.json");
    REQUIRE(Session.Initialized);

    const core::Json Response = Session.Run("game://playtests/course_run.playtest.json");
    INFO(core::ToCompactJsonText(Response));
    REQUIRE(Response.Contains("result"));
    const core::Json& Report = Response["result"];
    CHECK(Report["passed"] == true);
    CHECK_FALSE(Report.Contains("failure"));
    CHECK(Report["scenario"] == "game://playtests/course_run.playtest.json");
    REQUIRE(Report["steps"].Size() == 3u);
    for (const core::Json& Step : Report["steps"].Elements()) {
        CHECK(Step["ok"] == true);
    }
    CHECK(Report["steps"][2]["do"] == "MoveTo");
    CHECK(Report["goal"][0]["actual"] == true);
    CHECK(Report["sim_sec"].AsF64().value_or(0.0) > 1.0);
    CHECK(Report.Contains("performance"));
}

TEST_CASE("playtest_run: the First Person Sample scenario knocks the block wall", "[agent][playtest]") {
    using namespace plana;
    games::first_person_sample::FirstPersonSampleModule Module;
    PlaytestSession Session(Module, "game://scenes/first_person_sample.scene.json");
    REQUIRE(Session.Initialized);

    const core::Json Response = Session.Run("game://playtests/knock_wall.playtest.json");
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
                {"goal", core::Json::MakeArray({PlayerFinishedCheck(true)})},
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
                {"title", "the player has not finished, which fail_if forbids"},
                {"fail_if", core::Json::MakeArray({PlayerFinishedCheck(false)})},
                {"steps",
                 core::Json::MakeArray(
                     {{{"do", "Step"}, {"duration_sec", 0.2}}, {{"do", "Step"}, {"duration_sec", 0.2}}}
                 )},
                {"goal", core::Json::MakeArray({PlayerFinishedCheck(false)})},
            }
        );
        INFO(core::ToCompactJsonText(Response));
        REQUIRE(Response.Contains("result"));
        const core::Json& Report = Response["result"];
        CHECK(Report["passed"] == false);
        CHECK(Report["failure"]["step"] == 0);
        CHECK(Report["failure"]["reason"].AsString()->starts_with("fail_if[0] is true"));
        // The second step never ran.
        CHECK(Report["steps"].Size() == 1u);
    }

    SECTION("WaitUntil gives up after max_sec") {
        const core::Json Response = Session.RunWritten(
            "wait_timeout",
            {
                {"schema_version", 1},
                {"title", "wait for a finish that never comes"},
                {"steps",
                 core::Json::MakeArray(
                     {{{"do", "WaitUntil"}, {"check", PlayerFinishedCheck(true)}, {"max_sec", 0.5}}}
                 )},
                {"goal", core::Json::MakeArray({PlayerFinishedCheck(true)})},
            }
        );
        INFO(core::ToCompactJsonText(Response));
        REQUIRE(Response.Contains("result"));
        const core::Json& Report = Response["result"];
        CHECK(Report["passed"] == false);
        CHECK(Report["failure"]["step"] == 0);
        CHECK(Report["failure"]["reason"].AsString()->find("stayed false") != std::string::npos);
        CHECK(Report["frames"].AsU64().value_or(0u) >= 30u);
    }
}

TEST_CASE("playtest_run: a malformed scenario is refused before anything runs", "[agent][playtest]") {
    using namespace plana;
    games::third_person_sample::ThirdPersonSampleModule Module;
    PlaytestSession Session(Module, "game://scenes/third_person_sample.scene.json");
    REQUIRE(Session.Initialized);
    const u64 TickBefore = Session.Engine.GetStats().FramesExecuted;

    const core::Json Step = {{"do", "Step"}, {"duration_sec", 0.1}};
    const core::Json Goal = PlayerFinishedCheck(true);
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

TEST_CASE("playtest_run: Use presses interact only on the entity the player looks at", "[agent][playtest]") {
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
    // The title waits for "interact"; then run to the lobby door.
    const Json Start = Json::MakeArray({
        {{"do", "Step"}, {"duration_sec", 0.1}, {"press", Json::MakeArray({"interact"})}},
        {{"do", "Check"}, {"check", StateIs("equals", "Playing")}},
        {{"do", "MoveTo"},
         {"position", Json::MakeArray({0.0, 0.0, 7.5})},
         {"input", {{"keys", Json::MakeArray({"KeyW", "LeftShift"})}}}},
    });

    SECTION("the door the player aims at opens") {
        Json Steps = Start;
        Steps.PushBack({{"do", "Use"}, {"entity", "LobbyDoor"}, {"aim_at", Json::MakeArray({0.0, 1.2, 6.0})}});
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

    SECTION("aiming away from the door refuses the press and says what the player focuses") {
        Json Steps = Start;
        Steps.PushBack({{"do", "Use"}, {"entity", "LobbyDoor"}, {"aim_at", Json::MakeArray({0.0, 3.0, 20.0})}});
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
        CHECK(Report["failure"]["step"] == 3);
        CHECK(Report["failure"]["reason"].AsString()->starts_with("the interactor focuses"));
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

        // On the title the character does not move.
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
