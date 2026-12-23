// Unsaved work outlives a crash, a Fast Restart, a rewind and Stop, and the values a person can type do not end the
// engine.

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "PrefabYard.h"
#include "TestValueOf.h"
#include "ThirdPersonSampleSession.h"
#include "plana/agent/EditSource.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/MaterialOverrides.h"
#include "plana/agent/UnsavedEditsFile.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

using Yard = test::PrefabYard;

// Ends the run as a crash does: the file with the unsaved edits stays, and the next run finds it.
void CrashAndRestart(Yard& Game, const std::filesystem::path& KeptFile) {
    const std::filesystem::path Copy = KeptFile.string() + ".copy";
    Game.GetCommands().KeepUnsavedEdits(agent::UnsavedEditsFile::TimePoint{} + agent::UnsavedEditsFile::WriteInterval);
    std::filesystem::copy_file(KeptFile, Copy);
    Game.Close();
    std::filesystem::copy_file(Copy, KeptFile, std::filesystem::copy_options::overwrite_existing);
    REQUIRE(Game.Open());
    Game.GetCommands().GetUnsavedEditsFile().Open(KeptFile);
    REQUIRE(Game.GetCommands().GetUnsavedEditsFile().GetLeftover().has_value());
}

[[nodiscard]] f64 GetLodDistance(const runtime::Runtime& Engine) {
    const core::Json Live = Engine.GetWorld().TuningToJson("animation", core::FieldFilter::Saved);
    return test::ValueOf(Live["lod_half_rate_distance_m"].AsF64());
}

[[nodiscard]] core::Json SetLodDistance(f64 Meters) {
    return {{"domain", "animation"}, {"patch", {{"lod_half_rate_distance_m", Meters}}}};
}

}  // namespace

TEST_CASE("Restore brings back a new prefab instance whose root was changed", "[agent][unsaved_edits][reopen]") {
    Yard Game;
    REQUIRE(Game.Open());
    const std::filesystem::path KeptFile = Game.GameRoot.Path / "unsaved_edits.json";
    Game.GetCommands().GetUnsavedEditsFile().Open(KeptFile);
    const std::string Placed = Game.Make("prefab_spawn", {{"prefab", Yard::LampPath}, {"name", "Placed"}});
    Game.Do("entity_patch", {{"uuid", Placed}, {"components", {{"Mesh", {{"cast_shadows", false}}}}}});
    CrashAndRestart(Game, KeptFile);

    const core::Result<core::Json> Restored = Game.Try("scene_recover", core::Json::MakeObject());
    INFO(test::WhyFailed(Restored));
    REQUIRE(Restored.has_value());
    REQUIRE(Game.Find(Placed).IsValid());
    CHECK_FALSE(Game.GetWorld().Get<world::MeshComponent>(Game.Find(Placed)).CastShadows);
}

TEST_CASE("Discard after a failed Restore leaves none of the edits behind", "[agent][unsaved_edits]") {
    Yard Game;
    REQUIRE(Game.Open());
    const std::filesystem::path KeptFile = Game.GameRoot.Path / "unsaved_edits.json";
    Game.GetCommands().GetUnsavedEditsFile().Open(KeptFile);
    Game.Do(
        "entity_spawn",
        {{"name", "Fence"},
         {"components", {{"Transform", core::Json::MakeObject()}, {"PointLight", core::Json::MakeObject()}}}}
    );
    CrashAndRestart(Game, KeptFile);
    // A component this build does not have, as after a component was renamed.
    Game.Close();
    std::string Text;
    {
        std::ifstream Stream(KeptFile);
        Text.assign(std::istreambuf_iterator<char>(Stream), {});
    }
    const usize At = Text.find("PointLight");
    REQUIRE(At != std::string::npos);
    std::ofstream(KeptFile) << Text.replace(At, std::string_view("PointLight").size(), "GoneComponent");
    REQUIRE(Game.Open());
    Game.GetCommands().GetUnsavedEditsFile().Open(KeptFile);

    REQUIRE_FALSE(Game.Try("scene_recover", core::Json::MakeObject()));
    Game.Do("scene_recover", {{"discard", true}});
    CHECK(Game.GetEngine().GetSceneEdits().IsEmpty());
    Game.Attempt("scene_save");
    CHECK_FALSE(Game.ReadText(Yard::YardPath).contains("GoneComponent"));
}

TEST_CASE("A Fast Restart keeps the unsaved material looks", "[agent][unsaved_edits][material]") {
    constexpr std::string_view Cloth = "engine://models/toon_test_kit/mat_5";
    Yard Game;
    REQUIRE(Game.Open());
    Game.Do("material_patch", {{"path", Cloth}, {"fields", {{"role", "Hair"}}}});
    const std::string File = (Game.GameRoot.Path / "fast_restart.json").string();
    REQUIRE(Game.GetEngine().WriteFastRestart(File));
    REQUIRE(Game.Reopen());
    REQUIRE(agent::CaptureMaterialOverrides(Game.GetEngine()).IsEmpty());
    REQUIRE(Game.GetEngine().LoadFastRestart(File));
    const core::Json Looks = agent::CaptureMaterialOverrides(Game.GetEngine());
    REQUIRE(Looks.Contains(Cloth));
    CHECK(Looks[Cloth]["role"] == "Hair");
}

TEST_CASE("A Fast Restart keeps a new scene that has no file yet", "[agent][unsaved_edits]") {
    Yard Game;
    REQUIRE(Game.Open());
    Game.Do("scene_clear", {{"scene_name", "new"}});
    Game.Do("entity_spawn", {{"name", "Fence"}});
    const std::string File = (Game.GameRoot.Path / "fast_restart.json").string();
    const core::Result<void> Written = Game.GetEngine().WriteFastRestart(File);
    INFO(test::WhyFailed(Written));
    REQUIRE(Written.has_value());
    REQUIRE(Game.Reopen());
    REQUIRE(Game.GetEngine().LoadFastRestart(File));
    CHECK(Game.GetWorld().FindEntityByName("Fence").IsValid());
    CHECK(Game.GetEngine().GetLoadedScenePath().empty());
}

TEST_CASE("A tuning value changed while playing outlives a rewind and Stop", "[agent][rewind][play_stop]") {
    test::ThirdPersonSampleSession Session(test::SampleSessionStart::PlayerJoined);
    REQUIRE(Session.Initialized);
    REQUIRE(Session.Engine.StepFrames(60) == 60u);
    Session.Engine.SetSimulationPaused(true);
    REQUIRE(Session.Engine.StepFrames(1) == 1u);
    const agent::EditSource Person = agent::EditSource::Human();
    agent::EditorCommandRegistry Commands(Session.Engine);
    REQUIRE(Commands.Invoke("tuning_patch", SetLodDistance(33.0), Person));
    REQUIRE(Session.Engine.StepFrames(1) == 1u);

    REQUIRE(Commands.Invoke("sim_rewind", {{"time_sec", 0.5}}, Person));
    CHECK(GetLodDistance(Session.Engine) == 33.0);
    REQUIRE(Commands.Invoke("sim_stop", core::Json::MakeObject(), Person));
    CHECK(GetLodDistance(Session.Engine) == 33.0);
}

// Each of these ended the process in a physics assertion, so a failure stops the test without a message.
TEST_CASE("A fast initial velocity does not end the engine", "[agent][physics][value_limits]") {
    Yard Game;
    REQUIRE(Game.Open());
    core::Json Body = core::Json::MakeObject();
    SECTION("spin") {
        Body["initial_angular_velocity_rad_per_sec"] = {60.0, 0.0, 0.0};
    }
    SECTION("speed") {
        Body["initial_linear_velocity_mps"] = {1000.0, 0.0, 0.0};
    }
    Game.Attempt(
        "entity_patch",
        {{"uuid", Yard::PostUuid}, {"components", {{"Collider", core::Json::MakeObject()}, {"RigidBody", Body}}}}
    );
    Game.Play();
    Game.Do("sim_stop");
    Game.Attempt("scene_save");
    REQUIRE(Game.Reopen());
    Game.Play();
    CHECK(Game.Find(Yard::PostUuid).IsValid());
}

TEST_CASE("A flat mesh collider can move as a kinematic body", "[agent][physics][value_limits]") {
    Yard Game;
    REQUIRE(Game.Open());
    std::string Shape;
    SECTION("hull") {
        Shape = "ConvexHull";
    }
    SECTION("triangles") {
        Shape = "StaticTriangleMesh";
    }
    Game.Attempt(
        "entity_patch",
        {{"uuid", Yard::PostUuid},
         {"components",
          {{"Collider", {{"shape", Shape}, {"mesh_asset_path", "engine://primitives/plane"}}},
           {"RigidBody", {{"motion_kind", "Kinematic"}}}}}}
    );
    Game.Play();
    CHECK(Game.Find(Yard::PostUuid).IsValid());
}

TEST_CASE("An enormous scale does not end the engine", "[agent][physics][value_limits]") {
    Yard Game;
    REQUIRE(Game.Open());
    Game.Attempt(
        "entity_patch",
        {{"uuid", Yard::PostUuid},
         {"components",
          {{"Transform", {{"scale", {1.0e8, 1.0e8, 1.0e8}}}},
           {"Collider", core::Json::MakeObject()},
           {"RigidBody", core::Json::MakeObject()}}}}
    );
    Game.Play();
    CHECK(Game.Find(Yard::PostUuid).IsValid());
}
