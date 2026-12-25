// Edits made while the game plays, and the play controls in moments they were not made for.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <string>

#include "PrefabYard.h"
#include "TestGpu.h"
#include "TestResult.h"
#include "TestRuntimeConfig.h"
#include "plana/agent/SceneRecorder.h"
#include "plana/core/Json.h"
#include "plana/core/Uuid.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/ActiveCamera.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

using namespace plana;
using test::PrefabYard;

namespace {

constexpr const char* BallUuid = "018f3a10-0000-4000-8000-0000000000f1";

[[nodiscard]] core::WorldPosition64 PlaceOf(const PrefabYard& Yard, const std::string& Uuid) {
    return Yard.GetWorld().Get<world::TransformComponent>(Yard.Find(Uuid)).Position;
}

void AddBall(const PrefabYard& Yard) {
    core::Json Scene = PrefabYard::MakeYard();
    Scene["entities"].PushBack({
        {"uuid", BallUuid},
        {"name", "Ball"},
        {"components",
         {{"Transform", {{"position", {0.0, 50.0, 7.0}}}},
          {"Collider", core::Json::MakeObject()},
          {"RigidBody", {{"motion_kind", "Dynamic"}}}}},
    });
    Yard.Write(PrefabYard::YardPath, Scene);
}

}  // namespace

TEST_CASE("Moving a falling body along one axis while playing keeps its height in the scene", "[agent][play_stop]") {
    PrefabYard Yard;
    AddBall(Yard);
    REQUIRE(Yard.Open());
    f64 SceneHeight = 50.0;
    SECTION("the height of the file") {}
    SECTION("the height of an unsaved edit") {
        SceneHeight = 60.0;
        Yard.Do(
            "entity_patch",
            {{"uuid", BallUuid}, {"components", {{"Transform", {{"position", {0.0, 60.0, 7.0}}}}}}}
        );
    }
    Yard.Play(30);
    const f64 Falling = PlaceOf(Yard, BallUuid).Y;
    REQUIRE(Falling < SceneHeight);
    const core::Json OnlyX{{"Transform", {{"position", core::Json::MakeArray({5.0, nullptr, nullptr})}}}};
    Yard.Do("entity_patch", {{"uuid", BallUuid}, {"components", OnlyX}});
    CHECK(PlaceOf(Yard, BallUuid) == core::WorldPosition64{5.0, Falling, 7.0});

    REQUIRE(Yard.GetEngine().StopPlay());
    CHECK(PlaceOf(Yard, BallUuid) == core::WorldPosition64{5.0, SceneHeight, 7.0});
}

TEST_CASE("null keeps a number only where there is one", "[agent]") {
    PrefabYard Yard;
    REQUIRE(Yard.Open());
    const core::Json Longer{{"Transform", {{"position", core::Json::MakeArray({5.0, nullptr, nullptr, 1.0})}}}};
    CHECK_FALSE(Yard.Try("entity_patch", {{"uuid", PrefabYard::PostUuid}, {"components", Longer}}));
    const core::Json NotThere{{"Camera", {{"order", nullptr}}}};
    CHECK_FALSE(Yard.Try("entity_patch", {{"uuid", PrefabYard::PostUuid}, {"components", NotThere}}));
}

TEST_CASE("No prefab is made of what a running game changed", "[agent][prefab][play_stop]") {
    PrefabYard Yard;
    REQUIRE(Yard.Open());
    const core::Json Params{{"uuid", PrefabYard::PostUuid}, {"path", "game://prefabs/post.prefab.json"}};
    Yard.PlayAndPause(3);
    CHECK(test::FailureMessage(Yard.Try("prefab_create", Params)).contains("sim_stop"));
    REQUIRE(Yard.GetEngine().StopPlay());
    CHECK(Yard.Try("prefab_create", Params));
}

TEST_CASE("A new empty scene has its player in the first play", "[agent][play_stop]") {
    PrefabYard Yard;
    REQUIRE(Yard.Open());
    const std::string Player = core::Uuid::FromName("plana://player_slot/0").ToString();
    Yard.Do("scene_clear");
    Yard.Play();
    CHECK(Yard.HasEntity(Player));
}

TEST_CASE("Two equal cameras choose the same one in every play", "[agent][play_stop]") {
    PrefabYard Yard;
    REQUIRE(Yard.Open());
    const core::Json Camera{{"Transform", core::Json::MakeObject()}, {"Camera", core::Json::MakeObject()}};
    const std::string Later = "018f3a10-0000-4000-8000-0000000000f9";
    const std::string Earlier = "018f3a10-0000-4000-8000-0000000000f8";
    for (const std::string& Uuid : {Later, Earlier}) {
        Yard.Do("entity_spawn", {{"uuid", Uuid}, {"name", "Camera"}, {"components", Camera}});
    }
    const auto FindActive = [&Yard] {
        const world::World& World = Yard.GetWorld();
        return World.GetUuid(world::SelectActiveCamera(World).Entity).ToString();
    };
    CHECK(FindActive() == Earlier);
    Yard.PlayAndPause(3);
    REQUIRE(Yard.GetEngine().StopPlay());
    CHECK(FindActive() == Earlier);
}

TEST_CASE("A rewind that is still replaying cannot be paused halfway", "[agent][rewind]") {
    PrefabYard Yard;
    REQUIRE(Yard.Open());
    Yard.PlayAndPause(1300);
    runtime::Runtime& Engine = Yard.GetEngine();
    const f64 Target = Engine.GetRewindTimeline().LengthSec * 0.95;
    Yard.MoveTo(PrefabYard::PostUuid, 1.0);
    REQUIRE(Engine.RewindTo(Target));
    REQUIRE(Engine.GetRewindTimeline().Seeking);
    CHECK_FALSE(Yard.Try("sim_set_paused", {{"paused", true}}));
    CHECK_FALSE(Yard.Try("sim_step", {{"frames", 1}}));
    for (u32 Frame = 0; Frame < 200 && Engine.GetRewindTimeline().Seeking; ++Frame) {
        REQUIRE(Engine.StepFrame());
    }
    CHECK(Engine.IsSimulationPaused());
    CHECK(Engine.GetRewindTimeline().CurrentSec == Catch::Approx(Target).margin(0.02));
}

TEST_CASE("A recording leaves the play as the person set it meanwhile", "[agent][gpu]") {
    PrefabYard Yard;
    if (!Yard.Open(test::MakeGpuSceneConfig("plana-play-recording", {}, 64, 64))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 device for the recording test");
    }
    runtime::Runtime& Engine = Yard.GetEngine();
    REQUIRE(Yard.GetCommands().StartRecording("capture/play.png", {.FrameCount = 8, .StillCount = 2}));
    Engine.StepFrames(3);
    REQUIRE(Engine.HasPlayStarted());
    SECTION("nobody touches it: paused again, as before") {
        Engine.StepFrames(8);
        CHECK(Engine.IsSimulationPaused());
    }
    SECTION("Stop ends the play") {
        REQUIRE(Engine.StopPlay());
        Engine.StepFrames(8);
        CHECK_FALSE(Engine.HasPlayStarted());
        CHECK(Engine.IsSimulationPaused());
    }
}
