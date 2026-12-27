#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "TestResult.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/PrefabAuthoring.h"
#include "plana/world/World.h"

namespace {

using namespace plana;
using Catch::Approx;
using Catch::Matchers::ContainsSubstring;
using core::PrefabPath;

[[nodiscard]] PrefabPath Lamp() {
    return PrefabPath("game://prefabs/lamp.prefab.json");
}
[[nodiscard]] PrefabPath RedLamp() {
    return PrefabPath("game://prefabs/red_lamp.prefab.json");
}
[[nodiscard]] PrefabPath DarkRedLamp() {
    return PrefabPath("game://prefabs/dark_red_lamp.prefab.json");
}

[[nodiscard]] core::Json Parse(std::string_view Text) {
    return test::ValueOf(core::Json::Parse(Text));
}

// A post with a bulb that has a glow, and a plate.
[[nodiscard]] core::Json MakeLamp() {
    return Parse(R"({
        "SchemaVersion": 5,
        "Entities": [
            {"Name": "Post", "Components": {"Transform": {}, "DepthOfField": {"FocusTarget": "Bulb"}, "Camera": {}}},
            {"Name": "Bulb", "Components": {
                "Transform": {"Position": [0.0, 2.0, 0.0]},
                "ChildOf": {"Parent": "Post"},
                "Mesh": {"MeshAssetPath": "engine://primitives/sphere", "CastShadows": false}}},
            {"Name": "Glow", "Components": {
                "Transform": {}, "ChildOf": {"Parent": "Bulb"}, "PointLight": {"IntensityLm": 500.0}}},
            {"Name": "Plate", "Components": {"Transform": {}, "ChildOf": {"Parent": "Post"}}}
        ]})");
}

[[nodiscard]] core::Json MakeVariantOf(const PrefabPath& Base, std::string_view Entities) {
    core::Json File = world::MakeEmptyPrefabVariant(Base);
    File["Entities"] = Parse(Entities);
    return File;
}

struct LampContent {
    test::ScopedTemporaryDirectory Directory{"prefab_variant"};
    platform::VirtualFileSystem Files;
    world::World Target;

    LampContent() {
        std::filesystem::create_directories(Directory.Path / "prefabs");
        platform::VfsConfig Config{};
        Config.GameContentRoot = Directory.Path.string();
        Files.Initialize(Config);
        runtime::Runtime::RegisterEngineComponents(Target);
        Target.GetPrefabs().SetFileSystem(&Files);
        Write(Lamp(), MakeLamp());
    }

    void Write(const PrefabPath& Path, const core::Json& File) const {
        const std::string Name = Path.GetPath().substr(std::string_view("game://").size());
        std::ofstream(Directory.Path / Name) << core::ToCanonicalJsonText(File);
    }

    [[nodiscard]] core::Result<world::PrefabTemplate> Read(const PrefabPath& Path) const {
        return world::ReadPrefabFile(Target, Files, Path);
    }

    // Why the variant of the lamp with these entries is refused.
    [[nodiscard]] std::string Refusal(const core::Json& File) const {
        return test::FailureMessage(world::ReadPrefabJson(Target, Files, RedLamp(), File));
    }

    // The file that a save writes after Edit changed the whole prefab.
    template <typename EditFunction>
    [[nodiscard]] core::Json SaveEdited(const PrefabPath& Path, EditFunction&& Edit) const {
        const core::Json File = test::ValueOf(Files.ReadJson(Path.GetPath()));
        core::Json Whole = test::ValueOf(world::ReadWholePrefabJson(Target, Files, Path, File));
        Edit(Whole);
        const auto Edited = test::ValueOf(world::ReadPrefabJson(Target, Files, Lamp(), Whole));
        core::Json Saved = test::ValueOf(world::MakePrefabFileJson(Target, Files, Path, Whole));
        const auto ReadBack = test::ValueOf(world::ReadPrefabJson(Target, Files, Path, Saved));
        REQUIRE(ReadBack.Entities.size() == Edited.Entities.size());
        for (const world::PrefabEntity& Entity : Edited.Entities) {
            const world::PrefabEntity* const Same = Find(ReadBack, Entity.Name);
            REQUIRE(Same != nullptr);
            CHECK(Same->LocalUuid == Entity.LocalUuid);
            CHECK(Same->LocalParentUuid == Entity.LocalParentUuid);
        }
        return Saved;
    }

    [[nodiscard]] world::EntityId Spawn(const PrefabPath& Path, const core::Uuid& Root) {
        REQUIRE(world::SpawnPrefabNow(Target, world::PendingPrefabSpawn{.Prefab = Path, .RootUuid = Root}));
        return Target.FindEntityByUuid(Root);
    }

    [[nodiscard]] f64 BulbHeight(world::EntityId Root) const {
        for (const core::Uuid& Member : world::ListPrefabInstanceMembers(Target, Root)) {
            const world::EntityId Part = Target.FindEntityByUuid(Member);
            if (Target.Get<world::NameComponent>(Part).Name == "Bulb") {
                return Target.Get<world::TransformComponent>(Part).Position.Y;
            }
        }
        return -1.0;
    }

    [[nodiscard]] static const world::PrefabEntity* Find(const world::PrefabTemplate& Prefab, std::string_view Name) {
        for (const world::PrefabEntity& Entity : Prefab.Entities) {
            if (Entity.Name == Name) {
                return &Entity;
            }
        }
        return nullptr;
    }
};

[[nodiscard]] core::Json& EntryOf(core::Json& Whole, std::string_view Name) {
    core::Json* Found = nullptr;
    for (core::Json& Entry : Whole["Entities"].Elements()) {
        if (Entry.StringOr("Name") == Name) {
            Found = &Entry;
        }
    }
    INFO(Name);
    REQUIRE(Found != nullptr);
    return *Found;
}

}  // namespace

TEST_CASE("Prefab variant: everything it does not name comes from its base", "[world][prefab]") {
    LampContent Content;
    core::Json File = MakeVariantOf(Lamp(), R"([
        {"Name": "Bulb", "Components": {"Mesh": {"MeshAssetPath": "engine://primitives/box"}}},
        {"Name": "Post", "RemovedComponents": ["DepthOfField"], "Components": {"Tag": {"Tag": "red"}}},
        {"Name": "Hook", "Components": {"Transform": {}, "ChildOf": {"Parent": "Bulb"}}}
    ])");
    File["RemovedEntities"] = {"Plate"};
    Content.Write(RedLamp(), File);
    const world::PrefabTemplate Base = test::ValueOf(Content.Read(Lamp()));
    const world::PrefabTemplate Variant = test::ValueOf(Content.Read(RedLamp()));

    CHECK(Base.Bases.empty());
    CHECK(Variant.Bases == std::vector{Lamp()});
    CHECK(Variant.Path == RedLamp());
    REQUIRE(Variant.Entities.size() == 4u);
    CHECK(Variant.Entities.front().LocalUuid == Base.Entities.front().LocalUuid);
    CHECK_FALSE(Variant.Entities.front().Components.Contains("DepthOfField"));
    CHECK(Variant.Entities.front().Components.Contains("Camera"));
    CHECK(Variant.Entities.front().Components["Tag"]["Tag"] == "red");

    const world::PrefabEntity* const Bulb = LampContent::Find(Variant, "Bulb");
    REQUIRE(Bulb != nullptr);
    CHECK(Bulb->Components["Mesh"]["MeshAssetPath"] == "engine://primitives/box");
    CHECK(Bulb->Components["Mesh"]["CastShadows"] == false);
    CHECK(Bulb->Components["Transform"]["Position"][1] == 2.0);
    CHECK(LampContent::Find(Variant, "Glow") != nullptr);
    CHECK(LampContent::Find(Variant, "Plate") == nullptr);
    const world::PrefabEntity* const Hook = LampContent::Find(Variant, "Hook");
    REQUIRE(Hook != nullptr);
    CHECK(Hook->LocalParentUuid == Bulb->LocalUuid);

    Content.Write(DarkRedLamp(), MakeVariantOf(RedLamp(), R"([
        {"Name": "Glow", "Components": {"PointLight": {"IntensityLm": 5.0}}}
    ])"));
    const world::PrefabTemplate Second = test::ValueOf(Content.Read(DarkRedLamp()));
    CHECK(Second.Bases == std::vector{RedLamp(), Lamp()});
    CHECK(Second.Entities.size() == 4u);
    CHECK(test::ValueOf(LampContent::Find(Second, "Glow")->Components["PointLight"]["IntensityLm"].AsF64()) == 5.0);
    CHECK(Second.ContentHash != Variant.ContentHash);
}

TEST_CASE("Prefab variant: what does not fit its base is refused with the reason", "[world][prefab]") {
    const LampContent Content;
    const auto RefusalOf = [&](std::string_view Entities) {
        return Content.Refusal(MakeVariantOf(Lamp(), Entities));
    };
    CHECK_THAT(
        RefusalOf(R"([{"Name": "Blub", "Components": {"Transform": {}}}])"),
        ContainsSubstring("'Blub' matches no single entity") && ContainsSubstring("'Bulb'")
    );
    CHECK_THAT(
        RefusalOf(R"([{"Name": "Bulb", "RemovedComponents": ["PointLight"]}])"),
        ContainsSubstring("PointLight, which the base prefab's entity does not have")
    );
    CHECK_THAT(RefusalOf(R"([{"Name": "Bulb"}, {"Name": "Bulb"}])"), ContainsSubstring("two entries change"));
    CHECK_THAT(RefusalOf(R"([{"Components": {}}])"), ContainsSubstring("is missing: an entry names the entity"));
    CHECK_THAT(
        RefusalOf(R"([{"Name": "Bulb", "Components": {"Mesh": {"CastShadow": true}}}])"),
        ContainsSubstring("unknown field 'CastShadow'")
    );

    const auto RefusalOfRemoving = [&](const char* Name) {
        core::Json File = world::MakeEmptyPrefabVariant(Lamp());
        File["RemovedEntities"] = {Name};
        return Content.Refusal(File);
    };
    CHECK_THAT(RefusalOfRemoving("Blub"), ContainsSubstring("no single entity of the base prefab"));
    CHECK_THAT(RefusalOfRemoving("Post"), ContainsSubstring("the root of the base prefab"));
    CHECK_THAT(RefusalOfRemoving("Bulb"), ContainsSubstring("DepthOfField.FocusTarget"));

    CHECK_THAT(
        Content.Refusal(world::MakeEmptyPrefabVariant(PrefabPath("game://prefabs/none.prefab.json"))),
        ContainsSubstring("BasePrefab 'game://prefabs/none.prefab.json'")
    );
    CHECK_THAT(Content.Refusal(world::MakeEmptyPrefabVariant(RedLamp())), ContainsSubstring("leads back"));
    Content.Write(DarkRedLamp(), world::MakeEmptyPrefabVariant(RedLamp()));
    CHECK_THAT(Content.Refusal(world::MakeEmptyPrefabVariant(DarkRedLamp())), ContainsSubstring("leads back"));
    core::Json NotAVariant = MakeLamp();
    NotAVariant["RemovedEntities"] = {"Plate"};
    CHECK_THAT(Content.Refusal(NotAVariant), ContainsSubstring("RemovedEntities"));
}

TEST_CASE("Prefab variant: a save writes only what differs from the base", "[world][prefab]") {
    LampContent Content;
    Content.Write(RedLamp(), world::MakeEmptyPrefabVariant(Lamp()));

    SECTION("nothing changed") {
        CHECK(Content.SaveEdited(RedLamp(), [](core::Json&) {}) == world::MakeEmptyPrefabVariant(Lamp()));
    }
    SECTION("a field set to its default is kept when the base has another value") {
        const core::Json Saved = Content.SaveEdited(RedLamp(), [](core::Json& Whole) {
            EntryOf(Whole, "Bulb")["Components"]["Mesh"]["CastShadows"] = true;
            EntryOf(Whole, "Plate")["Components"]["Transform"]["Scale"] = {1.0, 1.0, 1.0};
        });
        CHECK(Saved["Entities"] == Parse(R"([{"Name": "Bulb", "Components": {"Mesh": {"CastShadows": true}}}])"));
    }
    SECTION("parts and components come and go") {
        const core::Json Saved = Content.SaveEdited(RedLamp(), [](core::Json& Whole) {
            core::Json& Entities = Whole["Entities"];
            const std::string PostUuid = EntryOf(Whole, "Post").StringOr("Uuid");
            EntryOf(Whole, "Post")["Components"].Erase("DepthOfField");
            core::Json Kept = core::Json::MakeArray();
            for (const core::Json& Entry : Entities.Elements()) {
                const std::string Name = Entry.StringOr("Name");
                if (Name != "Bulb" && Name != "Glow") {
                    Kept.PushBack(Entry);
                }
            }
            Kept.PushBack(
                {{"Uuid", core::Uuid::FromName("Hook").ToString()},
                 {"Name", "Hook"},
                 {"Components", {{"ChildOf", {{"Parent", PostUuid}}}, {"Transform", core::Json::MakeObject()}}}}
            );
            Entities = std::move(Kept);
        });
        CHECK(Saved["RemovedEntities"] == core::Json::MakeArray({"Bulb"}));
        CHECK(Saved["Entities"] == Parse(R"([
            {"Name": "Post", "RemovedComponents": ["DepthOfField"]},
            {"Name": "Hook", "Components": {"ChildOf": {"Parent": "Post"}, "Transform": {}}}
        ])"));
    }
    SECTION("a renamed part keeps its uuid, and links use the new name") {
        const core::Json Saved = Content.SaveEdited(RedLamp(), [](core::Json& Whole) {
            const std::string BulbUuid = EntryOf(Whole, "Bulb").StringOr("Uuid");
            EntryOf(Whole, "Bulb")["Name"] = "RedBulb";
            EntryOf(Whole, "Plate")["Components"]["ChildOf"]["Parent"] = BulbUuid;
        });
        CHECK(
            Saved["Entities"] ==
            core::Json::MakeArray({
                {{"Uuid", core::Uuid::FromName("Bulb").ToString()}, {"Name", "RedBulb"}},
                Parse(R"({"Name": "Plate", "Components": {"ChildOf": {"Parent": "RedBulb"}}})"),
            })
        );
    }
    SECTION("a prefab of its own is written whole") {
        CHECK(Content.SaveEdited(Lamp(), [](core::Json&) {}) == MakeLamp());
    }
}

TEST_CASE("Prefab variant: a change of the base reaches live instances of its variants", "[world][prefab]") {
    LampContent Content;
    Content.Write(RedLamp(), MakeVariantOf(Lamp(), R"([
        {"Name": "Bulb", "Components": {"Mesh": {"MeshAssetPath": "engine://primitives/box"}}}
    ])"));
    Content.Write(DarkRedLamp(), MakeVariantOf(RedLamp(), R"([
        {"Name": "Bulb", "Components": {"Transform": {"Position": [0.0, 7.0, 0.0]}}}
    ])"));
    const world::EntityId Plain = Content.Spawn(Lamp(), core::Uuid::FromName("plain"));
    const world::EntityId Red = Content.Spawn(RedLamp(), core::Uuid::FromName("red"));
    const world::EntityId DarkRed = Content.Spawn(DarkRedLamp(), core::Uuid::FromName("dark red"));
    world::PrefabLibrary& Library = Content.Target.GetPrefabs();
    CHECK(Library.Contains(Lamp().GetPath()));

    core::Json Taller = MakeLamp();
    EntryOf(Taller, "Bulb")["Components"]["Transform"]["Position"] = {0.0, 3.0, 0.0};
    Content.Write(Lamp(), Taller);
    REQUIRE(Library.Reload(Content.Target, Lamp(), Taller));
    CHECK(Content.BulbHeight(Plain) == Approx(3.0));
    CHECK(Content.BulbHeight(Red) == Approx(3.0));
    CHECK(Content.BulbHeight(DarkRed) == Approx(7.0));

    core::Json WithoutBulb = MakeLamp();
    WithoutBulb["Entities"][0]["Components"].Erase("DepthOfField");
    WithoutBulb["Entities"].EraseElement(2);
    WithoutBulb["Entities"].EraseElement(1);
    CHECK_THAT(
        test::FailureMessage(world::CheckPrefabVariants(Content.Target, Content.Files, Lamp(), WithoutBulb)),
        ContainsSubstring("would break the variant 'game://prefabs/dark_red_lamp.prefab.json'")
    );
    CHECK(world::CheckPrefabVariants(Content.Target, Content.Files, Lamp(), MakeLamp()));
    Content.Write(Lamp(), WithoutBulb);
    CHECK_FALSE(Library.Reload(Content.Target, Lamp(), WithoutBulb));
    CHECK(Content.BulbHeight(Plain) == Approx(3.0));
    CHECK(Content.BulbHeight(Red) == Approx(3.0));
}

TEST_CASE("Prefab variant: a base refuses what a placed instance of its variant cannot hold", "[world][prefab]") {
    LampContent Content;
    Content.Write(RedLamp(), MakeVariantOf(Lamp(), "[]"));
    const world::EntityId Table = Content.Target.Spawn("Table");
    Content.Target.AddOrReplace<world::TransformComponent>(Table);
    const world::EntityId Red = Content.Spawn(RedLamp(), core::Uuid::FromName("red"));
    Content.Target.AddOrReplace<world::ChildOfComponent>(
        Red,
        world::ChildOfComponent{.Parent = world::EntityRef{.Id = Content.Target.GetUuid(Table)}}
    );

    core::Json Heavy = MakeLamp();
    EntryOf(Heavy, "Post")["Components"]["Collider"] = core::Json::MakeObject();
    EntryOf(Heavy, "Post")["Components"]["RigidBody"] = core::Json::MakeObject();
    CHECK_THAT(
        test::FailureMessage(world::CheckPrefabVariants(Content.Target, Content.Files, Lamp(), Heavy)),
        ContainsSubstring("Collider only works on an entity without a parent")
    );
    Content.Write(Lamp(), Heavy);
    CHECK_FALSE(Content.Target.GetPrefabs().Reload(Content.Target, Lamp(), Heavy));
    CHECK(Content.BulbHeight(Red) == Approx(2.0));
}

TEST_CASE("Prefab variant: a library that read only the variant follows its base", "[world][prefab]") {
    LampContent Content;
    Content.Write(RedLamp(), world::MakeEmptyPrefabVariant(Lamp()));
    world::PrefabLibrary& Library = Content.Target.GetPrefabs();
    REQUIRE(Library.GetOrLoad(Content.Target, RedLamp()));
    CHECK(Library.TakeNewlyReadPaths() == std::vector{RedLamp().GetPath(), Lamp().GetPath()});
    CHECK(Library.Contains(Lamp().GetPath()));
    CHECK_FALSE(Library.Contains(DarkRedLamp().GetPath()));
}
