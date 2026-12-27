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
        {"SchemaVersion", plana::world::SceneSerializer::CurrentSchemaVersion},
        {"SceneName", "errors"},
        {"Entities", std::move(Entities)},
    };
}

void LoadKeeper(plana::world::World& World) {
    REQUIRE(
        plana::world::SceneSerializer::FromJson(
            World,
            MakeScene(Json::MakeArray({Json{{"Uuid", KeeperUuid}, {"Name", "Keeper"}}}))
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
            {"SchemaVersion", plana::world::SceneSerializer::CurrentSchemaVersion},
            {"SceneName", 4},
            {"Entities", Json::MakeArray()},
        },
        "scene.SceneName: must be a string"
    );
    CheckRefused(
        "no entities array",
        Json{{"SchemaVersion", plana::world::SceneSerializer::CurrentSchemaVersion}},
        "scene.Entities: is required"
    );
    CheckRefused(
        "an entity that is no object",
        MakeScene(Json::MakeArray({Json(3)})),
        "scene.Entities[0] must be an object"
    );
    CheckRefused(
        "an invalid uuid",
        MakeScene(Json::MakeArray({Json{{"Uuid", "not-a-uuid"}}})),
        "scene.Entities[0].Uuid: 'not-a-uuid' is not a valid uuid"
    );
    CheckRefused(
        "a name that is no string",
        MakeScene(Json::MakeArray({Json{{"Name", 7}}})),
        "scene.Entities[0].Name: must be a string"
    );
    CheckRefused(
        "a misspelled key of an entity",
        MakeScene(Json::MakeArray({Json{{"Name", "Lamp"}, {"Componets", Json::MakeObject()}}})),
        "Componets"
    );
    CheckRefused(
        "a misspelled key of the scene",
        Json{
            {"SchemaVersion", plana::world::SceneSerializer::CurrentSchemaVersion},
            {"SceneNam", "Yard"},
            {"Entities", Json::MakeArray()},
        },
        "SceneNam"
    );
    CheckRefused("the old tag key", MakeScene(Json::MakeArray({Json{{"Tag", "Player"}}})), "migrate_scenes.py");
    CheckRefused("an entity with no name and no uuid", MakeScene(Json::MakeArray({Json::MakeObject()})), "has no uuid");
    CheckRefused(
        "two entities sharing a name, neither with a uuid",
        MakeScene(Json::MakeArray({Json{{"Name", "Twin"}}, Json{{"Name", "Twin"}}})),
        "has no uuid"
    );
    CheckRefused(
        "components that are no object",
        MakeScene(Json::MakeArray({Json{{"Components", Json::MakeArray()}}})),
        "scene.Entities[0].Components: must be a JSON object"
    );

    plana::world::World World;
    REQUIRE(plana::world::SceneSerializer::FromJson(World, MakeScene(Json::MakeArray({Json{{"Name", "Bare"}}}))));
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
            Json{{"Name", "Lobby"}},
            Json{{"Name", "Desk"}, {"Components", {{"ChildOf", {{"Parent", "Lobby"}}}}}},
            Json{{"Uuid", KeeperUuid}, {"Name", "Renamed"}},
            Json{{"Name", "Chair"}, {"Components", {{"ChildOf", {{"Parent", "Renamed"}}}}}},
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
    for (const Json& Entry : Saved["Entities"].Elements()) {
        const std::string Name = Entry.StringOr("Name");
        CHECK(Entry.Contains("Uuid") == (Name == "Renamed"));  // only the renamed entity keeps its own uuid
        if (Name == "Desk") {
            CHECK(Entry["Components"]["ChildOf"]["Parent"] == "Lobby");
        }
        if (Name == "Chair") {
            CHECK(Entry["Components"]["ChildOf"]["Parent"] == "Renamed");
        }
    }

    Json Scoped = MakeScene(
        Json::MakeArray({
            Json{{"Name", "root"}},
            Json{{"Name", "title"}, {"Components", {{"ChildOf", {{"Parent", "root"}}}}}},
        })
    );
    REQUIRE(plana::world::SceneSerializer::ResolveFileNames(World, Scoped, "game://ui/hud.ui.json#"));
    const std::string ExpectedRoot = plana::core::Uuid::FromName("game://ui/hud.ui.json#root").ToString();
    CHECK(Scoped["Entities"][0]["Uuid"] == ExpectedRoot);
    CHECK(Scoped["Entities"][1]["Components"]["ChildOf"]["Parent"] == ExpectedRoot);
    plana::world::SceneSerializer::ToFileForm(World, Scoped, "game://ui/hud.ui.json#");
    CHECK_FALSE(Scoped["Entities"][0].Contains("Uuid"));
    CHECK_FALSE(Scoped["Entities"][1].Contains("Uuid"));
    CHECK(Scoped["Entities"][1]["Components"]["ChildOf"]["Parent"] == "root");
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
        Refused(Json::MakeArray({Json{{"Name", "Desk"}, {"Components", {{"ChildOf", {{"Parent", "Lobby"}}}}}}})),
        ContainsSubstring("'Desk': ChildOf.Parent 'Lobby' is neither a uuid nor the name of an entity of this file")
    );
    CHECK_THAT(
        Refused(
            Json::MakeArray({
                Json{{"Name", "Lobby"}},
                Json{{"Name", "Lobby"}},
                Json{{"Name", "Desk"}, {"Components", {{"ChildOf", {{"Parent", "Lobby"}}}}}},
            })
        ),
        ContainsSubstring("'Lobby' names more than one entity of this file")
    );
}
