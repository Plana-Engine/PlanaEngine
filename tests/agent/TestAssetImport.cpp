#include <array>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <format>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include "TestConsoleSilence.h"
#include "TestJsonText.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/AssetImport.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/physics/PhysicsWorld.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Prefab.h"
#include "plana/world/World.h"

#if defined(PLANA_HAS_COOKER)
#include "TestFbxFile.h"
#include "plana/cooker/GltfCooker.h"
#endif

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
    return Commands.Invoke("asset_import", Params, plana::agent::EditSource::Person());
}

}  // namespace

TEST_CASE("asset import kinds, refusals and default targets", "[agent]") {
    using namespace plana::agent;
    CHECK(FindAssetImportKind(".GLB") == AssetImportKind::Model);
    CHECK(FindAssetImportKind(".vrm") == AssetImportKind::Model);
    CHECK(FindAssetImportKind(".FBX") == AssetImportKind::Model);
    CHECK(FindAssetImportKind(".Jpeg") == AssetImportKind::Image);
    CHECK(FindAssetImportKind(".flac") == AssetImportKind::Sound);
    CHECK(FindAssetImportKind(".hdr") == AssetImportKind::Image);
    CHECK(FindAssetImportKind(".mp4") == AssetImportKind::Video);
    CHECK(MakeDefaultImportTarget("/a/Noon.hdr", AssetImportKind::Image) == "game://skies/noon");
    CHECK(MakeDefaultImportTarget("/a/Lamp.ies", AssetImportKind::Image) == "game://lights/lamp");
    CHECK(MakeDefaultImportTarget("/a/Intro.mp4", AssetImportKind::Video) == "game://videos/intro");
    CHECK_FALSE(FindAssetImportKind(".blend").has_value());
    CHECK_FALSE(FindAssetImportKind(".ogg").has_value());
    CHECK_FALSE(FindAssetImportKind("").has_value());
    CHECK(ExplainRefusedImport(".blend").find(".glb") != std::string::npos);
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
        const std::filesystem::path Blend = Fixture.Write("tree.blend", "Kaydara");
        CHECK(Import(Commands, Ogg).error().Message.find("WAV") != std::string::npos);
        CHECK(Import(Commands, Blend).error().Message.find(".glb") != std::string::npos);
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
    CHECK(
        plana::test::ValueOf(Fixture.Engine.GetAssetManager().FindCookedPath("game://audio/blip_sound.wav"))
            .ends_with(".passet")
    );

    SECTION("an existing target is refused and left alone") {
        const auto Again = Import(Commands, Blip);
        REQUIRE_FALSE(Again);
        CHECK(Again.error().Message.find("already exists") != std::string::npos);
    }
}

TEST_CASE("asset_import with replace takes a changed file and keeps the prefab a person changed", "[agent][cooker]") {
    ImportFixture Fixture;
    plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
    const std::filesystem::path Model = Fixture.Copy("models/ual_mannequin/ual_mannequin.glb", "dummy.glb");
    REQUIRE(Import(Commands, Model));
    const std::filesystem::path Prefab = Fixture.GameRoot.Path / "prefabs" / "dummy.prefab.json";
    const std::string Changed = R"({"schema_version": 5, "scene_name": "dummy", "entities": [{"name": "mine"}]})";
    std::ofstream(Prefab) << Changed;
    const std::filesystem::path Copied = Fixture.GameRoot.Path / "models" / "dummy.glb";
    std::filesystem::resize_file(Copied, 10);

    CHECK_FALSE(Import(Commands, Model));
    CHECK(std::filesystem::file_size(Copied) == 10u);
    const plana::core::Json Params{{"source_path", Model.string()}, {"replace", true}};
    REQUIRE(Commands.Invoke("asset_import", Params, plana::agent::EditSource::Person()));
    CHECK(std::filesystem::file_size(Copied) == std::filesystem::file_size(Model));
    CHECK(plana::test::ReadJsonFile(Prefab) == plana::test::ValueOf(plana::core::Json::Parse(Changed)));
}

TEST_CASE("A file already in the game is cooked where it is and a model gets its prefab", "[agent][cooker]") {
    ImportFixture Fixture;
    plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
    const std::filesystem::path Folder = Fixture.GameRoot.Path / "models" / "people";
    std::filesystem::create_directories(Folder);
    std::filesystem::copy_file(
        plana::test::GetContentDirectory() / "models/ual_mannequin/ual_mannequin.glb",
        Folder / "dummy.glb"
    );
    const auto Imported = Import(Commands, Folder / "dummy.glb");
    REQUIRE(Imported);
    CHECK((*Imported)["asset"] == "game://models/people/dummy.glb");
    CHECK((*Imported)["files"].Size() == 0u);
    CHECK((*Imported)["prefab"] == "game://prefabs/people/dummy.prefab.json");
    CHECK_FALSE(std::filesystem::exists(Fixture.GameRoot.Path / "models" / "dummy.glb"));
}

TEST_CASE("Dropping a running import takes its files back", "[agent][cooker]") {
    ImportFixture Fixture;
    {
        const auto Started = plana::agent::AssetImport::Start(
            Fixture.Engine,
            {.SourcePath = Fixture.Copy("models/ual_mannequin/ual_mannequin.glb", "dummy.glb").string()}
        );
        REQUIRE(Started);
        CHECK(std::filesystem::exists(Fixture.GameRoot.Path / "models" / "dummy.glb"));
    }
    CHECK_FALSE(std::filesystem::exists(Fixture.GameRoot.Path / "models" / "dummy.glb"));
    CHECK_FALSE(std::filesystem::exists(Fixture.GameRoot.Path / "cooked" / "asset_manifest.json"));
}

TEST_CASE("asset_import names every file a .gltf misses at once", "[agent]") {
    ImportFixture Fixture;
    plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
    const std::filesystem::path Gltf = Fixture.Write(
        "door.gltf",
        R"({"asset":{"version":"2.0"},"buffers":[{"uri":"door.bin","byteLength":4}],"images":[{"uri":"wood.png"}]})"
    );
    const std::string Message = Import(Commands, Gltf).error().Message;
    CHECK(Message.contains("door.bin"));
    CHECK(Message.contains("wood.png"));
}

TEST_CASE("asset_import takes an image beside a material of the same name", "[agent][cooker]") {
    ImportFixture Fixture;
    plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
    std::filesystem::create_directories(Fixture.GameRoot.Path / "materials");
    std::ofstream(Fixture.GameRoot.Path / "materials" / "rock.material.json") << "{}";

    const auto Imported = Import(Commands, Fixture.Copy("particles/textures/leaf.png", "rock.png"));
    REQUIRE(Imported);
    CHECK((*Imported)["asset"] == "game://materials/rock.png");
    CHECK(std::filesystem::exists(Fixture.GameRoot.Path / "materials" / "rock.material.json"));
}

TEST_CASE("asset_import passes on what the cooker left out", "[agent][cooker]") {
    ImportFixture Fixture;
    plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
    // One textured triangle whose texture is tiled with KHR_texture_transform, which the cooker does not apply.
    const std::filesystem::path Gltf = Fixture.Write("tiled.gltf", R"({
        "asset": {"version": "2.0"}, "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0}],
        "extensionsUsed": ["KHR_texture_transform"],
        "meshes": [{"primitives": [{"attributes": {"POSITION": 0}, "indices": 1, "material": 0}]}],
        "materials": [{"name": "Tiled", "pbrMetallicRoughness": {"baseColorTexture": {"index": 0,
            "extensions": {"KHR_texture_transform": {"scale": [4, 4]}}}}}],
        "textures": [{"source": 0}],
        "images": [{"uri": "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mNk+M9QDwADhgGAWjR9awAAAABJRU5ErkJggg=="}],
        "buffers": [{"byteLength": 42,
            "uri": "data:application/octet-stream;base64,AAAAAAAAAAAAAAAAAACAPwAAAAAAAAAAAAAAAAAAgD8AAAAAAAABAAIA"}],
        "bufferViews": [{"buffer": 0, "byteOffset": 0, "byteLength": 36}, {"buffer": 0, "byteOffset": 36, "byteLength": 6}],
        "accessors": [
            {"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3", "min": [0, 0, 0], "max": [1, 1, 0]},
            {"bufferView": 1, "componentType": 5123, "count": 3, "type": "SCALAR"}]})");

    const plana::core::Result<plana::core::Json> Imported = Import(Commands, Gltf);
    REQUIRE(Imported);
    REQUIRE(plana::test::ValueOf((*Imported)["cooked"]["meshes_cooked"].AsU64()) == 1u);
    const plana::core::Json& Warnings = std::as_const(*Imported)["cooked"]["warnings"];
    REQUIRE(Warnings.Size() == 1u);
    CHECK(Warnings[0].AsString()->contains("KHR_texture_transform"));
}

TEST_CASE("An import that fails after cooking leaves the cooked manifest as it was", "[agent][cooker]") {
    ImportFixture Fixture;
    plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
    const std::filesystem::path Manifest = Fixture.GameRoot.Path / "cooked" / "asset_manifest.json";
    const std::filesystem::path Gltf = Fixture.Copy("editor/models/editor_camera/editor_camera.gltf", "camera.gltf");
    REQUIRE(
        std::filesystem::exists(Fixture.Copy("editor/models/editor_camera/editor_camera.bin", "editor_camera.bin"))
    );
    std::ofstream(Fixture.GameRoot.Path / "prefabs") << "a file where the prefab folder goes";

    SECTION("no manifest before, none after") {
        REQUIRE_FALSE(Import(Commands, Gltf));
        CHECK_FALSE(std::filesystem::exists(Manifest));
    }
    SECTION("the entries of earlier imports stay, alone") {
        REQUIRE(Import(Commands, Fixture.Copy("audio/blip.wav", "blip.wav")));
        const plana::core::Json Before = plana::test::ReadJsonFile(Manifest);
        REQUIRE_FALSE(Import(Commands, Gltf));
        CHECK(plana::test::ReadJsonFile(Manifest) == Before);
    }
    CHECK_FALSE(std::filesystem::exists(Fixture.GameRoot.Path / "models" / "camera" / "camera.gltf"));
}

TEST_CASE("asset_import cooks a .gltf with its buffer and makes a prefab that spawns it", "[agent][cooker]") {
    ImportFixture Fixture;
    plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
    const std::filesystem::path Gltf =
        Fixture.Copy("editor/models/editor_camera/editor_camera.gltf", "cam/Camera.gltf");
    REQUIRE(
        std::filesystem::exists(Fixture.Copy("editor/models/editor_camera/editor_camera.bin", "cam/editor_camera.bin"))
    );

    const plana::core::Result<plana::core::Json> Imported = Import(Commands, Gltf, "game://models/props/camera");
    REQUIRE(Imported);
    CHECK((*Imported)["asset"] == "game://models/props/camera/camera.gltf");
    CHECK((*Imported)["prefab"] == "game://prefabs/props/camera.prefab.json");
    CHECK(plana::test::ValueOf((*Imported)["cooked"]["meshes_cooked"].AsU64()) >= 1u);
    CHECK(plana::test::ValueOf((*Imported)["cooked"]["skeletons_cooked"].AsU64()) == 0u);
    const std::filesystem::path Folder = Fixture.GameRoot.Path / "models" / "props" / "camera";
    CHECK(std::filesystem::is_regular_file(Folder / "camera.gltf"));
    CHECK(std::filesystem::is_regular_file(Folder / "editor_camera.bin"));
    CHECK(std::filesystem::is_regular_file(Fixture.GameRoot.Path / "cooked" / "asset_manifest.json"));

    // The game had no cooked manifest when the runtime started; the import read the new one.
    CHECK(
        plana::test::ValueOf(Fixture.Engine.GetAssetManager().FindCookedPath("game://models/props/camera/camera.gltf"))
            .ends_with(".passet")
    );

    const plana::core::Result<plana::core::Json> Spawned = Commands.Invoke(
        "prefab_spawn",
        {{"prefab", "game://prefabs/props/camera.prefab.json"}, {"position", {0.0, 0.0, 0.0}}},
        plana::agent::EditSource::Person()
    );
    REQUIRE(Spawned);
    plana::world::World& WorldRef = Fixture.Engine.GetWorld();
    const std::string* const RootText = (*Spawned)["uuid"].AsString();
    REQUIRE(RootText != nullptr);
    const plana::core::Uuid Root = plana::test::ValueOf(plana::core::Uuid::Parse(*RootText));
    const auto* const Mesh = WorldRef.TryGet<plana::world::MeshComponent>(WorldRef.FindEntityByUuid(Root));
    REQUIRE(Mesh != nullptr);
    CHECK(Mesh->MeshAssetPath.GetPath() == "game://models/props/camera/camera.gltf");
    REQUIRE(Fixture.Engine.StepFrames(2) == 2);
    const plana::physics::RaycastHit Hit = Fixture.Engine.GetPhysicsWorld().RaycastClosest(
        {.Origin = {0.0, 10.0, 0.0}, .Direction = -plana::core::Axis::Up, .MaxDistance = 20.0}
    );
    CHECK(Hit.Hit);
}

TEST_CASE(
    "asset_import cooks an image and a skinned model, and leaves nothing behind when the cook fails",
    "[agent][cooker]"
) {
    ImportFixture Fixture;
    plana::agent::EditorCommandRegistry Commands(Fixture.Engine);

    const auto Image = Import(Commands, Fixture.Copy("particles/textures/leaf.png", "Leaf.png"), "game://ui/leaf");
    REQUIRE(Image);
    CHECK((*Image)["asset"] == "game://ui/leaf.png");
    CHECK_FALSE(Image->Contains("prefab"));
    CHECK(std::filesystem::is_regular_file(Fixture.GameRoot.Path / "ui" / "leaf.png"));

    const auto Mannequin = Import(Commands, Fixture.Copy("models/ual_mannequin/ual_mannequin.glb", "dummy.glb"));
    REQUIRE(Mannequin);
    CHECK(plana::test::ValueOf((*Mannequin)["cooked"]["skeletons_cooked"].AsU64()) >= 1u);
    plana::world::World& WorldRef = Fixture.Engine.GetWorld();
    const auto Template =
        WorldRef.GetPrefabs().GetOrLoad(WorldRef, plana::core::PrefabPath("game://prefabs/dummy.prefab.json"));
    REQUIRE(Template);
    const plana::core::Json& Components = (*Template)->Entities.front().Components;
    CHECK(Components["SkinnedMesh"]["skeleton_asset_path"] == "game://models/dummy.glb/skeleton");
    CHECK(Components.Contains("Animator"));
    CHECK((*Mannequin)["cooked"]["humanoids"][0]["missing_required_bones"].Size() == 0u);
    // The prefab names only the skeleton; the avatar cooked with it, not one guessed from joint names, comes with it.
    const plana::asset::HumanoidAvatarPtr Avatar =
        Fixture.Engine.GetAssetManager().FindOrLoadAvatar("game://models/dummy.glb/skeleton");
    REQUIRE(Avatar != nullptr);
    CHECK(Avatar->SkeletonLogicalPath == "game://models/dummy.glb/skeleton");
    CHECK(Avatar->TurnedToEngineForward);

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

TEST_CASE("humanoid_save corrects a character's bones for the next cook", "[agent][cooker]") {
    ImportFixture Fixture;
    plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
    const auto Run = [&](const char* Name, const plana::core::Json& Params) {
        return Commands.Invoke(Name, Params, plana::agent::EditSource::Person());
    };
    const auto Save = [&](const plana::core::Json& Bones) {
        return Run("humanoid_save", {{"model", "game://models/dummy.glb"}, {"bones", Bones}});
    };
    REQUIRE(Import(Commands, Fixture.Copy("models/ual_mannequin/ual_mannequin.glb", "dummy.glb")));

    const plana::core::Json Inspect{{"model", "game://models/dummy.glb"}, {"include_joints", true}};
    const plana::core::Json Found = plana::test::ValueOf(Run("humanoid_inspect", Inspect));
    CHECK(Found["bones"]["leftHand"] == "hand_l");
    CHECK(Found["bones"]["leftToes"] == "ball_l");
    CHECK(Found["missing_required_bones"].Size() == 0u);
    CHECK(Found["file"] == "game://models/dummy.glb.cook.json");
    CHECK(Found["set_in_file"].IsEmpty());
    CHECK(Found["joints"][0] == "root");

    CHECK(Save({{"tail", "ball_l"}}).error().Message.find("tail") != std::string::npos);
    CHECK(Save({{"leftToes", "NoSuchJoint"}}).error().Message.find("NoSuchJoint") != std::string::npos);
    CHECK(Save({{"leftToes", 3}}).error().Message.find("leftToes") != std::string::npos);
    CHECK(Save({{"leftToes", "ball_l"}, {"leftFoot", "ball_l"}}).error().Message.find("both") != std::string::npos);
    const std::filesystem::path Sidecar = Fixture.GameRoot.Path / "models" / "dummy.glb.cook.json";
    CHECK_FALSE(std::filesystem::exists(Sidecar));

    std::ofstream(Sidecar) << R"({"outline_normals": true})";
    REQUIRE(Save({{"leftToes", "ball_leaf_l"}, {"rightToes", ""}, {"rightFoot", "ball_leaf_r"}}));
    const plana::core::Json Saved = plana::test::ValueOf(Save({{"rightFoot", nullptr}}));
    CHECK(Saved["set_in_file"] == plana::core::Json{{"leftToes", "ball_leaf_l"}, {"rightToes", ""}});
    CHECK(
        plana::test::ValueOf(
            Fixture.Engine.GetVfs().ReadJson("game://models/dummy.glb.cook.json")
        )["outline_normals"] == true
    );

    REQUIRE(
        plana::cooker::CookGltfFile(
            (Fixture.GameRoot.Path / "models" / "dummy.glb").string(),
            (Fixture.GameRoot.Path / "cooked").string(),
            {.LogicalPrefix = "game://models/dummy.glb"}
        )
    );
    REQUIRE(Fixture.Engine.GetAssetManager().ReloadManifest("game://cooked/asset_manifest.json"));
    const plana::core::Json Cooked = plana::test::ValueOf(Run("humanoid_inspect", Inspect));
    CHECK(Cooked["bones"]["leftToes"] == "ball_leaf_l");
    CHECK_FALSE(Cooked["bones"].Contains("rightToes"));
    CHECK(Cooked["bones"]["rightFoot"] == "foot_r");

    REQUIRE(Save({{"leftToes", nullptr}, {"rightToes", nullptr}}));
    CHECK_FALSE(
        plana::test::ValueOf(Fixture.Engine.GetVfs().ReadJson("game://models/dummy.glb.cook.json"))
            .Contains("humanoid_bones")
    );
}

TEST_CASE("asset_import takes an .fbx with the image it names", "[agent][cooker]") {
    ImportFixture Fixture;
    plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
    const std::filesystem::path Fbx = Fixture.Write("Walk.fbx", std::string(plana::test::CharacterFbx));
    REQUIRE(std::filesystem::exists(Fixture.Copy("particles/textures/leaf.png", "cloth.png")));

    const auto Imported = Import(Commands, Fbx);
    INFO((Imported ? std::string() : Imported.error().Message));
    REQUIRE(Imported);
    CHECK((*Imported)["asset"] == "game://models/walk/walk.fbx");
    CHECK((*Imported)["prefab"] == "game://prefabs/walk.prefab.json");
    CHECK(plana::test::ValueOf((*Imported)["cooked"]["textures_cooked"].AsU64()) == 1u);
    const std::filesystem::path Folder = Fixture.GameRoot.Path / "models" / "walk";
    CHECK(std::filesystem::is_regular_file(Folder / "walk.fbx"));
    CHECK(std::filesystem::is_regular_file(Folder / "textures" / "cloth.png"));
}

TEST_CASE("asset_import makes no prefab of an .fbx of motion alone", "[agent][cooker]") {
    ImportFixture Fixture;
    plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
    std::string Motion(plana::test::CharacterFbx);
    const std::string MeshLink = "C: \"OO\", 6, 3";
    Motion.replace(Motion.find(MeshLink), MeshLink.size(), "");

    const auto Imported = Import(Commands, Fixture.Write("bend.fbx", Motion));
    INFO((Imported ? std::string() : Imported.error().Message));
    REQUIRE(Imported);
    CHECK_FALSE(Imported->Contains("prefab"));
    CHECK(plana::test::ValueOf((*Imported)["cooked"]["animations_cooked"].AsU64()) == 1u);
    CHECK_FALSE(std::filesystem::exists(Fixture.GameRoot.Path / "prefabs"));
}

TEST_CASE("A model exported again changes its shape but not the scene's placement and tuning", "[agent][cooker]") {
    ImportFixture Fixture;
    const plana::test::ScopedTemporaryDirectory Exported("plana_asset_export");
    const auto Export = [](const std::filesystem::path& Directory, plana::f32 Height) {
        const std::array<plana::f32, 9> Positions{0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, Height, 0.0f};
        const std::array<plana::u16, 3> Indices{0u, 1u, 2u};
        std::ofstream Buffer(Directory / "rock.bin", std::ios::binary);
        Buffer.write(reinterpret_cast<const char*>(Positions.data()), sizeof(Positions));
        Buffer.write(reinterpret_cast<const char*>(Indices.data()), sizeof(Indices));
        std::ofstream(Directory / "rock.gltf") << std::format(
            R"({{"asset": {{"version": "2.0"}}, "scene": 0, "scenes": [{{"nodes": [0]}}],
                "nodes": [{{"name": "Rock", "mesh": 0}}],
                "meshes": [{{"name": "Rock", "primitives": [{{"attributes": {{"POSITION": 0}}, "indices": 1}}]}}],
                "buffers": [{{"uri": "rock.bin", "byteLength": 42}}],
                "bufferViews": [{{"buffer": 0, "byteOffset": 0, "byteLength": 36}},
                                {{"buffer": 0, "byteOffset": 36, "byteLength": 6}}],
                "accessors": [{{"bufferView": 0, "componentType": 5126, "count": 3, "type": "VEC3",
                               "min": [0, 0, 0], "max": [1, {}, 0]}},
                              {{"bufferView": 1, "componentType": 5123, "count": 3, "type": "SCALAR"}}]}})",
            Height
        );
    };
    const auto ReadFile = [&](const char* Name) {
        std::ifstream File(Fixture.GameRoot.Path / Name, std::ios::binary);
        REQUIRE(File.good());
        return std::string(std::istreambuf_iterator<char>(File), {});
    };
    constexpr std::string_view ModelKey = "game://models/props/rock/rock.gltf";
    constexpr const char* SceneFile = "scenes/yard.scene.json";
    constexpr const char* PrefabFile = "prefabs/props/rock.prefab.json";
    std::filesystem::create_directories(Fixture.GameRoot.Path / "scenes");

    Export(Exported.Path, 1.0f);
    plana::core::Uuid Rock{};
    {
        plana::agent::EditorCommandRegistry Commands(Fixture.Engine);
        const auto Run = [&](const char* Name, const plana::core::Json& Params) {
            plana::core::Result<plana::core::Json> Done =
                Commands.Invoke(Name, Params, plana::agent::EditSource::Person());
            INFO(Name << ": " << (Done ? "" : Done.error().Message));
            REQUIRE(Done);
            return *std::move(Done);
        };
        REQUIRE(Import(Commands, Exported.Path / "rock.gltf", "game://models/props/rock"));
        const plana::core::Json Spawned =
            Run("prefab_spawn", {{"prefab", "game://prefabs/props/rock.prefab.json"}, {"position", {4.0, 0.5, -2.0}}});
        const std::string* const RootText = Spawned["uuid"].AsString();
        REQUIRE(RootText != nullptr);
        Rock = plana::test::ValueOf(plana::core::Uuid::Parse(*RootText));
        Run("entity_patch",
            {{"uuid", *RootText},
             {"components", {{"Transform", {{"scale", {2.0, 3.0, 2.0}}}}, {"PointLight", {{"intensity_lm", 7.5}}}}}});
        Run("scene_save", {{"path", "game://scenes/yard.scene.json"}});
    }
    const std::string SavedScene = ReadFile(SceneFile);
    const std::string SavedPrefab = ReadFile(PrefabFile);
    {
        const plana::asset::MeshLease Before = Fixture.Engine.GetAssetManager().LoadMeshSync(ModelKey);
        const plana::asset::MeshAssetPtr Mesh = Fixture.Engine.GetAssetManager().GetMesh(Before.Get());
        REQUIRE(Mesh != nullptr);
        CHECK(Mesh->Header.BoundsMax[1] == 1.0f);
    }
    Fixture.Engine.Shutdown();

    Export(Fixture.GameRoot.Path / "models" / "props" / "rock", 2.0f);
    REQUIRE(
        plana::cooker::CookGltfFile(
            (Fixture.GameRoot.Path / "models" / "props" / "rock" / "rock.gltf").string(),
            (Fixture.GameRoot.Path / "cooked").string(),
            {.LogicalPrefix = std::string(ModelKey)}
        )
    );
    CHECK(ReadFile(SceneFile) == SavedScene);
    CHECK(ReadFile(PrefabFile) == SavedPrefab);

    plana::runtime::RuntimeConfig Config = plana::test::MakeHeadlessConfig("plana-asset-export-again");
    Config.GameContentRootDirectory = Fixture.GameRoot.Path.string();
    plana::runtime::Runtime Next;
    REQUIRE(Next.Initialize(Config));
    REQUIRE(Next.LoadScene("game://scenes/yard.scene.json"));
    const plana::world::World& WorldRef = Next.GetWorld();
    const plana::world::EntityId Entity = WorldRef.FindEntityByUuid(Rock);
    REQUIRE(WorldRef.IsAlive(Entity));
    const auto& Placed = WorldRef.Get<plana::world::TransformComponent>(Entity);
    CHECK(Placed.Position == plana::core::WorldPosition64{4.0, 0.5, -2.0});
    CHECK(Placed.Scale == plana::core::Vec3(2.0f, 3.0f, 2.0f));
    CHECK(WorldRef.Get<plana::world::PointLightComponent>(Entity).IntensityLm == 7.5f);
    CHECK(WorldRef.Get<plana::world::MeshComponent>(Entity).MeshAssetPath.GetPath() == ModelKey);
    {
        const plana::asset::MeshLease After = Next.GetAssetManager().LoadMeshSync(ModelKey);
        const plana::asset::MeshAssetPtr Mesh = Next.GetAssetManager().GetMesh(After.Get());
        REQUIRE(Mesh != nullptr);
        CHECK(Mesh->Header.BoundsMax[1] == 2.0f);
    }
    Next.Shutdown();
}
#endif
