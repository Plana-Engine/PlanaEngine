#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <filesystem>
#include <fstream>
#include <string>

#include "TestTemporaryPath.h"
#include "plana/core/Json.h"
#include "plana/platform/FileSystem.h"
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

// Gives the world one entity, to check that a refused scene leaves it as it was.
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
        "'scene_name' must be a string"
    );
    CheckRefused(
        "no entities array",
        Json{{"schema_version", plana::world::SceneSerializer::CurrentSchemaVersion}},
        "'entities' array"
    );
    CheckRefused(
        "an entity that is no object",
        MakeScene(Json::MakeArray({Json(3)})),
        "entity entry must be a JSON object"
    );
    CheckRefused(
        "an invalid uuid",
        MakeScene(Json::MakeArray({Json{{"uuid", "not-a-uuid"}}})),
        "entity 'uuid' is invalid"
    );
    CheckRefused(
        "a name that is no string",
        MakeScene(Json::MakeArray({Json{{"name", 7}}})),
        "entity 'name' must be a string"
    );
    CheckRefused("the old tag key", MakeScene(Json::MakeArray({Json{{"tag", "Player"}}})), "migrate_scenes.py");
    CheckRefused(
        "components that are no object",
        MakeScene(Json::MakeArray({Json{{"components", Json::MakeArray()}}})),
        "entity 'components' must be a JSON object"
    );

    // An entity without components is an empty entity.
    plana::world::World World;
    REQUIRE(plana::world::SceneSerializer::FromJson(World, MakeScene(Json::MakeArray({Json{{"name", "Bare"}}}))));
    CHECK(World.FindEntityByName("Bare").IsValid());
}

TEST_CASE("Scene files that are missing or not JSON do not load", "[world][scene]") {
    const plana::test::ScopedTemporaryDirectory Folder("scene_serializer_files");
    plana::platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize({.CustomContentRoot = Folder.Path.generic_string()}));
    plana::world::World World;
    LoadKeeper(World);

    const std::filesystem::path Missing = Folder.Path / "missing.scene.json";
    const plana::core::Result<void> NotThere =
        plana::world::SceneSerializer::LoadSceneFile(World, Vfs, Missing.generic_string());
    REQUIRE_FALSE(NotThere);
    CHECK(NotThere.error().Code == plana::core::ErrorCode::NotFound);
    CHECK_THAT(NotThere.error().Message, ContainsSubstring("scene file not found"));

    const std::filesystem::path Broken = Folder.Path / "broken.scene.json";
    std::ofstream(Broken) << "{ not json";
    const plana::core::Result<void> NotJson =
        plana::world::SceneSerializer::LoadSceneFile(World, Vfs, Broken.generic_string());
    REQUIRE_FALSE(NotJson);
    CHECK(NotJson.error().Code == plana::core::ErrorCode::InvalidData);
    CHECK_THAT(NotJson.error().Message, ContainsSubstring("invalid JSON syntax"));

    CHECK(World.FindEntityByName("Keeper").IsValid());
}
