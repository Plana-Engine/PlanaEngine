// Behaviors in a running Runtime: ai.run_behaviors moves an AI controller between the states of its `.behavior.json`
// on what the entity it steers perceives, on time and on the game's events; the file format refuses what it cannot
// run.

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
#include "plana/ai/Behavior.h"
#include "plana/ai/Perception.h"
#include "plana/core/Json.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Time.h"
#include "plana/world/World.h"

namespace {

using namespace plana;

// A watcher's states: patrol -> chase on sight, chase -> patrol on the "calm" event (before the others, so it wins),
// chase -> search after 0.5 s without sight, search -> chase on sight, search -> patrol after 1 s.
constexpr std::string_view WatcherBehavior = R"({
    "schema_version": 1,
    "initial_state": "patrol",
    "transitions": [
        {"from": "patrol", "to": "chase", "when": "SeesTarget"},
        {"from": "chase", "to": "patrol", "when": "Event", "event": "calm"},
        {"from": "chase", "to": "search", "when": "LostTarget", "after_sec": 0.5},
        {"from": "search", "to": "chase", "when": "SeesTarget"},
        {"from": "search", "to": "patrol", "when": "TimeInState", "after_sec": 1.0}
    ]
})";
constexpr const char* WatcherPath = "engine://ai/watcher.behavior.json";

// A Runtime over a temporary content root that holds the watcher's behavior file, with a watcher at the origin looking
// down -Z and a target behind it. The watcher's controller runs the behavior on what the watcher sees.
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
        World.AddOrReplace<world::TransformComponent>(Target).Position = {0.0, 0.0, 20.0};
        World.AddOrReplace<ai::PerceivableComponent>(Target);
    }
    WatcherScene(const WatcherScene&) = delete;
    WatcherScene& operator=(const WatcherScene&) = delete;
    ~WatcherScene() {
        Engine.Shutdown();
    }

    void MoveTarget(f64 ZM) {
        Engine.GetWorld().Get<world::TransformComponent>(Target).Position = {0.0, 0.0, ZM};
    }
    [[nodiscard]] core::StringId State() {
        const auto* Behavior = Engine.GetWorld().TryGet<ai::BehaviorRuntimeComponent>(Controller);
        REQUIRE(Behavior != nullptr);
        return Behavior->State;
    }
    // Ticks in DurationSec at the game's tick rate, rounded to the nearest.
    [[nodiscard]] u64 TicksIn(f64 DurationSec) {
        const auto* Tick = std::as_const(Engine.GetWorld()).TryGetResource<world::FixedTime>();
        REQUIRE(Tick != nullptr);
        return static_cast<u64>(std::round(DurationSec / Tick->DeltaSec));
    }
};

core::Result<ai::BehaviorDescription> ParseBehavior(std::string_view Text) {
    const std::optional<core::Json> Root = core::Json::Parse(Text);
    REQUIRE(Root.has_value());
    return ai::BehaviorFormat::Parse(Root.value_or(core::Json{}), "test.behavior.json");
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

    // Behind the watcher, the target is not seen: it stays in its first state.
    REQUIRE(Scene.Engine.StepFrames(10) == 10ULL);
    CHECK(Scene.State() == "patrol"_id);

    // In front of it: chase, the tick it is seen.
    Scene.MoveTarget(-5.0);
    REQUIRE(Scene.Engine.StepFrames(1) == 1ULL);
    CHECK(Scene.State() == "chase"_id);

    // Gone behind again: still chasing a tick before 0.5 s, searching at 0.5 s.
    Scene.MoveTarget(20.0);
    const u64 LoseTicks = Scene.TicksIn(0.5);
    REQUIRE(Scene.Engine.StepFrames(LoseTicks - 1) == LoseTicks - 1);
    CHECK(Scene.State() == "chase"_id);
    REQUIRE(Scene.Engine.StepFrames(1) == 1ULL);
    CHECK(Scene.State() == "search"_id);

    // Searching 1 s without seeing it: back to patrol, not a tick sooner.
    const u64 SearchTicks = Scene.TicksIn(1.0);
    REQUIRE(Scene.Engine.StepFrames(SearchTicks - 1) == SearchTicks - 1);
    CHECK(Scene.State() == "search"_id);
    REQUIRE(Scene.Engine.StepFrames(1) == 1ULL);
    CHECK(Scene.State() == "patrol"_id);
}

TEST_CASE("A behavior takes the game's events and the first transition that holds", "[ai][behavior][runtime]") {
    const test::ScopedConsoleSilence Quiet;
    WatcherScene Scene;
    world::World& World = Scene.Engine.GetWorld();
    Scene.MoveTarget(-5.0);
    REQUIRE(Scene.Engine.StepFrames(2) == 2ULL);
    CHECK(Scene.State() == "chase"_id);

    // An event with another name does nothing; "calm" ends the chase though the watcher still sees the target, because
    // its transition comes first. The next tick it sees the target again.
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

    // A controller that steers nothing sees nothing, though the target stands in front of the watcher.
    World.Get<ai::AiControllerComponent>(Scene.Controller).Controlled = {};
    Scene.MoveTarget(-5.0);
    REQUIRE(Scene.Engine.StepFrames(2) == 2ULL);
    CHECK(Scene.State() == "patrol"_id);

    // Pointed at the watcher again, it sees through the watcher's eyes and chases.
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
    CHECK(Watcher->Transitions[2].When == ai::BehaviorCondition::LostTarget);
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
        R"({"schema_version": 1, "initial_state": "a", "transitions": [{"from": "a", "to": "b", "when": "Event"}]})",
        "event"
    );
    CheckRefused(
        R"({"schema_version": 1, "initial_state": "a",
            "transitions": [{"from": "a", "to": "b", "when": "Arrived", "event": "x"}]})",
        "event"
    );
}
