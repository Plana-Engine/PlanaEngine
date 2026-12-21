#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>

#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/AssetImport.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Json.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/World.h"

namespace {

using plana::agent::AssetImportKind;

struct ImportFixture {
    plana::test::ScopedConsoleSilence ConsoleSilence;
    plana::test::ScopedTemporaryDirectory GameRoot{"plana_asset_import_game"};
    plana::test::ScopedTemporaryDirectory Sources{"plana_asset_import_sources"};
    plana::runtime::Runtime Engine;

    ImportFixture() {
        plana::runtime::RuntimeConfig Config = plana::test::MakeHeadlessConfig("plana-asset-import");
        Config.GameContentRootDirectory = GameRoot.Path.string();
        REQUIRE(Engine.Initialize(Config));
        Engine.ClearWorldScene("asset_import");
    }
    ~ImportFixture() {
        Engine.Shutdown();
    }
    ImportFixture(const ImportFixture&) = delete;
    ImportFixture& operator=(const ImportFixture&) = delete;

    [[nodiscard]] std::filesystem::path Copy(const std::filesystem::path& ContentFile, const std::string& As) const {
        const std::filesystem::path Target = Sources.Path / As;
        std::filesystem::create_directories(Target.parent_path());
        std::filesystem::copy_file(plana::test::GetContentDirectory() / ContentFile, Target);
        return Target;
    }
    [[nodiscard]] std::filesystem::path Write(const std::string& Name, const std::string& Text) const {
        const std::filesystem::path Target = Sources.Path / Name;
        std::ofstream(Target) << Text;
        return Target;
    }
};

[[nodiscard]] plana::core::Result<plana::core::Json> Import(
    plana::agent::EditorCommandRegistry& Commands,
    const std::filesystem::path& Source,
    const std::string& Target = {}
) {
    plana::core::Json Params{{"source_path", Source.string()}};
    if (!Target.empty()) {
        Params["target"] = Target;
    }
    return Commands.Invoke("asset_import", Params, plana::agent::EditSource::Human());
}

}  // namespace

TEST_CASE("asset import kinds, refusals and default targets", "[agent]") {
    using namespace plana::agent;
    CHECK(FindAssetImportKind(".GLB") == AssetImportKind::Model);
    CHECK(FindAssetImportKind(".vrm") == AssetImportKind::Model);
    CHECK(FindAssetImportKind(".Jpeg") == AssetImportKind::Image);
    CHECK(FindAssetImportKind(".flac") == AssetImportKind::Sound);
    CHECK_FALSE(FindAssetImportKind(".fbx").has_value());
    CHECK_FALSE(FindAssetImportKind(".ogg").has_value());
    CHECK_FALSE(FindAssetImportKind("").has_value());
    CHECK(ExplainRefusedImport(".fbx").find(".glb") != std::string::npos);
    CHECK(ExplainRefusedImport(".ogg").find("WAV") != std::string::npos);
    CHECK(MakeDefaultImportTarget("/home/me/My Rock (v2).GLB", AssetImportKind::Model) == "game://models/my_rock_v2");
    CHECK(MakeDefaultImportTarget("C:/art/Grass.png", AssetImportKind::Image) == "game://materials/grass");
    CHECK(MakeDefaultImportTarget("/tmp/__.wav", AssetImportKind::Sound) == "game://audio/imported");
}

TEST_CASE("asset_import refuses what it cannot take", "[agent]") {
    ImportFixture Fixture;
    plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
    const std::filesystem::path Blip = Fixture.Copy("audio/blip.wav", "Blip Sound.wav");

    SECTION("unsupported files, bad targets and relative sources are refused without writing") {
        const std::filesystem::path Ogg = Fixture.Write("music.ogg", "OggS");
        const std::filesystem::path Fbx = Fixture.Write("tree.fbx", "Kaydara");
        CHECK(Import(Commands, Ogg).error().Message.find("WAV") != std::string::npos);
        CHECK(Import(Commands, Fbx).error().Message.find(".glb") != std::string::npos);
        for (const std::string Target : {
                 "engine://audio/blip",
                 "game://models/blip",
                 "game://audio/",
                 "game://audio/Blip",
                 "game://audio//blip",
                 "game://audio/../blip",
                 "game://local/blip",
             }) {
            INFO(Target);
            const auto Refused = Import(Commands, Blip, Target);
            REQUIRE_FALSE(Refused);
            CHECK(Refused.error().Message.find("target") != std::string::npos);
        }
        CHECK_FALSE(Import(Commands, "relative.wav"));
        CHECK_FALSE(std::filesystem::exists(Fixture.GameRoot.Path / "models"));
        CHECK_FALSE(std::filesystem::exists(Fixture.GameRoot.Path / "local"));
    }
}

TEST_CASE("asset_import refuses when no game content is open", "[agent]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const plana::test::ScopedTemporaryDirectory Sources("plana_asset_import_no_game");
    plana::runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(plana::test::MakeHeadlessConfig("plana-asset-import-no-game")));
    plana::agent::EditorCommandRegistry Commands(Engine);
    const std::filesystem::path Blip = Sources.Path / "blip.wav";
    std::filesystem::copy_file(plana::test::GetContentDirectory() / "audio" / "blip.wav", Blip);
    const auto Refused = Import(Commands, Blip);
    REQUIRE_FALSE(Refused);
    CHECK(Refused.error().Message.find("game") != std::string::npos);
    Engine.Shutdown();
}

#if defined(PLANA_HAS_COOKER)
TEST_CASE("asset_import cooks a sound under the path its cue names", "[agent][cooker]") {
    ImportFixture Fixture;
    plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
    const std::filesystem::path Blip = Fixture.Copy("audio/blip.wav", "Blip Sound.wav");

    const plana::core::Result<plana::core::Json> Imported = Import(Commands, Blip);
    REQUIRE(Imported);
    CHECK((*Imported)["asset"] == "game://audio/blip_sound.wav");
    CHECK(std::filesystem::is_regular_file(Fixture.GameRoot.Path / "audio" / "blip_sound.wav"));
    CHECK(Imported->Contains("cooked"));
    CHECK(Fixture.Engine.GetAssetManager().ResolveCookedPath("game://audio/blip_sound.wav").ends_with(".passet"));

    SECTION("an existing target is refused and left alone") {
        const auto Again = Import(Commands, Blip);
        REQUIRE_FALSE(Again);
        CHECK(Again.error().Message.find("already exists") != std::string::npos);
    }
}

TEST_CASE("asset_import cooks a .gltf with its buffer and makes a prefab that spawns it", "[agent][cooker]") {
    ImportFixture Fixture;
    plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
    const std::filesystem::path Gltf = Fixture.Copy("models/editor_camera/editor_camera.gltf", "cam/Camera.gltf");
    (void)Fixture.Copy("models/editor_camera/editor_camera.bin", "cam/editor_camera.bin");

    const plana::core::Result<plana::core::Json> Imported = Import(Commands, Gltf, "game://models/props/camera");
    REQUIRE(Imported);
    CHECK((*Imported)["asset"] == "game://models/props/camera/camera");
    CHECK((*Imported)["prefab"] == "game://prefabs/camera.prefab.json");
    CHECK(plana::test::ValueOf((*Imported)["cooked"]["meshes_cooked"].AsU64()) >= 1u);
    CHECK(plana::test::ValueOf((*Imported)["cooked"]["skeletons_cooked"].AsU64()) == 0u);
    const std::filesystem::path Folder = Fixture.GameRoot.Path / "models" / "props" / "camera";
    CHECK(std::filesystem::is_regular_file(Folder / "camera.gltf"));
    CHECK(std::filesystem::is_regular_file(Folder / "editor_camera.bin"));
    CHECK(std::filesystem::is_regular_file(Fixture.GameRoot.Path / "cooked" / "asset_manifest.json"));

    // The game had no cooked manifest when the runtime started; the import read the new one.
    CHECK(Fixture.Engine.GetAssetManager().ResolveCookedPath("game://models/props/camera/camera").ends_with(".passet"));

    const plana::core::Result<plana::core::Json> Spawned = Commands.Invoke(
        "prefab_spawn",
        {{"prefab", "game://prefabs/camera.prefab.json"}, {"position", {0.0, 0.0, 0.0}}},
        plana::agent::EditSource::Human()
    );
    REQUIRE(Spawned);
    plana::world::World& WorldRef = Fixture.Engine.GetWorld();
    plana::core::Uuid Root{};
    const std::string* const RootText = (*Spawned)["uuid"].AsString();
    REQUIRE(RootText != nullptr);
    REQUIRE(plana::core::Uuid::TryParse(*RootText, Root));
    const auto* const Mesh = WorldRef.TryGet<plana::world::MeshComponent>(WorldRef.FindEntityByUuid(Root));
    REQUIRE(Mesh != nullptr);
    CHECK(Mesh->MeshAssetPath.GetPath() == "game://models/props/camera/camera");
}

TEST_CASE(
    "asset_import cooks an image and a skinned model, and leaves nothing behind when the cook fails",
    "[agent][cooker]"
) {
    ImportFixture Fixture;
    plana::agent::EditorCommandRegistry Commands(Fixture.Engine);

    const auto Image = Import(Commands, Fixture.Copy("particles/textures/leaf.png", "Leaf.png"), "game://ui/leaf");
    REQUIRE(Image);
    CHECK((*Image)["asset"] == "game://ui/leaf");
    CHECK_FALSE(Image->Contains("prefab"));
    CHECK(std::filesystem::is_regular_file(Fixture.GameRoot.Path / "ui" / "leaf.png"));

    const auto Mannequin = Import(Commands, Fixture.Copy("models/ual_mannequin/ual_mannequin.glb", "dummy.glb"));
    REQUIRE(Mannequin);
    CHECK(plana::test::ValueOf((*Mannequin)["cooked"]["skeletons_cooked"].AsU64()) >= 1u);
    plana::world::World& WorldRef = Fixture.Engine.GetWorld();
    const auto Template =
        WorldRef.GetPrefabs().Get(WorldRef, plana::core::PrefabPath("game://prefabs/dummy.prefab.json"));
    REQUIRE(Template);
    const plana::core::Json& Components = (*Template)->Entities.front().Components;
    CHECK(Components["SkinnedMesh"]["skeleton_asset_path"] == "game://models/dummy/skeleton");
    CHECK(Components.Contains("Animator"));

    const auto Broken = Import(Commands, Fixture.Write("broken.glb", "not a glb"));
    REQUIRE_FALSE(Broken);
    CHECK(Broken.error().Message.find("plana_cooker") != std::string::npos);
    CHECK_FALSE(std::filesystem::exists(Fixture.GameRoot.Path / "models" / "broken.glb"));
    CHECK_FALSE(std::filesystem::exists(Fixture.GameRoot.Path / "prefabs" / "broken.prefab.json"));

    const std::filesystem::path Escaping = Fixture.Write(
        "escape.gltf",
        R"({"asset":{"version":"2.0"},"buffers":[{"uri":"../secret.bin","byteLength":4}]})"
    );
    CHECK(Import(Commands, Escaping).error().Message.find(".glb") != std::string::npos);
    CHECK_FALSE(std::filesystem::exists(Fixture.GameRoot.Path / "models" / "escape"));
}
#endif
