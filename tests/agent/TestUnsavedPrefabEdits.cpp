// A new prefab instance whose root value was changed outlives Stop, a save and a crash.

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include "PrefabYard.h"
#include "plana/agent/EditorCommandRegistry.h"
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

void CheckStops(Yard& Game) {
    const core::Result<core::Json> Stopped = Game.Try("sim_stop", core::Json::MakeObject());
    INFO(test::WhyFailed(Stopped));
    CHECK(Stopped.has_value());
}

// A save may refuse, but what is on disk after it has to open.
void CheckOpensAfterSave(Yard& Game) {
    Game.Attempt("scene_save");
    const core::Result<void> Opened = Game.Reopen();
    INFO("reopen: " << test::WhyFailed(Opened));
    REQUIRE(Opened.has_value());
    CHECK(Game.Find(Yard::PostUuid).IsValid());
}

[[nodiscard]] bool CastsShadows(const Yard& Game, std::string_view Uuid) {
    return Game.GetWorld().Get<world::MeshComponent>(Game.Find(Uuid)).CastShadows;
}

// Ends the run as a crash does: the file with the unsaved edits stays, and the next run finds it.
void CrashAndRestart(Yard& Game, const std::filesystem::path& KeptFile) {
    const std::filesystem::path Copy = KeptFile.string() + ".copy";
    Game.GetCommands().AutosaveUnsavedEdits(
        agent::UnsavedEditsFile::TimePoint{} + agent::UnsavedEditsFile::WriteInterval
    );
    std::filesystem::copy_file(KeptFile, Copy);
    Game.Close();
    std::filesystem::copy_file(Copy, KeptFile, std::filesystem::copy_options::overwrite_existing);
    REQUIRE(Game.Open());
    Game.GetCommands().GetUnsavedEditsFile().Open(KeptFile);
    REQUIRE(Game.GetCommands().GetUnsavedEditsFile().TryGetLeftover().has_value());
}

}  // namespace

TEST_CASE("A new prefab instance with a changed root value survives Stop and a save", "[agent][prefab][reopen]") {
    Yard Game;
    REQUIRE(Game.Open());
    std::string Placed;
    SECTION("placed") {
        Placed = Game.Make("prefab_spawn", {{"prefab", Yard::LampPath}, {"name", "Placed"}});
    }
    SECTION("duplicated") {
        Placed = Game.Make("entity_duplicate", {{"uuid", Yard::FirstLampUuid}});
    }
    Game.Do("entity_patch", {{"uuid", Placed}, {"components", {{"Mesh", {{"cast_shadows", false}}}}}});
    Game.Play();

    CheckStops(Game);
    CHECK_FALSE(Game.GetEngine().HasPlayStarted());
    REQUIRE(Game.Find(Placed).IsValid());
    CHECK_FALSE(CastsShadows(Game, Placed));
    CheckOpensAfterSave(Game);
    CHECK(Game.Find(Placed).IsValid());
}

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
