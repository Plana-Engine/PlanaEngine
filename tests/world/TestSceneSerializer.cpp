#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <filesystem>
#include <fstream>
#include <string>

#include "TestTemporaryPath.h"
#include "plana/core/Json.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

namespace {

using Catch::Matchers::ContainsSubstring;
using plana::core::Json;

constexpr const char* KeeperUuid = "8f0c2b1e-4b6d-4c3a-9e2f-0a1b2c3d4e5f";

[[nodiscard]] Json MakeScene(Json Entities) {
    return Json{
        {"schema_version", plana::world::SceneSerializer::CurrentSchemaVersion},
        {"scene_name", "errors"},
        {"entities", std::move(Entities)},
    };
}

void LoadKeeper(plana::world::World& World) {
    REQUIRE(
        plana::world::SceneSerializer::FromJson(
            World,
            MakeScene(Json::MakeArray({Json{{"uuid", KeeperUuid}, {"name", "Keeper"}}}))
        )
    );
    REQUIRE(World.GetAliveEntityCount() == 1u);
}

}  // namespace

TEST_CASE("Scene loads refuse malformed scenes and leave the world as it was", "[world][scene]") {
    const auto CheckRefused = [](const char* What, const Json& Root, const char* Message) {
        INFO(What);
        plana::world::World World;
        LoadKeeper(World);

        const plana::core::Result<void> Loaded = plana::world::SceneSerializer::FromJson(World, Root);
        REQUIRE_FALSE(Loaded);
        CHECK(Loaded.error().Code == plana::core::ErrorCode::InvalidData);
        CHECK_THAT(Loaded.error().Message, ContainsSubstring(Message));

        const plana::core::Result<void> Reloaded = plana::world::SceneSerializer::HotReloadFromJson(World, Root);
        REQUIRE_FALSE(Reloaded);
        CHECK(Reloaded.error().Code == plana::core::ErrorCode::InvalidData);
        CHECK_THAT(Reloaded.error().Message, ContainsSubstring(Message));

        CHECK(World.GetAliveEntityCount() == 1u);
        CHECK(World.FindEntityByName("Keeper").IsValid());
    };
    CheckRefused("a root that is no object", Json::MakeArray(), "scene root must be a JSON object");
    CheckRefused(
        "a scene name that is no string",
        Json{
            {"schema_version", plana::world::SceneSerializer::CurrentSchemaVersion},
            {"scene_name", 4},
            {"entities", Json::MakeArray()},
        },
        "scene.scene_name: must be a string"
    );
    CheckRefused(
        "no entities array",
        Json{{"schema_version", plana::world::SceneSerializer::CurrentSchemaVersion}},
        "scene.entities: is required"
    );
    CheckRefused(
        "an entity that is no object",
        MakeScene(Json::MakeArray({Json(3)})),
        "scene.entities[0] must be an object"
    );
    CheckRefused(
        "an invalid uuid",
        MakeScene(Json::MakeArray({Json{{"uuid", "not-a-uuid"}}})),
        "scene.entities[0].uuid: 'not-a-uuid' is not a valid uuid"
    );
    CheckRefused(
        "a name that is no string",
        MakeScene(Json::MakeArray({Json{{"name", 7}}})),
        "scene.entities[0].name: must be a string"
    );
    CheckRefused(
        "a misspelled key of an entity",
        MakeScene(Json::MakeArray({Json{{"name", "Lamp"}, {"componets", Json::MakeObject()}}})),
        "componets"
    );
    CheckRefused(
        "a misspelled key of the scene",
        Json{
            {"schema_version", plana::world::SceneSerializer::CurrentSchemaVersion},
            {"scene_nam", "Yard"},
            {"entities", Json::MakeArray()},
        },
        "scene_nam"
    );
    CheckRefused("the old tag key", MakeScene(Json::MakeArray({Json{{"tag", "Player"}}})), "migrate_scenes.py");
    CheckRefused("an entity with no name and no uuid", MakeScene(Json::MakeArray({Json::MakeObject()})), "has no uuid");
    CheckRefused(
        "two entities sharing a name, neither with a uuid",
        MakeScene(Json::MakeArray({Json{{"name", "Twin"}}, Json{{"name", "Twin"}}})),
        "has no uuid"
    );
    CheckRefused(
        "components that are no object",
        MakeScene(Json::MakeArray({Json{{"components", Json::MakeArray()}}})),
        "scene.entities[0].components: must be a JSON object"
    );

    plana::world::World World;
    REQUIRE(plana::world::SceneSerializer::FromJson(World, MakeScene(Json::MakeArray({Json{{"name", "Bare"}}}))));
    CHECK(World.FindEntityByName("Bare").IsValid());
}

TEST_CASE("Scene files that are missing or not JSON do not load", "[world][scene]") {
    const plana::test::ScopedTemporaryDirectory Folder("scene_serializer_files");
    plana::platform::VirtualFileSystem Vfs;
    Vfs.Initialize({.CustomContentRoot = Folder.Path.generic_string()});
    plana::world::World World;
    LoadKeeper(World);

    const std::filesystem::path Missing = Folder.Path / "missing.scene.json";
    const plana::core::Result<void> NotThere =
        plana::world::SceneSerializer::LoadSceneFile(World, Vfs, Missing.generic_string());
    REQUIRE_FALSE(NotThere);
    CHECK(NotThere.error().Code == plana::core::ErrorCode::NotFound);
    CHECK_THAT(NotThere.error().Message, ContainsSubstring("file not found"));

    const std::filesystem::path Broken = Folder.Path / "broken.scene.json";
    std::ofstream(Broken) << "{ not json";
    const plana::core::Result<void> NotJson =
        plana::world::SceneSerializer::LoadSceneFile(World, Vfs, Broken.generic_string());
    REQUIRE_FALSE(NotJson);
    CHECK(NotJson.error().Code == plana::core::ErrorCode::InvalidData);
    CHECK_THAT(NotJson.error().Message, ContainsSubstring("is not valid JSON: parse error at line"));

    CHECK(World.FindEntityByName("Keeper").IsValid());
}

TEST_CASE("Scene files name entities: a uuid comes from the name and a link may be a name", "[world][scene]") {
    const Json File = MakeScene(
        Json::MakeArray({
            Json{{"name", "Lobby"}},
            Json{{"name", "Desk"}, {"components", {{"ChildOf", {{"parent", "Lobby"}}}}}},
            Json{{"uuid", KeeperUuid}, {"name", "Renamed"}},
            Json{{"name", "Chair"}, {"components", {{"ChildOf", {{"parent", "Renamed"}}}}}},
        })
    );
    plana::world::World World(0x4E41ULL);
    REQUIRE(plana::world::SceneSerializer::FromJson(World, File));
    const plana::world::EntityId Lobby = World.FindEntityByName("Lobby");
    const plana::world::EntityId Desk = World.FindEntityByName("Desk");
    REQUIRE((Lobby.IsValid() && Desk.IsValid()));
    CHECK(World.GetUuid(Lobby) == plana::core::Uuid::FromName("Lobby"));
    // Same value as scripts/content/entity_uuid.py.
    CHECK(World.GetUuid(Lobby).ToString() == "e1dec2c7-2bcb-5693-9859-a75c67bec62f");
    CHECK(World.GetUuid(Desk) == plana::core::Uuid::FromName("Desk"));
    const auto* const DeskParent = World.TryGet<plana::world::ChildOfComponent>(Desk);
    REQUIRE(DeskParent != nullptr);
    CHECK(DeskParent->Parent.Id == World.GetUuid(Lobby));
    const auto* const ChairParent = World.TryGet<plana::world::ChildOfComponent>(World.FindEntityByName("Chair"));
    REQUIRE(ChairParent != nullptr);
    CHECK(ChairParent->Parent.Id.ToString() == KeeperUuid);

    const Json Saved = plana::world::SceneSerializer::ToJson(World);
    for (const Json& Entry : Saved["entities"].Elements()) {
        const std::string Name = Entry.StringOr("name");
        CHECK(Entry.Contains("uuid") == (Name == "Renamed"));  // only the renamed entity keeps its own uuid
        if (Name == "Desk") {
            CHECK(Entry["components"]["ChildOf"]["parent"] == "Lobby");
        }
        if (Name == "Chair") {
            CHECK(Entry["components"]["ChildOf"]["parent"] == "Renamed");
        }
    }

    Json Scoped = MakeScene(
        Json::MakeArray({
            Json{{"name", "root"}},
            Json{{"name", "title"}, {"components", {{"ChildOf", {{"parent", "root"}}}}}},
        })
    );
    REQUIRE(plana::world::SceneSerializer::ResolveFileNames(World, Scoped, "game://ui/hud.ui.json#"));
    const std::string ExpectedRoot = plana::core::Uuid::FromName("game://ui/hud.ui.json#root").ToString();
    CHECK(Scoped["entities"][0]["uuid"] == ExpectedRoot);
    CHECK(Scoped["entities"][1]["components"]["ChildOf"]["parent"] == ExpectedRoot);
    plana::world::SceneSerializer::ToFileForm(World, Scoped, "game://ui/hud.ui.json#");
    CHECK_FALSE(Scoped["entities"][0].Contains("uuid"));
    CHECK_FALSE(Scoped["entities"][1].Contains("uuid"));
    CHECK(Scoped["entities"][1]["components"]["ChildOf"]["parent"] == "root");
}

TEST_CASE(
    "Scene files refuse a link to a name no entity of the file has, or that two entities share",
    "[world][scene]"
) {
    plana::world::World World;
    LoadKeeper(World);
    const auto Refused = [&World](Json Entities) {
        const plana::core::Result<void> Loaded =
            plana::world::SceneSerializer::FromJson(World, MakeScene(std::move(Entities)));
        REQUIRE_FALSE(Loaded);
        CHECK(World.GetAliveEntityCount() == 1u);
        return Loaded.error().Message;
    };
    CHECK_THAT(
        Refused(Json::MakeArray({Json{{"name", "Desk"}, {"components", {{"ChildOf", {{"parent", "Lobby"}}}}}}})),
        ContainsSubstring("'Desk': ChildOf.parent 'Lobby' is neither a uuid nor the name of an entity of this file")
    );
    CHECK_THAT(
        Refused(
            Json::MakeArray({
                Json{{"name", "Lobby"}},
                Json{{"name", "Lobby"}},
                Json{{"name", "Desk"}, {"components", {{"ChildOf", {{"parent", "Lobby"}}}}}},
            })
        ),
        ContainsSubstring("'Lobby' names more than one entity of this file")
    );
}
