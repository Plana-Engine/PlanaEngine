#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <string>
#include <vector>

#include "PrefabYard.h"
#include "TestResult.h"
#include "TestRuntimeConfig.h"
#include "plana/core/Json.h"
#include "plana/core/ParticlePlayback.h"
#include "plana/runtime/ParticleEffectEdits.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Particles.h"
#include "plana/world/World.h"

using namespace plana;
using test::PrefabYard;

namespace {

[[nodiscard]] core::Json Position(f64 Y) {
    return {{"Transform", {{"position", {0.0, Y, 0.0}}}}};
}

void PatchPart(PrefabYard& Yard, const std::string& Uuid, core::Json Components) {
    Yard.Do("entity_patch", {{"uuid", Uuid}, {"components", std::move(Components)}});
}

[[nodiscard]] f64 HeightOf(const PrefabYard& Yard, const std::string& Uuid) {
    return Yard.GetWorld().Get<world::TransformComponent>(Yard.Find(Uuid)).Position.Y;
}

}  // namespace

TEST_CASE("The last edit of a prefab value wins, whichever instance it was made on", "[agent][prefab]") {
    PrefabYard Yard;
    REQUIRE(Yard.Open());
    std::string Earlier = PrefabYard::FirstLampUuid;
    std::string Later = PrefabYard::SecondLampUuid;
    SECTION("the second instance last") {}
    SECTION("the first instance last") {
        std::swap(Earlier, Later);
    }
    const std::string EarlierBulb = Yard.GetBulb(Earlier);
    const std::string LaterBulb = Yard.GetBulb(Later);
    PatchPart(Yard, EarlierBulb, Position(2.0));
    PatchPart(Yard, LaterBulb, Position(3.0));
    PatchPart(Yard, EarlierBulb, {{"Mesh", {{"mesh_asset_path", "engine://primitives/sphere"}}}});

    const core::Json Saved = Yard.Do("scene_save");
    REQUIRE(Saved["prefabs"].Size() == 1u);
    CHECK(Saved["prefabs"][0]["overruled_values"] == 1);
    CHECK(HeightOf(Yard, EarlierBulb) == 3.0);
    CHECK(HeightOf(Yard, LaterBulb) == 3.0);
    CHECK(Yard.GetWorld().Has<world::MeshComponent>(Yard.Find(LaterBulb)));
    CHECK_FALSE(Yard.HasEdits());
}

TEST_CASE("A prefab part deleted on one instance and changed on another can be saved", "[agent][prefab]") {
    PrefabYard Yard;
    REQUIRE(Yard.Open());
    PatchPart(Yard, Yard.GetBulb(PrefabYard::FirstLampUuid), Position(2.0));
    Yard.Do("entity_despawn", {{"uuid", Yard.GetBulb(PrefabYard::SecondLampUuid)}});
    REQUIRE(Yard.Try("scene_save", core::Json::MakeObject()));
    CHECK(Yard.CountBulbs(PrefabYard::FirstLampUuid) == 0u);
    CHECK_FALSE(Yard.HasEdits());
}

TEST_CASE("An edit that a prefab file cannot hold is refused at once", "[agent][prefab]") {
    PrefabYard Yard;
    REQUIRE(Yard.Open());
    const std::string Bulb = Yard.GetBulb(PrefabYard::FirstLampUuid);
    const auto Refused = [&](const core::Json& Params) {
        return test::FailureMessage(Yard.Try("entity_patch", Params)).contains("lamp.prefab.json");
    };
    CHECK(Refused({{"uuid", Bulb}, {"remove_components", {"ChildOf"}}}));
    CHECK(Refused({{"uuid", Bulb}, {"components", {{"ChildOf", {{"parent", PrefabYard::PostUuid}}}}}}));
    CHECK(Refused({{"uuid", Bulb}, {"components", {{"ChildOf", {{"parent", PrefabYard::SecondLampUuid}}}}}}));
    CHECK_FALSE(Yard.HasEdits());

    PatchPart(
        Yard,
        PrefabYard::FirstLampUuid,
        {{"Camera", core::Json::MakeObject()}, {"DepthOfField", {{"focus_target", Bulb}}}}
    );
    CHECK(test::FailureMessage(Yard.Try("entity_despawn", {{"uuid", Bulb}})).contains("DepthOfField.focus_target"));
    CHECK(Yard.HasEntity(Bulb));
    Yard.Do("scene_save");
    CHECK_FALSE(Yard.HasEdits());
    Yard.Do("entity_despawn", {{"uuid", PrefabYard::FirstLampUuid}});
    CHECK_FALSE(Yard.HasEntity(Bulb));
}

TEST_CASE("Parts of an instance that no file has yet can be discarded", "[agent][prefab]") {
    PrefabYard Yard;
    REQUIRE(Yard.Open());
    const std::string Lamp = Yard.Make("prefab_spawn", {{"prefab", PrefabYard::LampPath}});
    const std::string Bulb = Yard.GetBulb(Lamp);
    Yard.MoveTo(PrefabYard::PostUuid, 7.0);

    SECTION("one part goes back to what the prefab gives") {
        PatchPart(Yard, Bulb, Position(5.0));
        Yard.Do("scene_discard", {{"uuids", {Bulb}}});
        CHECK(HeightOf(Yard, Bulb) == 1.0);
        CHECK(Yard.HasEntity(Lamp));
        Yard.Undo();
        CHECK(HeightOf(Yard, Bulb) == 5.0);
    }
    SECTION("a deleted part comes back") {
        Yard.Do("entity_despawn", {{"uuid", Bulb}});
        Yard.Do("scene_discard", {{"uuids", {Bulb}}});
        CHECK(Yard.CountBulbs(Lamp) == 1u);
    }
    SECTION("everything at once") {
        PatchPart(Yard, Bulb, Position(5.0));
        Yard.Do("scene_discard", {{"uuids", {Bulb, Lamp, PrefabYard::PostUuid}}});
        CHECK_FALSE(Yard.HasEntity(Lamp));
        CHECK_FALSE(Yard.HasEntity(Bulb));
        CHECK(Yard.GetX(PrefabYard::PostUuid) == 0.0);
        CHECK_FALSE(Yard.HasEdits());
    }
    SECTION("the instance with its deleted part") {
        Yard.Do("entity_despawn", {{"uuid", Bulb}});
        Yard.Do("scene_discard", {{"uuids", {Lamp, PrefabYard::PostUuid}}});
        CHECK_FALSE(Yard.HasEntity(Bulb));
        CHECK_FALSE(Yard.HasEdits());
    }
}

TEST_CASE("Unsaved edits of instance parts are on screen after Stop", "[agent][prefab]") {
    PrefabYard Yard;
    REQUIRE(Yard.Open());
    const std::string NewLamp = Yard.Make("prefab_spawn", {{"prefab", PrefabYard::LampPath}});
    const std::string NewBulb = Yard.GetBulb(NewLamp);
    PatchPart(Yard, NewBulb, Position(5.0));
    const std::string Deleted = Yard.GetBulb(PrefabYard::FirstLampUuid);
    Yard.Do("entity_despawn", {{"uuid", Deleted}});
    Yard.PlayAndPause(3);
    Yard.Do("sim_stop");
    CHECK(HeightOf(Yard, NewBulb) == 5.0);
    CHECK_FALSE(Yard.HasEntity(Deleted));
}

TEST_CASE("An unsaved edit of an instance part stays on screen when its prefab file changes", "[agent][prefab]") {
    PrefabYard Yard;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-prefab-part-edits");
    Config.EnableHotReload = true;
    REQUIRE(Yard.Open(Config));
    REQUIRE(Yard.GetEngine().PollHotReload() == 0u);
    const std::string Edited = Yard.GetBulb(PrefabYard::FirstLampUuid);
    PatchPart(Yard, Edited, Position(5.0));
    core::Json Lamp = PrefabYard::MakeLamp();
    Lamp["entities"][1u]["components"]["Transform"]["position"] = {0.0, 9.0, 0.0};
    Yard.Write(PrefabYard::LampPath, Lamp);
    REQUIRE(Yard.GetEngine().PollHotReload() == 1u);
    CHECK(HeightOf(Yard, Edited) == 5.0);
    CHECK(HeightOf(Yard, Yard.GetBulb(PrefabYard::SecondLampUuid)) == 9.0);
}

TEST_CASE("A prefab made under the name of a deleted one holds the new entities", "[agent][prefab]") {
    PrefabYard Yard;
    REQUIRE(Yard.Open());
    const auto MakePrefabOf = [&](const char* Uuid) {
        Yard.Do("prefab_create", {{"uuid", Uuid}, {"path", "game://prefabs/again.prefab.json"}});
    };
    const std::string Crate = Yard.Make(
        "entity_spawn",
        {{"name", "Crate"},
         {"components",
          {{"Transform", core::Json::MakeObject()}, {"Mesh", {{"mesh_asset_path", "engine://primitives/box"}}}}}}
    );
    MakePrefabOf(Crate.c_str());
    Yard.Do("entity_despawn", {{"uuid", Crate}});
    std::filesystem::remove(Yard.FileOf("game://prefabs/again.prefab.json"));
    MakePrefabOf(PrefabYard::PostUuid);
    CHECK_FALSE(Yard.GetWorld().Has<world::MeshComponent>(Yard.Find(PrefabYard::PostUuid)));
}

TEST_CASE("The preview of an effect plays it again when an edit makes it end", "[agent][particles]") {
    PrefabYard Yard;
    REQUIRE(Yard.Open());
    runtime::Runtime& Engine = Yard.GetEngine();
    const core::Json Fountain{
        {"schema_version", 1},
        {"emitters",
         core::Json::MakeArray({
             {{"name", "drops"},
              {"spawn", {{"rate_per_sec", 30.0}}},
              {"init", core::Json::MakeArray({{{"type", "Lifetime"}, {"sec", 1.0}}, {{"type", "Size"}, {"m", 0.2}}})},
              {"render", {{"type", "Sprite"}}}},
         })},
    };
    Yard.Write("game://fountain.particle.json", Fountain);
    REQUIRE(Engine.LoadScene("game://fountain.particle.json"));
    const auto ShownPlayback = [&] {
        const world::EntityId Shown = Yard.GetWorld().Find<world::ParticleEffectComponent>();
        return Yard.GetWorld().Get<world::ParticleEffectComponent>(Shown).Playback;
    };
    const auto Emit = [&](f64 Rate, u32 Burst) {
        core::Json Edited = Fountain;
        for (core::Json& Emitter : Edited["emitters"].Elements()) {
            Emitter["spawn"] = {{"rate_per_sec", Rate}, {"burst_count", Burst}};
        }
        REQUIRE(Engine.GetParticleEffectEdits().Edit("game://fountain.particle.json", Edited));
    };
    Emit(30.0, 0u);
    CHECK(ShownPlayback() == core::ParticlePlayback::Continuous);
    Emit(0.0, 20u);
    CHECK(ShownPlayback() == core::ParticlePlayback::Repeat);
    Emit(30.0, 0u);
    CHECK(ShownPlayback() == core::ParticlePlayback::Continuous);
}
