#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <string>
#include <utility>

#include "plana/core/Json.h"
#include "plana/core/Uuid.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/World.h"

// Prefab hot reload: a changed prefab file patches its live instances field by field.

namespace {

using Catch::Matchers::ContainsSubstring;
using plana::core::PrefabPath;
using plana::world::EntityId;
using plana::world::World;

constexpr const char* LampUuid = "5b0f7a3c-1d2e-4f60-8a91-0c3d5e7f9b24";
constexpr const char* ShadeUuid = "6c1a8b4d-2e3f-4a71-9b02-1d4e6f8a0c35";
constexpr const char* SwitchUuid = "7d2b9c5e-3f4a-4b82-8c13-2e5f7a9b1d46";
constexpr const char* OtherRootUuid = "8e3cad6f-4a5b-4c93-9d24-3f6a8b0c2e57";

[[nodiscard]] PrefabPath LampPrefab() {
    return PrefabPath("game://prefabs/lamp.prefab.json");
}

[[nodiscard]] plana::core::Uuid ParseUuid(const std::string& Text) {
    plana::core::Uuid Parsed{};
    REQUIRE(plana::core::Uuid::TryParse(Text, Parsed));
    return Parsed;
}

[[nodiscard]] plana::core::Json MakeEntity(const char* Uuid, const char* Name, plana::core::Json Components) {
    return {{"uuid", Uuid}, {"name", Name}, {"components", std::move(Components)}};
}

[[nodiscard]] plana::core::Json MakeShade(const char* Name, plana::core::Json Mesh) {
    return MakeEntity(
        ShadeUuid,
        Name,
        {{"Transform", {{"position", {0.0, 1.0, 0.0}}}}, {"ChildOf", {{"parent", LampUuid}}}, {"Mesh", std::move(Mesh)}}
    );
}

// Version 1: a lamp with a sphere mesh and a shade above it.
[[nodiscard]] plana::core::Json MakeLampV1() {
    return {
        {"schema_version", 5},
        {"entities",
         {MakeEntity(
              LampUuid,
              "Lamp",
              {{"Transform", plana::core::Json::MakeObject()},
               {"Mesh", {{"mesh_asset_path", "engine://primitives/sphere"}}}}
          ),
          MakeShade("Shade", {{"mesh_asset_path", "engine://primitives/box"}, {"cast_shadows", false}})}},
    };
}

struct LampWorld {
    World Target;

    LampWorld() {
        plana::runtime::Runtime::RegisterEngineComponents(Target);
        // The first reload of a prefab not read yet just caches it.
        REQUIRE(Target.GetPrefabs().Reload(Target, LampPrefab(), MakeLampV1()));
    }

    EntityId Spawn(const char* RootUuid, const char* Name, plana::core::WorldPosition64 Position) {
        plana::world::PendingPrefabSpawn Spawn{.Prefab = LampPrefab(), .RootUuid = ParseUuid(RootUuid)};
        Spawn.Options.Name = Name;
        Spawn.Options.Position = Position;
        REQUIRE(plana::world::SpawnPrefabNow(Target, Spawn));
        return Target.FindEntityByUuid(Spawn.RootUuid);
    }

    [[nodiscard]] EntityId Part(EntityId Root, const char* LocalUuid) {
        const auto Template = Target.GetPrefabs().Get(Target, LampPrefab());
        REQUIRE(Template);
        return Target.FindEntityByUuid(
            plana::world::MakePrefabInstanceUuid(Target.GetUuid(Root), **Template, ParseUuid(LocalUuid))
        );
    }

    template <typename ComponentType>
    [[nodiscard]] const ComponentType& Read(EntityId Entity) const {
        const auto* const Found = Target.TryGet<ComponentType>(Entity);
        REQUIRE(Found != nullptr);
        return *Found;
    }
};

}  // namespace

TEST_CASE("Prefab hot reload patches only what the file changed in every instance", "[world][prefab]") {
    LampWorld Lamps;
    const EntityId First = Lamps.Spawn(LampUuid, "LampA", {1.0, 0.0, 0.0});
    const EntityId Second = Lamps.Spawn(OtherRootUuid, "LampB", {5.0, 0.0, 0.0});
    // A value the file never names, changed while the game ran.
    Lamps.Target.GetOrAdd<plana::world::MaterialOverrideComponent>(Lamps.Part(First, ShadeUuid))
        .TintColor = {0.2f, 0.4f, 0.6f, 1.0f};

    plana::core::Json Version2 = MakeLampV1();
    // The root moves in the file and its mesh changes; only the mesh reaches the instances.
    Version2["entities"][0]["components"]["Transform"]["position"] = {9.0, 9.0, 9.0};
    Version2["entities"][0]["components"]["Mesh"]["mesh_asset_path"] = "engine://primitives/box";
    // The shade is renamed and drops cast_shadows (back to the default, true).
    Version2["entities"][1] = MakeShade("Glass", {{"mesh_asset_path", "engine://primitives/box"}});
    // A switch is added under the root.
    Version2["entities"].PushBack(MakeEntity(
        SwitchUuid,
        "Switch",
        {{"Transform", {{"position", {0.2, 0.5, 0.0}}}}, {"ChildOf", {{"parent", LampUuid}}}}
    ));
    REQUIRE(Lamps.Target.GetPrefabs().Reload(Lamps.Target, LampPrefab(), Version2));

    for (const EntityId Root : {First, Second}) {
        CHECK(Lamps.Read<plana::world::MeshComponent>(Root).MeshAssetPath.GetPath() == "engine://primitives/box");
        const EntityId Shade = Lamps.Part(Root, ShadeUuid);
        CHECK(Lamps.Read<plana::world::NameComponent>(Shade).Name == "Glass");
        CHECK(Lamps.Read<plana::world::MeshComponent>(Shade).CastShadows);
        const EntityId Switch = Lamps.Part(Root, SwitchUuid);
        REQUIRE(Switch.IsValid());
        CHECK(Lamps.Read<plana::world::ChildOfComponent>(Switch).Parent.Id == Lamps.Target.GetUuid(Root));
    }
    // Each root keeps its own placement and name; runtime values the file does not name stay.
    CHECK(Lamps.Read<plana::world::TransformComponent>(First).Position.X == 1.0);
    CHECK(Lamps.Read<plana::world::TransformComponent>(Second).Position.X == 5.0);
    CHECK(Lamps.Read<plana::world::NameComponent>(Second).Name == "LampB");
    CHECK(Lamps.Read<plana::world::MaterialOverrideComponent>(Lamps.Part(First, ShadeUuid)).TintColor.x == 0.2f);
    CHECK(Lamps.Target.GetAliveEntityCount() == 6u);

    // Version 3 drops the switch and the root's mesh.
    plana::core::Json Version3 = Version2;
    REQUIRE(Version3["entities"].EraseElement(2));
    REQUIRE(Version3["entities"][0]["components"].Erase("Mesh"));
    REQUIRE(Lamps.Target.GetPrefabs().Reload(Lamps.Target, LampPrefab(), Version3));
    CHECK(Lamps.Target.GetAliveEntityCount() == 4u);
    CHECK(Lamps.Target.TryGet<plana::world::MeshComponent>(First) == nullptr);
    CHECK_FALSE(Lamps.Part(Second, SwitchUuid).IsValid());
}

TEST_CASE("Prefab hot reload leaves removed parts removed and refuses a broken file", "[world][prefab]") {
    LampWorld Lamps;
    const EntityId Root = Lamps.Spawn(LampUuid, "LampA", {0.0, 0.0, 0.0});
    const plana::core::Uuid ShadeInstance = Lamps.Target.GetUuid(Lamps.Part(Root, ShadeUuid));

    SECTION("a part gameplay removed is not brought back, nor are children under it") {
        REQUIRE(Lamps.Target.Despawn(Lamps.Part(Root, ShadeUuid)));
        plana::core::Json Version2 = MakeLampV1();
        Version2["entities"][1]["name"] = "Glass";
        Version2["entities"].PushBack(MakeEntity(
            SwitchUuid,
            "Switch",
            {{"Transform", plana::core::Json::MakeObject()}, {"ChildOf", {{"parent", ShadeUuid}}}}
        ));
        REQUIRE(Lamps.Target.GetPrefabs().Reload(Lamps.Target, LampPrefab(), Version2));
        CHECK_FALSE(Lamps.Target.FindEntityByUuid(ShadeInstance).IsValid());
        CHECK(Lamps.Target.GetAliveEntityCount() == 1u);
    }
    SECTION("a file that fails the checks changes nothing") {
        plana::core::Json Broken = MakeLampV1();
        Broken["entities"][1]["components"]["Mesh"]["no_such_field"] = 1;
        Broken["entities"][0]["name"] = "Renamed";
        const plana::core::Result<void> Refused = Lamps.Target.GetPrefabs().Reload(Lamps.Target, LampPrefab(), Broken);
        REQUIRE_FALSE(Refused);
        CHECK_THAT(Refused.error().Message, ContainsSubstring("no_such_field"));
        CHECK(
            Lamps.Read<plana::world::MeshComponent>(Lamps.Part(Root, ShadeUuid)).MeshAssetPath.GetPath() ==
            "engine://primitives/box"
        );
    }
    SECTION("a new root uuid cannot be matched to live instances") {
        plana::core::Json Moved = MakeLampV1();
        Moved["entities"][0]["uuid"] = OtherRootUuid;
        Moved["entities"][1]["components"]["ChildOf"]["parent"] = OtherRootUuid;
        const plana::core::Result<void> Refused = Lamps.Target.GetPrefabs().Reload(Lamps.Target, LampPrefab(), Moved);
        REQUIRE_FALSE(Refused);
        CHECK(Refused.error().Code == plana::core::ErrorCode::Refused);
        CHECK_THAT(Refused.error().Message, ContainsSubstring("root uuid changed"));
    }
}
