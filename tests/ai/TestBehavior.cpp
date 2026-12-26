#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <cmath>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/ai/Behavior.h"
#include "plana/ai/Perception.h"
#include "plana/core/Json.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

constexpr std::string_view WatcherBehavior = R"({
    "schema_version": 1,
    "initial_state": "patrol",
    "transitions": [
        {"from": "patrol", "to": "chase", "when": "SeesTarget"},
        {"from": "chase", "to": "patrol", "when": "Event", "event": "calm"},
        {"from": "chase", "to": "search", "when": "NotSeenFor", "after_sec": 0.5},
        {"from": "search", "to": "chase", "when": "SeesTarget"},
        {"from": "search", "to": "patrol", "when": "TimeInState", "after_sec": 1.0}
    ]
})";
constexpr const char* WatcherPath = "engine://ai/watcher.behavior.json";

struct WatcherScene {
    test::ScopedTemporaryDirectory Content{"plana_behavior"};
    runtime::Runtime Engine;
    world::EntityId Watcher{};
    world::EntityId Controller{};
    world::EntityId Target{};

    WatcherScene() {
        std::filesystem::create_directories(Content.Path / "ai");
        runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-behavior-test");
        Config.ContentRootDirectory = Content.Path.generic_string();
        REQUIRE(Engine.Initialize(Config));
        REQUIRE(Engine.GetVfs().WriteTextAtomic(WatcherPath, WatcherBehavior));
        world::World& World = Engine.GetWorld();
        Watcher = World.Spawn("Watcher");
        World.AddOrReplace<world::TransformComponent>(Watcher);
        World.AddOrReplace<ai::PerceptionComponent>(Watcher);
        Controller = World.Spawn("WatcherController");
        World.AddOrReplace<ai::AiControllerComponent>(Controller).Controlled = World.MakeRef(Watcher);
        World.AddOrReplace<ai::BehaviorComponent>(Controller).Behavior = core::BehaviorPath(WatcherPath);
        Target = World.Spawn("Target");
        World.AddOrReplace<world::TransformComponent>(Target, world::TransformComponent{.Position = {0.0, 0.0, 20.0}});
        World.AddOrReplace<ai::PerceivableComponent>(Target);
    }
    WatcherScene(const WatcherScene&) = delete;
    WatcherScene& operator=(const WatcherScene&) = delete;
    ~WatcherScene() {
        Engine.Shutdown();
    }

    void MoveTarget(f64 ZM) {
        {
            auto Edited = Engine.GetWorld().Get<world::TransformComponent>(Target);
            Edited.Position = {0.0, 0.0, ZM};
            Engine.GetWorld().Set(Target, Edited);
        }
    }
    [[nodiscard]] core::StringId State() {
        const auto* Behavior = Engine.GetWorld().TryGet<ai::BehaviorRuntimeComponent>(Controller);
        REQUIRE(Behavior != nullptr);
        return Behavior->State;
    }
    [[nodiscard]] u64 TicksIn(f64 DurationSec) {
        const auto* Tick = std::as_const(Engine.GetWorld()).TryGetResource<world::FixedTime>();
        REQUIRE(Tick != nullptr);
        return static_cast<u64>(std::round(DurationSec / Tick->DeltaSec));
    }
};

core::Result<ai::BehaviorDescription> ParseBehavior(std::string_view Text) {
    const core::Result<core::Json> Root = core::Json::Parse(Text);
    REQUIRE(Root.has_value());
    return ai::BehaviorFormat::Parse(test::ValueOf(Root), "test.behavior.json");
}

void CheckRefused(std::string_view Text, std::string_view Reason) {
    const core::Result<ai::BehaviorDescription> Parsed = ParseBehavior(Text);
    REQUIRE_FALSE(Parsed);
    CHECK_THAT(Parsed.error().Message, Catch::Matchers::ContainsSubstring(std::string(Reason)));
}

}  // namespace

TEST_CASE("A behavior moves between states on sight, lost sight and time", "[ai][behavior][runtime]") {
    const test::ScopedConsoleSilence Quiet;
    WatcherScene Scene;

    REQUIRE(Scene.Engine.StepFrames(10) == 10ULL);
    CHECK(Scene.State() == "patrol"_id);

    Scene.MoveTarget(-5.0);
    REQUIRE(Scene.Engine.StepFrames(1) == 1ULL);
    CHECK(Scene.State() == "chase"_id);

    Scene.MoveTarget(20.0);
    const u64 LoseTicks = Scene.TicksIn(0.5);
    REQUIRE(Scene.Engine.StepFrames(LoseTicks - 1) == LoseTicks - 1);
    CHECK(Scene.State() == "chase"_id);
    REQUIRE(Scene.Engine.StepFrames(1) == 1ULL);
    CHECK(Scene.State() == "search"_id);

    const u64 SearchTicks = Scene.TicksIn(1.0);
    REQUIRE(Scene.Engine.StepFrames(SearchTicks - 1) == SearchTicks - 1);
    CHECK(Scene.State() == "search"_id);
    REQUIRE(Scene.Engine.StepFrames(1) == 1ULL);
    CHECK(Scene.State() == "patrol"_id);
}

TEST_CASE(
    "A behavior's time in a state is simulated time: a pause adds none and slow motion adds less",
    "[ai][behavior][runtime]"
) {
    const test::ScopedConsoleSilence Quiet;
    WatcherScene Scene;
    Scene.MoveTarget(-5.0);
    REQUIRE(Scene.Engine.StepFrames(1) == 1ULL);
    Scene.MoveTarget(20.0);
    REQUIRE(Scene.Engine.StepFrames(Scene.TicksIn(0.5)) == Scene.TicksIn(0.5));
    REQUIRE(Scene.State() == "search"_id);
    const u64 SearchTicks = Scene.TicksIn(1.0);

    Scene.Engine.SetSimulationPaused(true);
    REQUIRE(Scene.Engine.StepFrames(SearchTicks) == SearchTicks);
    Scene.Engine.SetSimulationPaused(false);
    REQUIRE(Scene.Engine.StepFrames(1) == 1ULL);
    CHECK(Scene.State() == "search"_id);

    Scene.Engine.SetPlaySpeed(0.25);
    REQUIRE(Scene.Engine.StepFrames(SearchTicks) == SearchTicks);
    Scene.Engine.SetPlaySpeed(1.0);
    REQUIRE(Scene.Engine.StepFrames(1) == 1ULL);
    CHECK(Scene.State() == "search"_id);

    REQUIRE(Scene.Engine.StepFrames(SearchTicks) == SearchTicks);
    CHECK(Scene.State() == "patrol"_id);
}

TEST_CASE("A behavior takes the game's events and the first transition that holds", "[ai][behavior][runtime]") {
    const test::ScopedConsoleSilence Quiet;
    WatcherScene Scene;
    world::World& World = Scene.Engine.GetWorld();
    Scene.MoveTarget(-5.0);
    REQUIRE(Scene.Engine.StepFrames(2) == 2ULL);
    CHECK(Scene.State() == "chase"_id);

    World.SendRequest(ai::BehaviorEventRequest{.Agent = World.MakeRef(Scene.Controller), .Event = "loud"_id});
    REQUIRE(Scene.Engine.StepFrames(1) == 1ULL);
    CHECK(Scene.State() == "chase"_id);
    World.SendRequest(ai::BehaviorEventRequest{.Agent = World.MakeRef(Scene.Controller), .Event = "calm"_id});
    REQUIRE(Scene.Engine.StepFrames(1) == 1ULL);
    CHECK(Scene.State() == "patrol"_id);
    REQUIRE(Scene.Engine.StepFrames(1) == 1ULL);
    CHECK(Scene.State() == "chase"_id);
}

TEST_CASE("A behavior reads the senses of the entity its controller steers", "[ai][behavior][runtime]") {
    const test::ScopedConsoleSilence Quiet;
    WatcherScene Scene;
    world::World& World = Scene.Engine.GetWorld();

    World.Get<ai::AiControllerComponent>(Scene.Controller).Controlled = {};
    Scene.MoveTarget(-5.0);
    REQUIRE(Scene.Engine.StepFrames(2) == 2ULL);
    CHECK(Scene.State() == "patrol"_id);

    World.Get<ai::AiControllerComponent>(Scene.Controller).Controlled = World.MakeRef(Scene.Watcher);
    REQUIRE(Scene.Engine.StepFrames(1) == 1ULL);
    CHECK(Scene.State() == "chase"_id);
}

TEST_CASE("A behavior file is read, and refused when it cannot run", "[ai][behavior]") {
    const core::Result<ai::BehaviorDescription> Watcher = ParseBehavior(WatcherBehavior);
    REQUIRE(Watcher);
    CHECK(Watcher->InitialState == "patrol"_id);
    REQUIRE(Watcher->Transitions.size() == 5u);
    CHECK(Watcher->Transitions[1].Event == "calm"_id);
    CHECK(Watcher->Transitions[2].When == ai::BehaviorCondition::NotSeenFor);
    CHECK(Watcher->Transitions[2].AfterSec == 0.5f);

    CheckRefused(R"({"schema_version": 2, "initial_state": "a"})", "schema_version");
    CheckRefused(R"({"schema_version": 1, "initial_state": ""})", "initial_state");
    CheckRefused(R"({"schema_version": 1, "initial_state": "a", "states": []})", "states");
    CheckRefused(
        R"({"schema_version": 1, "initial_state": "a", "transitions": [{"from": "a", "to": "b", "when": "Sees"}]})",
        "Sees"
    );
    CheckRefused(
        R"({"schema_version": 1, "initial_state": "a", "transitions": [{"from": "a", "when": "Arrived"}]})",
        "to"
    );
    CheckRefused(
        R"({"schema_version": 1, "initial_state": "a", "transitions": [{"from": "a", "to": "", "when": "Arrived"}]})",
        "from and to"
    );
    CheckRefused(
        R"({"schema_version": 1, "initial_state": "a",
            "transitions": [{"from": "a", "to": "b", "when": "TimeInState", "after_sec": -1}]})",
        "after_sec"
    );
    CheckRefused(
        R"({"schema_version": 1, "initial_state": "a",
            "transitions": [{"from": "a", "to": "b", "when": "Arrived", "after_sec": 2}]})",
        "after_sec"
    );
    CheckRefused(
        R"({"schema_version": 1, "initial_state": "a", "transitions": [{"from": "a", "to": "b", "when": "Event"}]})",
        "event"
    );
    CheckRefused(
        R"({"schema_version": 1, "initial_state": "a",
            "transitions": [{"from": "a", "to": "b", "when": "Arrived", "event": "x"}]})",
        "event"
    );
    CheckRefused(
        R"({"schema_version": 1, "initial_state": "a",
            "transitions": [{"from": "a", "to": "b", "when": "Arrived"}, {"from": "old", "to": "a", "when": "Arrived"}]})",
        "no transition leads to state 'old'"
    );
}
