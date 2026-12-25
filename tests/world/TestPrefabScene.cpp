#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <set>
#include <string>
#include <vector>

#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/EntityRef.h"
#include "plana/world/Prefab.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

namespace {

using Catch::Matchers::ContainsSubstring;

constexpr const char* TurretUuid = "0a1b2c3d-4e5f-4a6b-8c7d-9e0f1a2b3c4d";
constexpr const char* BarrelUuid = "1b2c3d4e-5f6a-4b7c-9d8e-0f1a2b3c4d5e";
constexpr const char* FirstRootUuid = "2c3d4e5f-6a7b-4c8d-8e9f-1a2b3c4d5e6f";
constexpr const char* SecondRootUuid = "3d4e5f6a-7b8c-4d9e-9fa0-2b3c4d5e6f70";

[[nodiscard]] plana::core::Uuid ParseUuid(const std::string& Text) {
    return plana::test::ValueOf(plana::core::Uuid::Parse(Text));
}

[[nodiscard]] plana::core::Json MakeTurretPrefab() {
    return {
        {"schema_version", 5},
        {"entities",
         {{{"uuid", TurretUuid},
           {"name", "Turret"},
           {"components",
            {{"Transform", {{"position", {0.0, 5.0, 0.0}}}},
             {"Mesh", {{"mesh_asset_path", "engine://primitives/box"}}}}}},
          {{"uuid", BarrelUuid},
           {"name", "Barrel"},
           {"components", {{"Transform", {{"position", {0.0, 1.0, 0.0}}}}, {"ChildOf", {{"parent", TurretUuid}}}}}}}},
    };
}

[[nodiscard]] plana::core::Json MakeInstanceEntry(const char* Uuid, const char* Name, double X) {
    return {
        {"uuid", Uuid},
        {"name", Name},
        {"components",
         {{"Transform", {{"position", {X, 0.0, 0.0}}}}, {"Prefab", {{"path", "game://prefabs/turret.prefab.json"}}}}},
    };
}

[[nodiscard]] plana::core::Json MakeScene(std::initializer_list<plana::core::Json> Entities) {
    return {
        {"schema_version", 5},
        {"scene_name", "Yard"},
        {"entities", plana::core::Json(std::vector<plana::core::Json>(Entities))}
    };
}

constexpr const char* SpotterUuid = "4e5f6a7b-8c9d-4eaf-8b01-3c4d5e6f7081";
constexpr const char* TargetUuid = "5f6a7b8c-9dae-4fb0-9c12-4d5e6f708192";

[[nodiscard]] plana::core::Json MakeSpotterPrefab() {
    return {
        {"schema_version", 5},
        {"entities",
         plana::core::Json::MakeArray(
             {{{"uuid", SpotterUuid},
               {"name", "Spotter"},
               {"components",
                {{"Transform", plana::core::Json::MakeObject()},
                 {"Camera", plana::core::Json::MakeObject()},
                 {"DepthOfField", {{"aperture_f_stop", 4.0}}}}}}}
         )},
    };
}

[[nodiscard]] plana::core::Json MakeSpotterEntry(const char* FocusTarget) {
    plana::core::Json Entry = {
        {"uuid", FirstRootUuid},
        {"name", "SpotterA"},
        {"components",
         {{"Transform", {{"position", {1.0, 0.0, 0.0}}}},
          {"Prefab", {{"path", "game://prefabs/spotter.prefab.json"}}}}},
    };
    if (FocusTarget != nullptr) {
        Entry["components"]["DepthOfField"] = {{"focus_target", FocusTarget}};
    }
    return Entry;
}

[[nodiscard]] plana::core::Json MakeTargetEntry() {
    return {{"uuid", TargetUuid}, {"name", "Target"}, {"components", {{"Transform", plana::core::Json::MakeObject()}}}};
}

struct TurretContent {
    plana::test::ScopedTemporaryDirectory Directory{"prefab_scene"};
    plana::platform::VirtualFileSystem Vfs;
    plana::world::World Target;

    TurretContent() {
        std::filesystem::create_directories(Directory.Path / "prefabs");
        std::ofstream(Directory.Path / "prefabs" / "turret.prefab.json")
            << plana::core::ToCompactJsonText(MakeTurretPrefab());
        std::ofstream(Directory.Path / "prefabs" / "spotter.prefab.json")
            << plana::core::ToCompactJsonText(MakeSpotterPrefab());
        plana::platform::VfsConfig Config{};
        Config.GameContentRoot = Directory.Path.string();
        Vfs.Initialize(Config);
        plana::runtime::Runtime::RegisterEngineComponents(Target);
        Target.GetPrefabs().SetFileSystem(&Vfs);
    }

    [[nodiscard]] plana::world::EntityId Barrel(const char* RootUuid) {
        const auto Template =
            Target.GetPrefabs().GetOrLoad(Target, plana::core::PrefabPath("game://prefabs/turret.prefab.json"));
        REQUIRE(Template);
        return Target.FindEntityByUuid(
            plana::world::MakePrefabInstanceUuid(ParseUuid(RootUuid), **Template, ParseUuid(BarrelUuid))
        );
    }
};

struct GuardListComponent {
    std::vector<plana::world::EntityRef> Guards;

    [[nodiscard]] static const plana::core::TypeDescriptor& DescribeType() {
        static const plana::core::TypeDescriptor Descriptor =
            plana::core::TypeBuilder<GuardListComponent>().Field("Guards", &GuardListComponent::Guards).Build();
        return Descriptor;
    }
};

}  // namespace

TEST_CASE("Prefab scenes: loading brings in each instance, saving writes only its root", "[world][prefab]") {
    TurretContent Content;
    plana::world::World& World = Content.Target;
    const plana::core::Json Scene = MakeScene({MakeInstanceEntry(FirstRootUuid, "TurretA", 3.0)});
    REQUIRE(plana::world::SceneSerializer::FromJson(World, Scene));
    CHECK(World.GetAliveEntityCount() == 2u);

    const plana::world::EntityId Root = World.FindEntityByUuid(ParseUuid(FirstRootUuid));
    REQUIRE(Root.IsValid());
    CHECK(World.Get<plana::world::NameComponent>(Root).Name == "TurretA");
    CHECK(World.Get<plana::world::TransformComponent>(Root).Position.X == 3.0);
    CHECK(World.Get<plana::world::TransformComponent>(Root).Position.Y == 0.0);
    REQUIRE(World.TryGet<plana::world::MeshComponent>(Root) != nullptr);
    const plana::world::EntityId Barrel = Content.Barrel(FirstRootUuid);
    REQUIRE(Barrel.IsValid());
    CHECK(World.Get<plana::world::ChildOfComponent>(Barrel).Parent.Id == ParseUuid(FirstRootUuid));

    const plana::core::Json Saved = plana::world::SceneSerializer::ToJson(World);
    REQUIRE(Saved["entities"].Size() == 1u);
    const plana::core::Json& Components = Saved["entities"][0]["components"];
    CHECK(Components.Contains("Prefab"));
    CHECK(Components.Contains("Transform"));
    CHECK_FALSE(Components.Contains("Mesh"));
    REQUIRE(plana::world::SceneSerializer::FromJson(World, Saved));
    CHECK(World.GetAliveEntityCount() == 2u);
    CHECK(Content.Barrel(FirstRootUuid).IsValid());
}

TEST_CASE("Prefab scenes: a scene that cannot bring in an instance does not load", "[world][prefab]") {
    TurretContent Content;
    plana::world::World& World = Content.Target;
    REQUIRE(World.SpawnWithUuid("Keeper", ParseUuid(SecondRootUuid)).IsValid());

    SECTION("an instance root with its own component values") {
        plana::core::Json Entry = MakeInstanceEntry(FirstRootUuid, "TurretA", 0.0);
        Entry["components"]["Mesh"] = {{"cast_shadows", false}};
        const plana::core::Result<void> Loaded = plana::world::SceneSerializer::FromJson(World, MakeScene({Entry}));
        REQUIRE_FALSE(Loaded);
        CHECK(Loaded.error().Code == plana::core::ErrorCode::InvalidData);
        CHECK_THAT(Loaded.error().Message, ContainsSubstring("holds only reference fields"));
        CHECK_THAT(Loaded.error().Message, ContainsSubstring("Mesh.cast_shadows"));
    }
    CHECK(World.GetAliveEntityCount() == 1u);
    CHECK(World.FindEntityByName("Keeper").IsValid());
}

TEST_CASE("Prefab scenes: a scene keeps the link list of an instance root, and only a filled one", "[world][prefab]") {
    TurretContent Content;
    plana::world::World& World = Content.Target;
    World.RegisterComponent<GuardListComponent>();
    REQUIRE(plana::world::SceneSerializer::FromJson(World, MakeScene({MakeTargetEntry(), MakeSpotterEntry(nullptr)})));
    const plana::world::EntityId Spotter = World.FindEntityByUuid(ParseUuid(FirstRootUuid));
    const auto SavedSpotter = [&World] {
        const plana::core::Json Saved = plana::world::SceneSerializer::ToJson(World);
        const bool TargetFirst = Saved["entities"][0]["name"] == "Target";
        return plana::core::Json(Saved["entities"][TargetFirst ? 1u : 0u]["components"]);
    };

    World.AddOrReplace<GuardListComponent>(Spotter);
    CHECK_FALSE(SavedSpotter().Contains("GuardList"));

    World.AddOrReplace<GuardListComponent>(
        Spotter,
        GuardListComponent{.Guards = {plana::world::EntityRef{.Id = ParseUuid(TargetUuid)}}}
    );
    CHECK(SavedSpotter()["GuardList"] == plana::core::Json{{"guards", {"Target"}}});
    REQUIRE(plana::world::SceneSerializer::FromJson(World, plana::world::SceneSerializer::ToJson(World)));
    const auto* const Loaded = World.TryGet<GuardListComponent>(World.FindEntityByUuid(ParseUuid(FirstRootUuid)));
    REQUIRE(Loaded != nullptr);
    REQUIRE(Loaded->Guards.size() == 1u);
    CHECK(Loaded->Guards.front().Id == ParseUuid(TargetUuid));
}

TEST_CASE("Prefab scenes: a scene with a missing prefab loads and keeps the instance's place", "[world][prefab]") {
    TurretContent Content;
    plana::world::World& World = Content.Target;
    plana::core::Json Entry = MakeInstanceEntry(FirstRootUuid, "TurretA", 6.0);
    Entry["components"]["Prefab"]["path"] = "game://prefabs/missing.prefab.json";
    REQUIRE(plana::world::SceneSerializer::FromJson(World, MakeScene({Entry})));
    CHECK(World.GetAliveEntityCount() == 1u);
    const plana::core::Json Saved = plana::world::SceneSerializer::ToJson(World);
    CHECK(Saved["entities"][0]["components"]["Prefab"] == Entry["components"]["Prefab"]);
    CHECK(World.Get<plana::world::TransformComponent>(World.FindEntityByName("TurretA")).Position.X == 6.0);
}

TEST_CASE("Prefab scenes: scene hot reload adds and removes whole instances", "[world][prefab]") {
    TurretContent Content;
    plana::world::World& World = Content.Target;
    const plana::core::Json First = MakeScene({MakeInstanceEntry(FirstRootUuid, "TurretA", 0.0)});
    REQUIRE(plana::world::SceneSerializer::FromJson(World, First));

    const plana::core::Json Second = MakeScene(
        {MakeInstanceEntry(FirstRootUuid, "TurretA", 0.0), MakeInstanceEntry(SecondRootUuid, "TurretB", 6.0)}
    );
    REQUIRE(plana::world::SceneSerializer::HotReloadFromJson(World, Second, &First));
    CHECK(World.GetAliveEntityCount() == 4u);
    CHECK(Content.Barrel(FirstRootUuid).IsValid());
    CHECK(Content.Barrel(SecondRootUuid).IsValid());
    REQUIRE(World.TryGet<plana::world::MeshComponent>(World.FindEntityByName("TurretA")) != nullptr);

    const plana::core::Json Third = MakeScene({MakeInstanceEntry(SecondRootUuid, "TurretB", 6.0)});
    REQUIRE(plana::world::SceneSerializer::HotReloadFromJson(World, Third, &Second));
    CHECK(World.GetAliveEntityCount() == 2u);
    CHECK_FALSE(Content.Barrel(FirstRootUuid).IsValid());
}

TEST_CASE("Prefab scenes: a scene sets the reference fields of an instance root, nothing else", "[world][prefab]") {
    TurretContent Content;
    plana::world::World& World = Content.Target;
    const plana::core::Json Scene = MakeScene({MakeTargetEntry(), MakeSpotterEntry(TargetUuid)});
    REQUIRE(plana::world::SceneSerializer::FromJson(World, Scene));

    const plana::world::EntityId Spotter = World.FindEntityByUuid(ParseUuid(FirstRootUuid));
    REQUIRE(Spotter.IsValid());
    const auto* const Lens = World.TryGet<plana::world::DepthOfFieldComponent>(Spotter);
    REQUIRE(Lens != nullptr);
    CHECK(Lens->FocusTarget.Id == ParseUuid(TargetUuid));
    CHECK(Lens->ApertureFStop == 4.0f);

    const plana::core::Json Saved = plana::world::SceneSerializer::ToJson(World);
    const plana::core::Json* SpotterEntry = nullptr;
    for (const plana::core::Json& Entry : Saved["entities"].Elements()) {
        if (Entry["uuid"] == FirstRootUuid) {
            SpotterEntry = &Entry;
        }
    }
    REQUIRE(SpotterEntry != nullptr);
    CHECK((*SpotterEntry)["components"]["DepthOfField"] == plana::core::Json{{"focus_target", "Target"}});
    plana::world::World Unlinked;
    plana::runtime::Runtime::RegisterEngineComponents(Unlinked);
    Unlinked.GetPrefabs().SetFileSystem(&Content.Vfs);
    REQUIRE(plana::world::SceneSerializer::FromJson(Unlinked, MakeScene({MakeSpotterEntry(nullptr)})));
    CHECK_FALSE(plana::world::SceneSerializer::ToJson(Unlinked)["entities"][0]["components"].Contains("DepthOfField"));

    const plana::core::Json Before = MakeScene({MakeTargetEntry()});
    plana::world::World Reloaded;
    plana::runtime::Runtime::RegisterEngineComponents(Reloaded);
    Reloaded.GetPrefabs().SetFileSystem(&Content.Vfs);
    REQUIRE(plana::world::SceneSerializer::FromJson(Reloaded, Before));
    REQUIRE(plana::world::SceneSerializer::HotReloadFromJson(Reloaded, Scene, &Before));
    const plana::world::EntityId ReloadedSpotter = Reloaded.FindEntityByUuid(ParseUuid(FirstRootUuid));
    REQUIRE(ReloadedSpotter.IsValid());
    CHECK(Reloaded.Get<plana::world::DepthOfFieldComponent>(ReloadedSpotter).FocusTarget.Id == ParseUuid(TargetUuid));
    CHECK(Reloaded.Get<plana::world::DepthOfFieldComponent>(ReloadedSpotter).ApertureFStop == 4.0f);

    plana::core::Json Overriding = MakeSpotterEntry(TargetUuid);
    Overriding["components"]["DepthOfField"]["aperture_f_stop"] = 1.4;
    const plana::core::Result<void> Refused =
        plana::world::SceneSerializer::FromJson(World, MakeScene({MakeTargetEntry(), Overriding}));
    REQUIRE_FALSE(Refused);
    CHECK_THAT(Refused.error().Message, ContainsSubstring("DepthOfField.aperture_f_stop"));
    plana::core::Json Empty = MakeSpotterEntry(nullptr);
    Empty["components"]["DepthOfField"] = plana::core::Json::MakeObject();
    const plana::core::Result<void> EmptyRefused = plana::world::SceneSerializer::FromJson(World, MakeScene({Empty}));
    REQUIRE_FALSE(EmptyRefused);
    CHECK_THAT(EmptyRefused.error().Message, ContainsSubstring("must name the reference fields"));
}

TEST_CASE("Prefab scenes: instance edits a scene cannot hold are taken out and made again", "[world][prefab]") {
    TurretContent Content;
    plana::world::World& World = Content.Target;
    const plana::core::Json Scene =
        MakeScene({MakeTargetEntry(), MakeSpotterEntry(nullptr), MakeInstanceEntry(SecondRootUuid, "TurretB", 6.0)});
    REQUIRE(plana::world::SceneSerializer::FromJson(World, Scene));
    const plana::world::EntityId Spotter = World.FindEntityByUuid(ParseUuid(FirstRootUuid));
    const plana::world::EntityId Barrel = Content.Barrel(SecondRootUuid);
    REQUIRE(Barrel.IsValid());

    plana::world::SceneEditSet Edits;
    auto* const Lens = World.TryGet<plana::world::DepthOfFieldComponent>(Spotter);
    REQUIRE(Lens != nullptr);
    Lens->FocusTarget = plana::world::EntityRef{.Id = ParseUuid(TargetUuid)};
    Lens->ApertureFStop = 8.0f;
    const std::vector<std::string> LensFields = {"focus_target", "aperture_f_stop"};
    Edits.RecordFields(World, Spotter, "DepthOfField", LensFields);
    auto* const BarrelTransform = World.TryGet<plana::world::TransformComponent>(Barrel);
    REQUIRE(BarrelTransform != nullptr);
    auto Moved = *BarrelTransform;
    Moved.Position.Y = 2.5;
    World.Set(Barrel, Moved);
    const std::vector<std::string> PositionField = {"position"};
    Edits.RecordFields(World, Barrel, "Transform", PositionField);
    Edits.RecordComponentRemoved(World, Barrel, "ChildOf");

    const plana::world::SceneEditSet Taken = plana::world::TakeInstanceEdits(World, Content.Vfs, Edits);
    const auto* const SpotterEdits = Taken.FindEntityEdits(ParseUuid(FirstRootUuid));
    REQUIRE(SpotterEdits != nullptr);
    REQUIRE(SpotterEdits->ChangedFields.size() == 1u);
    CHECK(SpotterEdits->ChangedFields.at("DepthOfField") == plana::core::Json{{"aperture_f_stop", 8.0}});
    const auto* const BarrelEdits = Taken.FindEntityEdits(World.GetUuid(Barrel));
    REQUIRE(BarrelEdits != nullptr);
    CHECK(BarrelEdits->ChangedFields.at("Transform").Contains("position"));
    CHECK(BarrelEdits->RemovedComponents == std::set<std::string>{"ChildOf"});
    REQUIRE(Edits.GetEntityEdits().size() == 1u);
    CHECK(Edits.GetEntityEdits().begin()->second.ChangedFields.at("DepthOfField").Contains("focus_target"));

    plana::world::World Again;
    plana::runtime::Runtime::RegisterEngineComponents(Again);
    Again.GetPrefabs().SetFileSystem(&Content.Vfs);
    REQUIRE(plana::world::SceneSerializer::FromJson(Again, Scene));
    REQUIRE(plana::world::ApplyInstanceEdits(Again, Taken));
    const plana::world::EntityId AgainSpotter = Again.FindEntityByUuid(ParseUuid(FirstRootUuid));
    REQUIRE(Again.TryGet<plana::world::DepthOfFieldComponent>(AgainSpotter) != nullptr);
    CHECK(Again.Get<plana::world::DepthOfFieldComponent>(AgainSpotter).ApertureFStop == 8.0f);
    const plana::world::EntityId AgainBarrel = Again.FindEntityByUuid(World.GetUuid(Barrel));
    REQUIRE(Again.TryGet<plana::world::TransformComponent>(AgainBarrel) != nullptr);
    CHECK(Again.Get<plana::world::TransformComponent>(AgainBarrel).Position.Y == 2.5);
    CHECK_FALSE(Again.Has<plana::world::ChildOfComponent>(AgainBarrel));
}

TEST_CASE("Prefab scenes: scene hot reload follows an entity to another prefab, or to none", "[world][prefab]") {
    TurretContent Content;
    plana::world::World& World = Content.Target;
    plana::core::Json Plain = MakeInstanceEntry(FirstRootUuid, "Thing", 1.0);
    Plain["components"].Erase("Prefab");
    const plana::core::Json AsPlain = MakeScene({Plain});
    const plana::core::Json AsTurret = MakeScene({MakeInstanceEntry(FirstRootUuid, "Thing", 1.0)});
    const plana::core::Json AsSpotter = MakeScene({MakeSpotterEntry(nullptr)});
    const auto GetThing = [&World] {
        return World.FindEntityByUuid(ParseUuid(FirstRootUuid));
    };

    REQUIRE(plana::world::SceneSerializer::FromJson(World, AsPlain));
    REQUIRE(plana::world::SceneSerializer::HotReloadFromJson(World, AsTurret, &AsPlain));
    CHECK(Content.Barrel(FirstRootUuid).IsValid());
    CHECK(World.Has<plana::world::MeshComponent>(GetThing()));

    REQUIRE(plana::world::SceneSerializer::HotReloadFromJson(World, AsSpotter, &AsTurret));
    CHECK_FALSE(Content.Barrel(FirstRootUuid).IsValid());
    CHECK_FALSE(World.Has<plana::world::MeshComponent>(GetThing()));
    CHECK(World.Has<plana::world::CameraComponent>(GetThing()));

    REQUIRE(plana::world::SceneSerializer::HotReloadFromJson(World, AsTurret, &AsSpotter));
    REQUIRE(plana::world::SceneSerializer::HotReloadFromJson(World, AsPlain, &AsTurret));
    CHECK(World.GetAliveEntityCount() == 1u);
    CHECK_FALSE(World.Has<plana::world::PrefabComponent>(GetThing()));
}

TEST_CASE("Scene hot reload keeps a component added live and removes one the file dropped", "[world][scene]") {
    TurretContent Content;
    plana::world::World& World = Content.Target;
    plana::core::Json Entry = MakeTargetEntry();
    Entry["components"]["Camera"] = plana::core::Json::MakeObject();
    const plana::core::Json First = MakeScene({Entry});
    REQUIRE(plana::world::SceneSerializer::FromJson(World, First));
    const plana::world::EntityId Target = World.FindEntityByUuid(ParseUuid(TargetUuid));
    World.AddOrReplace<plana::world::DepthOfFieldComponent>(Target);

    const plana::core::Json Second = MakeScene({MakeTargetEntry()});
    REQUIRE(plana::world::SceneSerializer::HotReloadFromJson(World, Second, &First));
    CHECK(World.Has<plana::world::DepthOfFieldComponent>(Target));
    CHECK_FALSE(World.Has<plana::world::CameraComponent>(Target));
}

TEST_CASE("Hot reload puts back the prefab's own link when the scene file drops it", "[world][prefab][scene]") {
    TurretContent Content;
    plana::world::World& World = Content.Target;
    const plana::core::Json Linked = MakeScene({MakeSpotterEntry(TargetUuid), MakeTargetEntry()});
    const plana::core::Json Unlinked = MakeScene({MakeSpotterEntry(nullptr), MakeTargetEntry()});
    REQUIRE(plana::world::SceneSerializer::FromJson(World, Linked));
    const plana::world::EntityId Spotter = World.FindEntityByUuid(ParseUuid(FirstRootUuid));
    REQUIRE(World.Get<plana::world::DepthOfFieldComponent>(Spotter).FocusTarget.Id == ParseUuid(TargetUuid));
    World.Get<plana::world::DepthOfFieldComponent>(Spotter).ApertureFStop = 9.0f;

    REQUIRE(plana::world::SceneSerializer::HotReloadFromJson(World, Unlinked, &Linked));
    const auto& Lens = World.Get<plana::world::DepthOfFieldComponent>(Spotter);
    CHECK_FALSE(Lens.FocusTarget.IsSet());
    CHECK(Lens.ApertureFStop == 9.0f);
}

TEST_CASE("Scene hot reload does not bring back what is gone from the running scene", "[world][scene][prefab]") {
    TurretContent Content;
    plana::world::World& World = Content.Target;
    const plana::core::Json Second = MakeInstanceEntry(SecondRootUuid, "TurretB", 6.0);
    const plana::core::Json First =
        MakeScene({MakeTargetEntry(), MakeInstanceEntry(FirstRootUuid, "TurretA", 0.0), Second});
    REQUIRE(plana::world::SceneSerializer::FromJson(World, First));
    World.Despawn(World.FindEntityByUuid(ParseUuid(TargetUuid)));
    World.Despawn(World.FindEntityByUuid(ParseUuid(FirstRootUuid)));

    const plana::core::Json Edited =
        MakeScene({MakeTargetEntry(), MakeInstanceEntry(FirstRootUuid, "TurretA", 3.0), Second});
    REQUIRE(plana::world::SceneSerializer::HotReloadFromJson(World, Edited, &First));
    CHECK_FALSE(World.FindEntityByUuid(ParseUuid(TargetUuid)).IsValid());
    CHECK_FALSE(World.FindEntityByUuid(ParseUuid(FirstRootUuid)).IsValid());
    CHECK(Content.Barrel(SecondRootUuid).IsValid());
    CHECK(World.GetAliveEntityCount() == 2u);
}
