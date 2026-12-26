#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "TestResult.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/PathText.h"
#include "plana/core/Reflection.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/EntityRef.h"
#include "plana/world/Prefab.h"
#include "plana/world/World.h"

namespace {

using Catch::Matchers::ContainsSubstring;
using plana::core::PrefabPath;
using plana::world::PrefabTemplate;

constexpr const char* RootUuid = "11111111-1111-4111-8111-111111111111";
constexpr const char* BarrelUuid = "22222222-2222-4222-8222-222222222222";
constexpr const char* SightUuid = "33333333-3333-4333-8333-333333333333";
constexpr const char* OutsideUuid = "44444444-4444-4444-8444-444444444444";

struct ComponentWorld {
    plana::world::World World;

    ComponentWorld() {
        plana::runtime::Runtime::RegisterEngineComponents(World);
    }
};

struct WatchListComponent {
    std::vector<plana::world::EntityRef> Watched;

    [[nodiscard]] static const plana::core::TypeDescriptor& DescribeType() {
        static const plana::core::TypeDescriptor Descriptor =
            plana::core::TypeBuilder<WatchListComponent>("Entities this one keeps an eye on")
                .Field("Watched", &WatchListComponent::Watched)
                .Describe("Uuids of them")
                .Build();
        return Descriptor;
    }
};

[[nodiscard]] plana::core::Json MakeEntity(const char* Uuid, const char* Name, const char* ParentUuid = nullptr) {
    plana::core::Json Components = {{"Transform", {{"position", {0.0, 1.0, 0.0}}}}};
    if (ParentUuid != nullptr) {
        Components["ChildOf"] = {{"parent", ParentUuid}};
    }
    return {{"uuid", Uuid}, {"name", Name}, {"components", Components}};
}

[[nodiscard]] plana::core::Json MakeGunPrefab() {
    plana::core::Json Sight = MakeEntity(SightUuid, "Sight", BarrelUuid);
    Sight["components"]["Camera"] = plana::core::Json::MakeObject();
    Sight["components"]["DepthOfField"] = {{"focus_target", BarrelUuid}};
    return {
        {"schema_version", 5},
        {"entities", {Sight, MakeEntity(BarrelUuid, "Barrel", RootUuid), MakeEntity(RootUuid, "Gun")}},
    };
}

[[nodiscard]] plana::core::Json MakeWatchingGunPrefab() {
    plana::core::Json Prefab = MakeGunPrefab();
    Prefab["entities"][2]["components"]["WatchList"] = {{"watched", {BarrelUuid, SightUuid}}};
    return Prefab;
}

[[nodiscard]] std::string ReadError(const plana::core::Json& Prefab) {
    const ComponentWorld Components;
    const plana::platform::VirtualFileSystem NoFiles;
    const plana::core::Result<PrefabTemplate> Read =
        plana::world::ReadPrefabJson(Components.World, NoFiles, PrefabPath("game://prefabs/gun.prefab.json"), Prefab);
    REQUIRE_FALSE(Read);
    CHECK(Read.error().Code == plana::core::ErrorCode::InvalidData);
    return Read.error().Message;
}

[[nodiscard]] PrefabTemplate ReadGun(const plana::world::World& Components, const plana::core::Json& Prefab) {
    const plana::platform::VirtualFileSystem NoFiles;
    plana::core::Result<PrefabTemplate> Read =
        plana::world::ReadPrefabJson(Components, NoFiles, PrefabPath("game://prefabs/gun.prefab.json"), Prefab);
    REQUIRE(Read);
    return *std::move(Read);
}

[[nodiscard]] plana::core::Uuid ParseUuid(const std::string& Text) {
    return plana::test::ValueOf(plana::core::Uuid::Parse(Text));
}

}  // namespace

TEST_CASE("Prefab: a checked prefab lists the root first and every parent before its children", "[world][prefab]") {
    const ComponentWorld Components;
    const PrefabTemplate Template = ReadGun(Components.World, MakeGunPrefab());
    REQUIRE(Template.Entities.size() == 3u);
    CHECK(Template.Entities[0].Name == "Gun");
    CHECK_FALSE(Template.Entities[0].LocalParentUuid.IsValid());
    CHECK(Template.Entities[1].Name == "Barrel");
    CHECK(Template.Entities[1].LocalParentUuid == ParseUuid(RootUuid));
    CHECK(Template.Entities[2].Name == "Sight");
    CHECK(Template.Path.GetPath() == "game://prefabs/gun.prefab.json");
    CHECK(Template.ContentHash != 0u);

    plana::core::Json Changed = MakeGunPrefab();
    Changed["entities"][1]["name"] = "LongBarrel";
    const PrefabTemplate ChangedTemplate = ReadGun(Components.World, Changed);
    CHECK(ChangedTemplate.ContentHash != Template.ContentHash);
}

TEST_CASE("Prefab: instance Uuids come from the instance root and links follow them", "[world][prefab]") {
    const ComponentWorld Components;
    const PrefabTemplate Template = ReadGun(Components.World, MakeGunPrefab());

    const plana::core::Uuid FirstRoot = plana::core::Uuid::FromName("first instance");
    const plana::core::Uuid SecondRoot = plana::core::Uuid::FromName("second instance");
    const auto First = plana::world::MakePrefabInstanceEntities(Components.World, Template, FirstRoot);
    REQUIRE(First.size() == 3u);
    CHECK(First[0].Id == FirstRoot);
    CHECK(First[0].Name == "Gun");

    const std::string Barrel = First[1].Id.ToString();
    const std::string Sight = First[2].Id.ToString();
    CHECK(Barrel != BarrelUuid);
    CHECK(Barrel == plana::world::MakePrefabInstanceUuid(FirstRoot, Template, ParseUuid(BarrelUuid)).ToString());
    CHECK(First[1].Components["ChildOf"]["parent"] == FirstRoot.ToString());
    CHECK(First[2].Components["ChildOf"]["parent"] == Barrel);
    CHECK(First[2].Components["DepthOfField"]["focus_target"] == Barrel);
    CHECK(First[2].Components["Transform"]["position"] == plana::core::Json{0.0, 1.0, 0.0});

    CHECK(plana::world::MakePrefabInstanceEntities(Components.World, Template, FirstRoot) == First);
    const auto Second = plana::world::MakePrefabInstanceEntities(Components.World, Template, SecondRoot);
    CHECK(Second[1].Id.ToString() != Barrel);
    CHECK(Second[2].Id.ToString() != Sight);
    CHECK(Second[2].Components["ChildOf"]["parent"] == Second[1].Id.ToString());
}

TEST_CASE("Prefab: a broken prefab is refused as a whole with the reason", "[world][prefab]") {
    SECTION("format") {
        plana::core::Json Prefab = MakeGunPrefab();
        Prefab["schema_version"] = 4;
        CHECK_THAT(ReadError(Prefab), ContainsSubstring("schema_version must be 5"));
        CHECK_THAT(ReadError({{"schema_version", 5}}), ContainsSubstring("entities"));
        CHECK_THAT(
            ReadError({{"schema_version", 5}, {"entities", plana::core::Json::MakeArray()}}),
            ContainsSubstring("at least one entity")
        );
        Prefab = MakeGunPrefab();
        Prefab["instances"] = plana::core::Json::MakeArray();
        CHECK_THAT(ReadError(Prefab), ContainsSubstring("instances"));
        Prefab = MakeGunPrefab();
        Prefab["entities"][0]["components"] = plana::core::Json::MakeArray();
        CHECK_THAT(ReadError(Prefab), ContainsSubstring("must be an object"));
    }
    SECTION("uuids") {
        plana::core::Json Prefab = MakeGunPrefab();
        Prefab["entities"][2].Erase("uuid");
        Prefab["entities"][2].Erase("name");  // a named entity's uuid comes from its name
        CHECK_THAT(ReadError(Prefab), ContainsSubstring("uuid"));
        Prefab = MakeGunPrefab();
        Prefab["entities"][2]["uuid"] = "not-a-uuid";
        CHECK_THAT(ReadError(Prefab), ContainsSubstring("valid uuid"));
        Prefab = MakeGunPrefab();
        Prefab["entities"][0]["uuid"] = BarrelUuid;
        CHECK_THAT(ReadError(Prefab), ContainsSubstring("used by two entities"));
    }
    SECTION("hierarchy") {
        plana::core::Json Prefab = MakeGunPrefab();
        Prefab["entities"][1]["components"].Erase("ChildOf");
        CHECK_THAT(ReadError(Prefab), ContainsSubstring("exactly one root"));
        Prefab = MakeGunPrefab();
        Prefab["entities"][1]["components"]["ChildOf"]["parent"] = OutsideUuid;
        CHECK_THAT(ReadError(Prefab), ContainsSubstring("not an entity of this prefab"));
        Prefab = MakeGunPrefab();
        Prefab["entities"][1]["components"]["ChildOf"]["parent"] = SightUuid;
        CHECK_THAT(ReadError(Prefab), ContainsSubstring("cycle"));
    }
    SECTION("components") {
        plana::core::Json Prefab = MakeGunPrefab();
        Prefab["entities"][2]["components"]["NoSuchThing"] = plana::core::Json::MakeObject();
        CHECK_THAT(ReadError(Prefab), ContainsSubstring("NoSuchThing"));
        Prefab = MakeGunPrefab();
        Prefab["entities"][2]["components"]["Prefab"] = {{"path", "game://prefabs/scope.prefab.json"}};
        CHECK_THAT(ReadError(Prefab), ContainsSubstring("do not nest"));
        Prefab = MakeGunPrefab();
        Prefab["entities"][1]["components"]["RigidBody"] = plana::core::Json::MakeObject();
        CHECK_THAT(ReadError(Prefab), ContainsSubstring("only works on the prefab's root"));
        Prefab = MakeGunPrefab();
        Prefab["entities"][0]["components"]["DepthOfField"] = {{"focus_target", OutsideUuid}};
        CHECK_THAT(ReadError(Prefab), ContainsSubstring("DepthOfField.focus_target"));
    }
}

TEST_CASE("Prefab: paths say where prefabs live and the codec refuses other strings", "[world][prefab]") {
    CHECK(plana::core::CheckAssetPathForm(plana::core::AssetPathKind::Prefab, "game://prefabs/ball.prefab.json"));
    CHECK(
        plana::core::CheckAssetPathForm(plana::core::AssetPathKind::Prefab, "engine://prefabs/props/crate.prefab.json")
    );
    CHECK_THAT(
        plana::test::FailureMessage(
            plana::core::CheckAssetPathForm(plana::core::AssetPathKind::Prefab, "game://scenes/ball.prefab.json")
        ),
        ContainsSubstring("engine://prefabs/, game://prefabs/ or engine://local/prefabs/")
    );
    CHECK_FALSE(plana::core::CheckAssetPathForm(plana::core::AssetPathKind::Prefab, "prefabs/ball.prefab.json"));
    CHECK_FALSE(plana::core::CheckAssetPathForm(plana::core::AssetPathKind::Prefab, "game://prefabs/ball.json"));
    CHECK_FALSE(plana::core::CheckAssetPathForm(plana::core::AssetPathKind::Prefab, "game://prefabs/.prefab.json"));
    CHECK(
        plana::core::CheckAssetPathForm(
            plana::core::AssetPathKind::Prefab,
            "engine://local/prefabs/stage/lights.prefab.json"
        )
    );
    CHECK(
        plana::core::CheckAssetPathForm(
            plana::core::AssetPathKind::Prefab,
            "engine://editor/prefabs/prefab_thumbnail/sun_and_sky.prefab.json"
        )
    );
    CHECK_FALSE(
        plana::core::CheckAssetPathForm(plana::core::AssetPathKind::Prefab, "engine://local/scenes/lights.prefab.json")
    );
    CHECK_FALSE(
        plana::core::CheckAssetPathForm(plana::core::AssetPathKind::Prefab, "engine://local/prefabs/.prefab.json")
    );

    using Codec = plana::core::FieldCodec<PrefabPath>;
    const plana::core::Result<PrefabPath> Path = Codec::FromJson("game://prefabs/ball.prefab.json");
    REQUIRE(Path.has_value());
    CHECK(Path->IsSet());
    CHECK(Codec::ToJson(*Path) == "game://prefabs/ball.prefab.json");
    const plana::core::Result<PrefabPath> Empty = Codec::FromJson("");
    REQUIRE(Empty.has_value());
    CHECK_FALSE(Empty->IsSet());
    CHECK_THAT(plana::test::FailureMessage(Codec::FromJson(3)), ContainsSubstring("prefab path"));
    CHECK_THAT(
        plana::test::FailureMessage(Codec::FromJson("game://prefabs/ball.json")),
        ContainsSubstring("is not a prefab path")
    );
}

TEST_CASE("Prefab: reading a file names the path in every error", "[world][prefab]") {
    const plana::test::ScopedTemporaryDirectory Content("prefab_read");
    std::filesystem::create_directories(Content.Path / "prefabs");
    {
        std::ofstream(Content.Path / "prefabs" / "gun.prefab.json") << plana::core::ToCompactJsonText(MakeGunPrefab());
        std::ofstream(Content.Path / "prefabs" / "broken.prefab.json") << "{ not json";
        plana::core::Json Unparented = MakeGunPrefab();
        Unparented["entities"][1]["components"].Erase("ChildOf");
        std::ofstream(Content.Path / "prefabs" / "two_roots.prefab.json") << plana::core::ToCompactJsonText(Unparented);
    }
    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig Config{};
    Config.GameContentRoot = Content.Path.string();
    Vfs.Initialize(Config);
    const ComponentWorld Components;

    const plana::core::Result<PrefabTemplate> Template =
        plana::world::ReadPrefabFile(Components.World, Vfs, PrefabPath("game://prefabs/gun.prefab.json"));
    REQUIRE(Template);
    CHECK(Template->Entities.size() == 3u);

    const auto ReadFails = [&](const char* Path, plana::core::ErrorCode Code = plana::core::ErrorCode::InvalidData) {
        const plana::core::Result<PrefabTemplate> Read =
            plana::world::ReadPrefabFile(Components.World, Vfs, PrefabPath(plana::core::PathText{Path}));
        REQUIRE_FALSE(Read);
        CHECK(Read.error().Code == Code);
        return Read.error().Message;
    };
    CHECK_THAT(
        ReadFails("game://prefabs/missing.prefab.json", plana::core::ErrorCode::NotFound),
        ContainsSubstring("'game://prefabs/missing.prefab.json' not found")
    );
    CHECK_THAT(ReadFails("game://prefabs/broken.prefab.json"), ContainsSubstring("is not valid JSON"));
    CHECK_THAT(
        ReadFails("game://prefabs/two_roots.prefab.json"),
        ContainsSubstring("prefab 'game://prefabs/two_roots.prefab.json': ")
    );
    CHECK_THAT(ReadFails("game://scenes/gun.scene.json"), ContainsSubstring("is not a prefab path"));
}

namespace {

struct PrefabContent {
    plana::test::ScopedTemporaryDirectory Directory{"prefab_spawn"};
    plana::platform::VirtualFileSystem Vfs;

    PrefabContent() {
        std::filesystem::create_directories(Directory.Path / "prefabs");
        std::ofstream(Directory.Path / "prefabs" / "gun.prefab.json")
            << plana::core::ToCompactJsonText(MakeGunPrefab());
        plana::platform::VfsConfig Config{};
        Config.GameContentRoot = Directory.Path.string();
        Vfs.Initialize(Config);
    }
};

[[nodiscard]] PrefabPath GunPrefab() {
    return PrefabPath("game://prefabs/gun.prefab.json");
}

}  // namespace

TEST_CASE("Prefab: a component is read from the root of a prefab without spawning it", "[world][prefab]") {
    const PrefabContent Content;
    ComponentWorld Components;
    plana::world::World& World = Components.World;
    World.GetPrefabs().SetFileSystem(&Content.Vfs);

    REQUIRE(World.ReadPrefabRoot<plana::world::TransformComponent>(GunPrefab()));
    CHECK(World.GetAliveEntityCount() == 0u);
    CHECK_FALSE(World.ReadPrefabRoot<plana::world::CameraComponent>(GunPrefab()));
    CHECK_FALSE(World.ReadPrefabRoot<plana::world::TransformComponent>(PrefabPath("game://prefabs/none.prefab.json")));
}

TEST_CASE("Prefab: Commands.SpawnPrefab brings the whole instance in at the sync point", "[world][prefab]") {
    const PrefabContent Content;
    ComponentWorld Components;
    plana::world::World& World = Components.World;
    World.GetPrefabs().SetFileSystem(&Content.Vfs);

    plana::world::PrefabSpawnOptions Options{
        .Position = plana::core::WorldPosition64{1.0, 2.0, 3.0},
        .Scale = plana::core::Vec3{2.0f, 2.0f, 2.0f},
        .Name = "Gun7",
    };
    Options.SetRootField(&plana::world::ProjectionComponent::NearPlaneM, 0.5f)
        .SetRootComponent(plana::world::CameraComponent{})  // Projection needs a camera
        .SetRootComponent(plana::world::TagComponent{.Tag = "Spawned"});
    const plana::world::EntityRef Root = World.GetCommands().SpawnPrefab(GunPrefab(), std::move(Options));
    REQUIRE(Root.IsSet());
    CHECK_FALSE(World.Resolve(Root).IsValid());
    CHECK(World.GetAliveEntityCount() == 0u);

    World.ApplyCommands();
    const plana::world::EntityId RootEntity = World.Resolve(Root);
    REQUIRE(RootEntity.IsValid());
    CHECK(World.GetAliveEntityCount() == 3u);
    CHECK(World.Get<plana::world::NameComponent>(RootEntity).Name == "Gun7");
    const auto* RootTransform = World.TryGet<plana::world::TransformComponent>(RootEntity);
    REQUIRE(RootTransform != nullptr);
    CHECK(RootTransform->Position.Y == 2.0);
    CHECK(RootTransform->Scale.x == 2.0f);
    REQUIRE(World.TryGet<plana::world::PrefabComponent>(RootEntity) != nullptr);
    CHECK(World.Get<plana::world::PrefabComponent>(RootEntity).Path == GunPrefab());
    REQUIRE(World.TryGet<plana::world::ProjectionComponent>(RootEntity) != nullptr);
    CHECK(World.Get<plana::world::ProjectionComponent>(RootEntity).NearPlaneM == 0.5f);
    REQUIRE(World.TryGet<plana::world::TagComponent>(RootEntity) != nullptr);
    CHECK(World.Get<plana::world::TagComponent>(RootEntity).Tag == "Spawned");

    const plana::world::EntityId Barrel = World.FindEntityByName("Barrel");
    REQUIRE(Barrel.IsValid());
    REQUIRE(World.TryGet<plana::world::ChildOfComponent>(Barrel) != nullptr);
    CHECK(World.Get<plana::world::ChildOfComponent>(Barrel).Parent.Id == Root.Id);
    CHECK(World.TryGet<plana::world::PrefabComponent>(Barrel) == nullptr);
    const auto* RootGlobal = World.TryGet<plana::world::GlobalTransformComponent>(RootEntity);
    REQUIRE(RootGlobal != nullptr);
    CHECK(RootGlobal->Position.Y == 2.0);
    const auto* SightGlobal = World.TryGet<plana::world::GlobalTransformComponent>(World.FindEntityByName("Sight"));
    REQUIRE(SightGlobal != nullptr);
    CHECK(SightGlobal->Position.X == 1.0);
    CHECK(SightGlobal->Position.Y == 6.0);
    CHECK(SightGlobal->Position.Z == 3.0);

    ComponentWorld Replay;
    Replay.World.GetPrefabs().SetFileSystem(&Content.Vfs);
    CHECK(Replay.World.GetCommands().SpawnPrefab(GunPrefab()).Id == Root.Id);

    World.GetCommands().Despawn(RootEntity);
    World.ApplyCommands();
    CHECK(World.GetAliveEntityCount() == 0u);
}

TEST_CASE("Prefab: a spawn keeps the root's own rotation and scale unless it gives others", "[world][prefab]") {
    PrefabContent Content;
    plana::core::Json Turned = MakeGunPrefab();
    Turned["entities"][2]["components"]["Transform"] = {{"rotation", {0.0, 90.0, 0.0}}, {"scale", {3.0, 3.0, 3.0}}};
    REQUIRE(Content.Vfs.WriteTextAtomic("game://prefabs/turned.prefab.json", plana::core::ToCanonicalJsonText(Turned)));
    ComponentWorld Components;
    plana::world::World& World = Components.World;
    World.GetPrefabs().SetFileSystem(&Content.Vfs);
    const PrefabPath Path("game://prefabs/turned.prefab.json");
    const plana::world::EntityRef Own =
        World.GetCommands().SpawnPrefab(Path, {.Position = plana::core::WorldPosition64{1.0, 0.0, 0.0}});
    const plana::world::EntityRef Given = World.GetCommands().SpawnPrefab(
        Path,
        {.Rotation = plana::core::Quat{1.0f, 0.0f, 0.0f, 0.0f}, .Scale = plana::core::Vec3{1.0f, 1.0f, 1.0f}}
    );
    World.ApplyCommands();

    const auto& OwnTransform = World.Get<plana::world::TransformComponent>(World.Resolve(Own));
    CHECK(OwnTransform.Position.X == 1.0);
    CHECK(OwnTransform.Scale.x == 3.0f);
    CHECK(std::abs(OwnTransform.Rotation.y) > 0.7f);
    const auto& GivenTransform = World.Get<plana::world::TransformComponent>(World.Resolve(Given));
    CHECK(GivenTransform.Scale.x == 1.0f);
    CHECK(GivenTransform.Rotation.y == 0.0f);
}

TEST_CASE("Prefab: commands take the EntityRef of a prefab spawned in the same tick", "[world][prefab][commands]") {
    const PrefabContent Content;
    ComponentWorld Components;
    plana::world::World& World = Components.World;
    World.GetPrefabs().SetFileSystem(&Content.Vfs);
    plana::world::Commands& Queue = World.GetCommands();
    const plana::world::EntityRef Gun = Queue.SpawnPrefab(GunPrefab());

    SECTION("Despawn removes the whole instance") {
        const plana::world::EntityRef Kept = Queue.SpawnPrefab(GunPrefab());
        Queue.Despawn(Gun);
        World.ApplyCommands();
        CHECK_FALSE(World.Resolve(Gun).IsValid());
        CHECK(World.Resolve(Kept).IsValid());
        CHECK(World.GetAliveEntityCount() == 3u);
    }
    SECTION("Insert and Remove edit the root in order") {
        Queue.Insert(Gun, plana::world::VisibilityComponent{.Value = plana::world::Visibility::Hidden});
        Queue.Insert(Gun, plana::world::CameraComponent{});
        Queue.Remove<plana::world::CameraComponent>(Gun);
        World.ApplyCommands();
        const plana::world::EntityId Root = World.Resolve(Gun);
        REQUIRE(World.Has<plana::world::VisibilityComponent>(Root));
        CHECK(World.Get<plana::world::VisibilityComponent>(Root).Value == plana::world::Visibility::Hidden);
        CHECK_FALSE(World.Has<plana::world::CameraComponent>(Root));
    }
    SECTION("a refused spawn leaves its commands without effect") {
        const plana::world::EntityRef Missing = Queue.SpawnPrefab(PrefabPath("game://prefabs/missing.prefab.json"));
        Queue.Insert(Missing, plana::world::CameraComponent{});
        Queue.Despawn(Missing);
        World.ApplyCommands();
        CHECK(World.GetAliveEntityCount() == 3u);
    }
}

TEST_CASE("Prefab: a spawn that cannot complete creates nothing", "[world][prefab]") {
    const PrefabContent Content;
    ComponentWorld Components;
    plana::world::World& World = Components.World;

    SECTION("no file system") {
        const plana::world::PendingPrefabSpawn Spawn{.Prefab = GunPrefab(), .RootUuid = ParseUuid(OutsideUuid)};
        const plana::core::Result<void> Spawned = plana::world::SpawnPrefabNow(World, Spawn);
        REQUIRE_FALSE(Spawned);
        CHECK(Spawned.error().Code == plana::core::ErrorCode::Unsupported);
        CHECK_THAT(Spawned.error().Message, ContainsSubstring("no file system"));
    }
    World.GetPrefabs().SetFileSystem(&Content.Vfs);
    SECTION("missing file") {
        const plana::world::EntityRef Root =
            World.GetCommands().SpawnPrefab(PrefabPath("game://prefabs/missing.prefab.json"));
        World.ApplyCommands();
        CHECK_FALSE(World.Resolve(Root).IsValid());
        CHECK(World.GetAliveEntityCount() == 0u);
    }
    SECTION("the same root twice") {
        const plana::world::PendingPrefabSpawn Spawn{.Prefab = GunPrefab(), .RootUuid = ParseUuid(OutsideUuid)};
        REQUIRE(plana::world::SpawnPrefabNow(World, Spawn));
        CHECK(World.GetAliveEntityCount() == 3u);
        const plana::core::Result<void> Again = plana::world::SpawnPrefabNow(World, Spawn);
        REQUIRE_FALSE(Again);
        CHECK(Again.error().Code == plana::core::ErrorCode::Refused);
        CHECK_THAT(Again.error().Message, ContainsSubstring("already used by entity 'Gun'"));
        CHECK(World.GetAliveEntityCount() == 3u);
    }
    SECTION("a child Uuid already taken") {
        const plana::core::Result<PrefabTemplate> Template =
            plana::world::ReadPrefabFile(World, Content.Vfs, GunPrefab());
        REQUIRE(Template);
        const plana::core::Uuid Root = ParseUuid(OutsideUuid);
        const plana::core::Uuid Sight = plana::world::MakePrefabInstanceUuid(Root, *Template, ParseUuid(SightUuid));
        REQUIRE(World.SpawnWithUuid("Squatter", Sight).IsValid());
        const plana::core::Result<void> Spawned =
            plana::world::SpawnPrefabNow(World, {.Prefab = GunPrefab(), .RootUuid = Root});
        REQUIRE_FALSE(Spawned);
        CHECK_THAT(Spawned.error().Message, ContainsSubstring("Squatter"));
        CHECK(World.GetAliveEntityCount() == 1u);
    }
}

TEST_CASE("Prefab: a spawn with a parent attaches the root, or spawns nothing", "[world][prefab]") {
    const PrefabContent Content;
    ComponentWorld Components;
    plana::world::World& World = Components.World;
    World.GetPrefabs().SetFileSystem(&Content.Vfs);
    const auto SpawnError = [&World](const plana::world::PendingPrefabSpawn& Spawn) {
        const plana::core::Result<void> Spawned = plana::world::SpawnPrefabNow(World, Spawn);
        REQUIRE_FALSE(Spawned);
        CHECK(Spawned.error().Code == plana::core::ErrorCode::InvalidData);
        return Spawned.error().Message;
    };
    const plana::core::Uuid HolsterUuid = ParseUuid(OutsideUuid);
    REQUIRE(World.SpawnWithUuid("Holster", HolsterUuid).IsValid());
    World.GetOrAdd<plana::world::TransformComponent>(World.FindEntityByUuid(HolsterUuid));

    SECTION("an alive parent") {
        plana::world::PrefabSpawnOptions Options{.Position = plana::core::WorldPosition64{0.0, 0.1, 0.0}};
        Options.Parent = plana::world::EntityRef{.Id = HolsterUuid};
        const plana::world::EntityRef Root = World.GetCommands().SpawnPrefab(GunPrefab(), std::move(Options));
        World.ApplyCommands();
        const plana::world::EntityId RootEntity = World.Resolve(Root);
        REQUIRE(RootEntity.IsValid());
        const auto* const ChildOf = World.TryGet<plana::world::ChildOfComponent>(RootEntity);
        REQUIRE(ChildOf != nullptr);
        CHECK(ChildOf->Parent.Id == HolsterUuid);
        CHECK(World.Get<plana::world::TransformComponent>(RootEntity).Position.Y == 0.1);
        REQUIRE(World.IsAlive(World.FindEntityByUuid(HolsterUuid)));
        World.Despawn(World.FindEntityByUuid(HolsterUuid));
        CHECK(World.GetAliveEntityCount() == 0u);
    }
    SECTION("a parent that is not alive") {
        plana::world::PendingPrefabSpawn Spawn{.Prefab = GunPrefab(), .RootUuid = ParseUuid(RootUuid)};
        Spawn.Options.Parent = plana::world::EntityRef{.Id = ParseUuid(SightUuid)};
        CHECK_THAT(SpawnError(Spawn), ContainsSubstring("parent"));
        CHECK(World.GetAliveEntityCount() == 1u);
    }
    SECTION("a root with a root-only component") {
        plana::world::PendingPrefabSpawn Spawn{.Prefab = GunPrefab(), .RootUuid = ParseUuid(RootUuid)};
        Spawn.Options.Parent = plana::world::EntityRef{.Id = HolsterUuid};
        Spawn.Options.SetRootComponent(plana::physics::RigidBodyComponent{});
        CHECK_THAT(SpawnError(Spawn), ContainsSubstring("RigidBody"));
        CHECK(World.GetAliveEntityCount() == 1u);
    }
    SECTION("a parent so deep that the prefab's own levels pass the limit") {
        constexpr plana::u32 MaxDepth = plana::world::World::MaxTransformParentDepth;
        std::vector<plana::world::EntityId> Chain;
        for (plana::u32 Index = 0; Index + 1u < MaxDepth; ++Index) {
            const plana::world::EntityId Link = World.Spawn("Link" + std::to_string(Index));
            World.GetOrAdd<plana::world::TransformComponent>(Link);
            if (!Chain.empty()) {
                World.AddOrReplace<plana::world::ChildOfComponent>(
                    Link,
                    plana::world::ChildOfComponent{.Parent = World.MakeRef(Chain.back())}
                );
            }
            Chain.push_back(Link);
        }
        const plana::usize AliveBefore = World.GetAliveEntityCount();
        plana::world::PendingPrefabSpawn TooDeep{.Prefab = GunPrefab(), .RootUuid = ParseUuid(RootUuid)};
        TooDeep.Options.Parent = World.MakeRef(Chain[MaxDepth - 2u]);
        CHECK_THAT(SpawnError(TooDeep), ContainsSubstring("deepest descendant"));
        CHECK(World.GetAliveEntityCount() == AliveBefore);
        plana::world::PendingPrefabSpawn Fits{.Prefab = GunPrefab(), .RootUuid = ParseUuid(RootUuid)};
        Fits.Options.Parent = World.MakeRef(Chain[MaxDepth - 3u]);
        CHECK(plana::world::SpawnPrefabNow(World, Fits));
        CHECK(World.GetAliveEntityCount() == AliveBefore + 3u);
    }
}

TEST_CASE("Prefab: each entity in a list of links follows its instance and must be in the prefab", "[world][prefab]") {
    ComponentWorld Components;
    Components.World.RegisterComponent<WatchListComponent>();
    const PrefabTemplate Template = ReadGun(Components.World, MakeWatchingGunPrefab());

    const plana::core::Uuid InstanceRoot = plana::core::Uuid::FromName("watching instance");
    const auto Instance = plana::world::MakePrefabInstanceEntities(Components.World, Template, InstanceRoot);
    REQUIRE(Instance.size() == 3u);
    const plana::core::Json Expected =
        plana::core::Json::MakeArray({Instance[1].Id.ToString(), Instance[2].Id.ToString()});
    CHECK(Instance[0].Components["WatchList"]["watched"] == Expected);

    plana::core::Json Outside = MakeWatchingGunPrefab();
    Outside["entities"][2]["components"]["WatchList"]["watched"][1] = OutsideUuid;
    const plana::platform::VirtualFileSystem NoFiles;
    const plana::core::Result<PrefabTemplate> Refused =
        plana::world::ReadPrefabJson(Components.World, NoFiles, PrefabPath("game://prefabs/gun.prefab.json"), Outside);
    REQUIRE_FALSE(Refused);
    CHECK_THAT(Refused.error().Message, ContainsSubstring("WatchList.watched[1]"));
    CHECK_THAT(Refused.error().Message, ContainsSubstring("not an entity of this prefab"));
}
