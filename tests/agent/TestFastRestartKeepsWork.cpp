// What no file has yet outlives a Fast Restart.

#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>

#include "PrefabYard.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/runtime/MaterialOverrides.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

using Yard = test::PrefabYard;

}  // namespace

TEST_CASE("A Fast Restart keeps the unsaved material looks", "[agent][unsaved_edits][material]") {
    constexpr std::string_view Cloth = "engine://models/toon_test_kit/toon_test_kit.gltf/mat_5";
    Yard Game;
    REQUIRE(Game.Open());
    Game.Do("material_patch", {{"path", Cloth}, {"fields", {{"role", "Hair"}}}});
    const std::string File = (Game.GameRoot.Path / "fast_restart.json").string();
    REQUIRE(Game.GetEngine().WriteFastRestart(File));
    REQUIRE(Game.Reopen());
    REQUIRE(runtime::CaptureMaterialOverrides(Game.GetEngine()).IsEmpty());
    REQUIRE(Game.GetEngine().LoadFastRestart(File));
    const core::Json Looks = runtime::CaptureMaterialOverrides(Game.GetEngine());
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
