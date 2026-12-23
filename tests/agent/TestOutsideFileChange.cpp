// A scene or config file that changes, breaks or goes away outside the Editor costs no unsaved work.

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "PrefabYard.h"
#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/EditSource.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

using Yard = test::PrefabYard;

constexpr std::string_view RescuePath = "game://scenes/rescue.scene.json";

}  // namespace

TEST_CASE("Save As writes the whole scene when its own file can no longer be read", "[agent][outside_change]") {
    Yard Game;
    REQUIRE(Game.Open());
    Game.MoveTo(Yard::PostUuid, 7.0);
    SECTION("deleted") {
        std::filesystem::remove(Game.FileOf(Yard::YardPath));
    }
    SECTION("broken") {
        std::ofstream(Game.FileOf(Yard::YardPath)) << "<<<<<<< HEAD";
    }
    const core::Result<core::Json> Saved = Game.Try("scene_save", {{"path", RescuePath}});
    INFO(test::WhyFailed(Saved));
    REQUIRE(Saved.has_value());
    REQUIRE(Game.GetEngine().LoadScene(RescuePath));
    CHECK(Game.GetX(Yard::PostUuid) == 7.0);
    CHECK(Game.CountBulbs(Yard::FirstLampUuid) == 1u);
}

TEST_CASE("A save never takes an older copy of the scene from another folder", "[agent][outside_change]") {
    const test::ScopedTemporaryDirectory BuildCopy("plana_build_content_copy");
    std::filesystem::create_directories(BuildCopy.Path / "scenes");
    {
        core::Json Old = Yard::MakeYard();
        Old["scene_name"] = "old copy";
        std::ofstream(BuildCopy.Path / "scenes" / "yard.scene.json") << core::ToCanonicalJsonText(Old);
    }
    Yard Game;
    REQUIRE(Game.Open());
    Game.GetEngine().GetVfs().MountDirectory("game", BuildCopy.Path.string(), -1000);
    const std::string Fence = Game.Make("entity_spawn", {{"name", "Fence"}});
    REQUIRE_FALSE(Fence.empty());
    Game.Do("scene_save");
    Game.MoveTo(Fence, 7.0);
    std::filesystem::remove(Game.FileOf(Yard::YardPath));

    std::string_view Target = Yard::YardPath;
    SECTION("Save") {}
    SECTION("Save As") {
        Target = RescuePath;
    }
    const core::Json Params = Target == RescuePath ? core::Json{{"path", RescuePath}} : core::Json::MakeObject();
    if (Game.Try("scene_save", Params)) {
        CHECK(Game.ReadText(Target).contains(Fence));
        CHECK_FALSE(Game.ReadText(Target).contains("old copy"));
    } else {
        CHECK_FALSE(Game.GetEngine().GetSceneEdits().IsEmpty());
    }
}

TEST_CASE("An entity on screen is saved after its file entry went away", "[agent][outside_change]") {
    Yard Game;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-outside-change");
    Config.EnableHotReload = true;
    REQUIRE(Game.Open(Config));
    Game.Do("entity_despawn", {{"uuid", Yard::PostUuid}});
    core::Json Changed = Yard::MakeYard();
    Changed["scene_name"] = "yard, changed outside";
    Game.Write(Yard::YardPath, Changed);
    REQUIRE(Game.GetEngine().PollHotReload() == 1u);
    Game.Do("scene_save");
    if (Game.Find(Yard::PostUuid).IsValid()) {
        Game.MoveTo(Yard::PostUuid, 2.0);
        Game.Do("scene_save");
        REQUIRE(Game.Reopen());
        REQUIRE(Game.Find(Yard::PostUuid).IsValid());
        CHECK(Game.GetX(Yard::PostUuid) == 2.0);
    }
}

TEST_CASE("A config file changed outside keeps the unsaved values of its tuning", "[agent][outside_change]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Content("plana_config_change");
    const std::filesystem::path File = Content.Path / "config" / "animation.json";
    std::filesystem::create_directories(File.parent_path());
    const auto WriteConfig = [&File](f64 QuarterRateDistance) {
        std::ofstream(File) << core::ToCanonicalJsonText({
            {"schema_version", 1},
            {"values", {{"lod_quarter_rate_distance_m", QuarterRateDistance}}},
        });
    };
    WriteConfig(100.0);
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-config-change");
    Config.ContentRootDirectory = Content.Path.string();
    Config.EnableHotReload = true;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    agent::EditorCommandRegistry Commands(Engine);
    const core::Json Patch{{"domain", "animation"}, {"patch", {{"lod_half_rate_distance_m", 77.0}}}};
    REQUIRE(Commands.Invoke("tuning_patch", Patch, agent::EditSource::Human()));

    WriteConfig(120.0);
    Engine.PollHotReload();
    const core::Json Live = Engine.GetWorld().TuningToJson("animation", core::FieldFilter::Saved);
    CHECK(test::ValueOf(Live["lod_half_rate_distance_m"].AsF64()) == 77.0);
    Engine.Shutdown();
}
