#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <filesystem>
#include <format>
#include <fstream>
#include <string>
#include <string_view>

#include "TestTemporaryPath.h"
#include "plana/core/Result.h"
#include "plana/platform/PakFile.h"

#if defined(PLANA_HAS_COOKER)
#include <algorithm>
#include <array>
#include <format>
#include <iterator>
#include <span>
#include <vector>

#include "plana/asset/AssetFormat.h"
#include "plana/cooker/CookerApp.h"
#include "plana/cooker/GamePackager.h"
#include "plana/cooker/LevelFiles.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#endif

#if defined(PLANA_HAS_COOKER)
namespace {

void WriteTestFile(const std::filesystem::path& Path, std::string_view Text) {
    std::filesystem::create_directories(Path.parent_path());
    std::ofstream Stream(Path, std::ios::binary);
    Stream << Text;
}

struct TestAsset {
    std::string Key;
    std::string CookedText;  // names other assets like the metadata of a real cooked file
};

// Writes the assets as cooked/asset<n>.passet with their manifest, and a cooked file of an older build.
void WriteCookedAssets(const std::filesystem::path& Content, std::span<const TestAsset> Assets) {
    plana::core::Json Manifest{
        {"schema_version", plana::asset::AssetManifestSchemaVersion},
        {"assets", plana::core::Json::MakeObject()},
        {"models", plana::core::Json::MakeObject()},
    };
    for (plana::usize Index = 0; Index < Assets.size(); ++Index) {
        const std::string CookedPath = std::format("cooked/asset{}.passet", Index);
        const std::string& Key = Assets[Index].Key;
        WriteTestFile(Content / CookedPath, Assets[Index].CookedText);
        Manifest["assets"][Key] = plana::core::Json{{"cooked_path", CookedPath}, {"kind", "Mesh"}};
        if (Key.ends_with("/mesh_0")) {
            Manifest["models"][Key.substr(0, Key.rfind('/'))]["nodes"][0]["mesh"] = Key;
        }
    }
    WriteTestFile(Content / "cooked" / "asset_manifest.json", plana::core::ToCompactJsonText(Manifest));
    WriteTestFile(Content / "cooked" / "older_build.passet", "stale");
}

std::filesystem::path MakeShippingBin(const std::filesystem::path& Root) {
    const std::filesystem::path Bin = Root / "bin";
    WriteTestFile(
        Bin / "projects.json",
        R"({"schema_version": 1, "projects": [{"name": "demo", "executable": "demo_game", "display_name": "Demo"}]})"
    );
    WriteTestFile(Bin / "demo_game", "executable");
    WriteTestFile(Bin / "plana_cooker", "a tool, not part of the game");
    WriteTestFile(Bin / "shaders" / "cooked" / "PbrLit.VsMain.vertex.spv", "spirv");
    WriteTestFile(Bin / "shaders" / "TonyMcMapface.dds", "lut");
    WriteTestFile(Bin / "licenses" / "glm.txt", "glm license\r\n");
    WriteTestFile(Bin / "content" / "scenes" / "menu.scene.json", R"({"prefab": "engine://prefabs/door.prefab.json"})");
    WriteTestFile(Bin / "content" / "models" / "kit" / "LICENSE.txt", "\xEF\xBB\xBFkit license");
    WriteTestFile(Bin / "content" / "local" / "models" / "private.glb", "not redistributable");
    WriteTestFile(Bin / "content" / "editor" / "ui" / "shell.ui.json", "{}");
    WriteCookedAssets(Bin / "content", {});
    WriteTestFile(Bin / "games" / "demo" / "content" / "scenes" / "level.scene.json", "{}");
    WriteCookedAssets(Bin / "games" / "demo" / "content", {});
    WriteTestFile(Bin / "games" / "demo" / "content" / "local" / "scenes" / "test.scene.json", "{}");
    WriteTestFile(Root / "source" / "src" / "DemoModule.cpp", "int Demo();");
    return Bin;
}

plana::core::Result<plana::cooker::GamePackageSummary> PackageTestGame(
    const std::filesystem::path& Root,
    const std::string& GameName = "demo"
) {
    return plana::cooker::PackageGame(
        {.BinDirectory = (Root / "bin").string(),
         .GameName = GameName,
         .GameSourceDirectory = (Root / "source").string(),
         .OutputDirectory = (Root / "package").string()}
    );
}

std::vector<std::string> PackedCookedAssets(const std::filesystem::path& Root, std::span<const TestAsset> Assets) {
    const plana::core::Result<plana::platform::PakIndex> Index = plana::platform::ReadPakIndex(
        (Root / "package" / plana::platform::PackageDataFolderName / "demo.pak").string()
    );
    REQUIRE(Index);
    CHECK_FALSE(Index->Files.contains("cooked://older_build.passet"));
    CHECK_FALSE(Index->Files.contains("game://cooked/older_build.passet"));
    std::vector<std::string> Packed;
    for (plana::usize AssetIndex = 0; AssetIndex < Assets.size(); ++AssetIndex) {
        if (Index->Files.contains(std::format("cooked://asset{}.passet", AssetIndex))) {
            Packed.push_back(Assets[AssetIndex].Key);
        }
    }
    return Packed;
}

std::vector<std::string> ListNames(const std::filesystem::path& Folder) {
    std::vector<std::string> Names;
    for (const std::filesystem::directory_entry& Entry : std::filesystem::directory_iterator(Folder)) {
        Names.push_back(Entry.path().filename().string());
    }
    std::ranges::sort(Names);
    return Names;
}

}  // namespace
#endif

TEST_CASE(
    "A game package holds the executable and a Data folder with one .pak and one file of licenses",
    "[cooker][pak]"
) {
#if defined(PLANA_HAS_COOKER)
    plana::test::ScopedTemporaryDirectory Temporary("plana_package_test");
    const std::filesystem::path Bin = MakeShippingBin(Temporary.Path);
    const std::filesystem::path Out = Temporary.Path / "package";

    const plana::core::Result<plana::cooker::GamePackageSummary> Packaged = PackageTestGame(Temporary.Path);
    if (!Packaged) {
        FAIL(Packaged.error().Message);
    }
    const std::string BinText = Bin.string();
    const std::string CliOut = (Temporary.Path / "cli_package").string();
    const std::string Source = (Temporary.Path / "source").string();
    const std::array<std::string_view, 8>
        Args{"--package", "demo", "--game-source", Source, "--input", BinText, "--output", CliOut};
    CHECK(plana::cooker::RunCookerCli(Args) == 0);
    const std::filesystem::path Data = Out / plana::platform::PackageDataFolderName;
    CHECK(
        std::filesystem::exists(Temporary.Path / "cli_package" / plana::platform::PackageDataFolderName / "demo.pak")
    );
    CHECK(ListNames(Out) == std::vector<std::string>{std::string(plana::platform::PackageDataFolderName), "demo_game"});
    CHECK(ListNames(Data) == std::vector<std::string>{"ThirdPartyNotices.txt", "demo.pak"});
    std::ifstream NoticesFile(Data / "ThirdPartyNotices.txt", std::ios::binary);
    const std::string Notices{std::istreambuf_iterator<char>(NoticesFile), std::istreambuf_iterator<char>()};
    const std::string Rule(80, '=');
    CHECK(Notices.contains("\n- engine://models/kit/LICENSE.txt\n- glm\n"));
    CHECK(Notices.contains(
        "\n" + Rule + "\nengine://models/kit/LICENSE.txt\n" + Rule + "\n\nkit license\n\n" + Rule + "\nglm\n" + Rule +
        "\n\nglm license\n"
    ));

    const plana::core::Result<plana::platform::PakIndex> Index =
        plana::platform::ReadPakIndex((Data / "demo.pak").string());
    REQUIRE(Index);
    CHECK(Index->Files.contains("shader://cooked/PbrLit.VsMain.vertex.spv"));
    CHECK(Index->Files.contains("shader://TonyMcMapface.dds"));
    CHECK(Index->Files.contains("engine://scenes/menu.scene.json"));
    CHECK(Index->Files.contains("cooked://asset_manifest.json"));
    CHECK(Index->Files.contains("game://scenes/level.scene.json"));
    CHECK(Index->Files.contains("game://cooked/asset_manifest.json"));
    CHECK_FALSE(Index->Files.contains("engine://local/models/private.glb"));
    CHECK_FALSE(Index->Files.contains("game://local/scenes/test.scene.json"));
    CHECK_FALSE(Index->Files.contains("engine://cooked/asset_manifest.json"));
    CHECK_FALSE(Index->Files.contains("engine://editor/ui/shell.ui.json"));
    CHECK(Packaged->PackedFileCount == Index->Files.size());

    const plana::core::Result<plana::cooker::GamePackageSummary> Again = PackageTestGame(Temporary.Path);
    REQUIRE_FALSE(Again);
    CHECK(Again.error().Code == plana::core::ErrorCode::Refused);
#else
    SKIP("Built without the cooker");
#endif
}

TEST_CASE("Packaging refuses a game whose content names files the package lacks, and writes nothing", "[cooker][pak]") {
#if defined(PLANA_HAS_COOKER)
    plana::test::ScopedTemporaryDirectory Temporary("plana_package_local_test");
    const std::filesystem::path Bin = MakeShippingBin(Temporary.Path);
    const std::string Prefab = GENERATE(
        "engine://local/prefabs/private.prefab.json",
        "engine://editor/prefabs/prefab_thumbnail/sun_and_sky.prefab.json"
    );
    WriteTestFile(
        Bin / "games" / "demo" / "content" / "scenes" / "level.scene.json",
        std::format(R"({{"prefab": "{}"}})", Prefab)
    );
    const std::filesystem::path Out = Temporary.Path / "package";

    const plana::core::Result<plana::cooker::GamePackageSummary> Packaged = PackageTestGame(Temporary.Path);
    REQUIRE_FALSE(Packaged);
    CHECK(Packaged.error().Code == plana::core::ErrorCode::Refused);
    CHECK(Packaged.error().Message.find("game://scenes/level.scene.json") != std::string::npos);
    CHECK_FALSE(std::filesystem::exists(Out));
    const std::string BinText = Bin.string();
    const std::string OutText = Out.string();
    const std::string Source = (Temporary.Path / "source").string();
    const std::array<std::string_view, 8>
        Args{"--package", "demo", "--game-source", Source, "--input", BinText, "--output", OutText};
    CHECK(plana::cooker::RunCookerCli(Args) == 1);

    const plana::core::Result<plana::cooker::GamePackageSummary> Unknown = PackageTestGame(Temporary.Path, "other");
    REQUIRE_FALSE(Unknown);
    CHECK(Unknown.error().Code == plana::core::ErrorCode::NotFound);
#else
    SKIP("Built without the cooker");
#endif
}

TEST_CASE(
    "Packaging a build without shaders, content or licenses says how to make a package, and writes nothing",
    "[cooker][pak]"
) {
#if defined(PLANA_HAS_COOKER)
    const std::string Missing = GENERATE("shaders/cooked", "content/cooked", "licenses");
    CAPTURE(Missing);
    plana::test::ScopedTemporaryDirectory Temporary("plana_package_missing_test");
    const std::filesystem::path Bin = MakeShippingBin(Temporary.Path);
    std::filesystem::remove_all(Bin / Missing);
    const std::filesystem::path Out = Temporary.Path / "package";

    const plana::core::Result<plana::cooker::GamePackageSummary> Packaged = PackageTestGame(Temporary.Path);
    REQUIRE_FALSE(Packaged);
    CHECK(Packaged.error().Code == plana::core::ErrorCode::NotFound);
    CHECK(Packaged.error().Message.contains("scripts/dev/package_game.py"));
    CHECK_FALSE(std::filesystem::exists(Out));
#else
    SKIP("Built without the cooker");
#endif
}

TEST_CASE("A package holds the cooked engine assets that the game names, and what those name", "[cooker][pak]") {
#if defined(PLANA_HAS_COOKER)
    plana::test::ScopedTemporaryDirectory Temporary("plana_package_used_test");
    const std::filesystem::path Bin = MakeShippingBin(Temporary.Path);
    const std::vector<TestAsset> Assets{
        {.Key = "engine://ui/input_prompts/xbox/a", .CookedText = ""},
        {.Key = "engine://models/hero/mesh_0", .CookedText = "\x01 engine://models/hero/mat_0\x02"},
        {.Key = "engine://models/hero/mat_0", .CookedText = "\"engine://models/hero/tex_0\""},
        {.Key = "engine://models/hero/tex_0", .CookedText = ""},
        {.Key = "engine://models/hero/skeleton", .CookedText = ""},
        {.Key = "engine://models/hero/anim_Walk", .CookedText = ""},
        {.Key = "engine://models/hero/anim_WalkFast", .CookedText = ""},
        {.Key = "engine://models/unused/mesh_0", .CookedText = "engine://models/unused/mat_0"},
        {.Key = "engine://models/unused/mat_0", .CookedText = ""},
        {.Key = "engine://skies/dawn", .CookedText = ""},
    };
    WriteCookedAssets(Bin / "content", Assets);
    const std::filesystem::path Level = Bin / "games" / "demo" / "content" / "scenes" / "level.scene.json";
    const std::filesystem::path Code = Temporary.Path / "source" / "src" / "DemoModule.cpp";
    const auto Package = [&] {
        std::filesystem::remove_all(Temporary.Path / "package");
        const plana::core::Result<plana::cooker::GamePackageSummary> Packaged = PackageTestGame(Temporary.Path);
        if (!Packaged) {
            FAIL(Packaged.error().Message);
        }
        return PackedCookedAssets(Temporary.Path, Assets);
    };
    const std::string Prompt = Assets[0].Key;

    CHECK(Package() == std::vector<std::string>{Prompt});

    // A placed model, its materials, textures and skeleton, but none of its clips.
    WriteTestFile(Level, R"({"model": "engine://models/hero"})");
    const std::vector<std::string> Hero{Prompt, Assets[1].Key, Assets[2].Key, Assets[3].Key, Assets[4].Key};
    CHECK(Package() == Hero);

    // An engine file that names a clip.
    WriteTestFile(Bin / "content" / "graphs" / "walk.animgraph.json", R"({"clip": "engine://models/hero/anim_Walk"})");
    WriteTestFile(Level, R"({"graph": "engine://graphs/walk.animgraph.json"})");
    CHECK(Package() == std::vector<std::string>{Prompt, Assets[5].Key});

    WriteTestFile(Level, "{}");
    WriteTestFile(Bin / "content" / "prefabs" / "day" / "dawn_sky.prefab.json", R"({"sky": "engine://skies/dawn"})");
    const auto [Source, Expected] = GENERATE(
        table<std::string, std::string>(
            {{R"(Play(core::AnimationClipPath("engine://models/hero/anim_Walk"));)", "engine://models/hero/anim_Walk"},
             {"Spawn(prefabs::engine::day::DawnSky());", "engine://skies/dawn"}}
        )
    );
    CAPTURE(Source);
    WriteTestFile(Code, Source);
    CHECK(Package() == std::vector<std::string>{Prompt, Expected});
#else
    SKIP("Built without the cooker");
#endif
}

TEST_CASE("Only the cooked game assets of now say which engine assets a game uses", "[cooker][pak]") {
#if defined(PLANA_HAS_COOKER)
    plana::test::ScopedTemporaryDirectory Temporary("plana_package_cooked_names_test");
    const std::filesystem::path Bin = MakeShippingBin(Temporary.Path);
    const std::vector<TestAsset> Assets{
        {.Key = "engine://ui/input_prompts/xbox/a", .CookedText = ""},
        {.Key = "engine://materials/rust", .CookedText = ""},
        {.Key = "engine://materials/moss", .CookedText = ""},
    };
    WriteCookedAssets(Bin / "content", Assets);
    const std::filesystem::path GameContent = Bin / "games" / "demo" / "content";
    const std::array GameAssets{
        TestAsset{.Key = "game://models/gate/mesh_0", .CookedText = "\x01 engine://materials/rust\x02"}
    };
    WriteCookedAssets(GameContent, GameAssets);
    WriteTestFile(GameContent / "cooked" / "older_build.passet", "engine://materials/moss");
    REQUIRE(PackageTestGame(Temporary.Path));
    CHECK(PackedCookedAssets(Temporary.Path, Assets) == std::vector<std::string>{Assets[0].Key, Assets[1].Key});

    // The check in every build does not read them: together they can be larger than the memory.
    std::filesystem::remove(GameContent / "cooked" / "asset0.passet");
    const std::string Game = GameContent.parent_path().string();
    const std::string EngineContent = (Bin / "content").string();
    const std::array<std::string_view, 4> Args{"--check-game", Game, "--input", EngineContent};
    CHECK(plana::cooker::RunCookerCli(Args) == 0);
#else
    SKIP("Built without the cooker");
#endif
}

TEST_CASE("A package leaves out the engine files that need an asset the game does not use", "[cooker][pak]") {
#if defined(PLANA_HAS_COOKER)
    plana::test::ScopedTemporaryDirectory Temporary("plana_package_files_test");
    const std::filesystem::path Bin = MakeShippingBin(Temporary.Path);
    const std::vector<TestAsset> Assets{
        {.Key = "engine://models/hero/mesh_0", .CookedText = ""},
        {.Key = "engine://skies/dawn", .CookedText = ""},
    };
    WriteCookedAssets(Bin / "content", Assets);
    const std::filesystem::path Prefabs = Bin / "content" / "prefabs";
    WriteTestFile(Prefabs / "plain.prefab.json", "{}");
    WriteTestFile(Prefabs / "hero.prefab.json", R"({"model": "engine://models/hero"})");
    WriteTestFile(Prefabs / "sky.prefab.json", R"({"sky": "engine://skies/dawn"})");
    WriteTestFile(Prefabs / "day.prefab.json", R"({"prefab": "engine://prefabs/sky.prefab.json"})");
    WriteTestFile(Prefabs / "typo.prefab.json", R"({"sky": "engine://skies/dwan"})");
    const std::filesystem::path Level = Bin / "games" / "demo" / "content" / "scenes" / "level.scene.json";
    const auto PackedPrefabs = [&] {
        std::filesystem::remove_all(Temporary.Path / "package");
        const plana::core::Result<plana::cooker::GamePackageSummary> Packaged = PackageTestGame(Temporary.Path);
        if (!Packaged) {
            FAIL(Packaged.error().Message);
        }
        const plana::core::Result<plana::platform::PakIndex> Index = plana::platform::ReadPakIndex(Packaged->PakPath);
        REQUIRE(Index);
        constexpr std::string_view Folder = "engine://prefabs/";
        std::vector<std::string> Packed;
        for (const auto& [Path, Entry] : Index->Files) {
            if (Path.starts_with(Folder)) {
                Packed.push_back(Path.substr(Folder.size()));
            }
        }
        return Packed;
    };

    // A name that nothing has stays, for --check-content to report.
    CHECK(PackedPrefabs() == std::vector<std::string>{"plain.prefab.json", "typo.prefab.json"});

    WriteTestFile(Level, R"({"prefab": "engine://prefabs/day.prefab.json"})");
    CHECK(
        PackedPrefabs() ==
        std::vector<std::string>{"day.prefab.json", "plain.prefab.json", "sky.prefab.json", "typo.prefab.json"}
    );

    WriteTestFile(Level, R"({"model": "engine://models/hero"})");
    CHECK(PackedPrefabs() == std::vector<std::string>{"hero.prefab.json", "plain.prefab.json", "typo.prefab.json"});
#else
    SKIP("Built without the cooker");
#endif
}

TEST_CASE("A game that names an engine asset that does not exist fails its check and its package", "[cooker][pak]") {
#if defined(PLANA_HAS_COOKER)
    plana::test::ScopedTemporaryDirectory Temporary("plana_check_game_test");
    const std::filesystem::path Bin = MakeShippingBin(Temporary.Path);
    const std::vector<TestAsset> Assets{
        {.Key = "engine://models/hero/mesh_0", .CookedText = ""},
        {.Key = "engine://models/hero/anim_Walk", .CookedText = ""},
    };
    WriteCookedAssets(Bin / "content", Assets);
    WriteTestFile(Bin / "content" / "editor" / "prefabs" / "floor.prefab.json", "{}");
    WriteTestFile(Bin / "content" / "ui" / "not_cooked.png", "");
    const std::filesystem::path Game = Temporary.Path / "source";
    const std::string GameText = Game.string();
    const std::string ContentText = (Bin / "content").string();
    const auto Check = [&] {
        const std::array<std::string_view, 4> Args{"--check-game", GameText, "--input", ContentText};
        return plana::cooker::RunCookerCli(Args);
    };
    WriteTestFile(
        Game / "content" / "scenes" / "level.scene.json",
        R"({"model": "engine://models/hero", "mesh": "engine://primitives/box", "material": "engine://materials/grid"})"
    );
    WriteTestFile(Game / "src" / "Hero.cpp", R"(// Not a name: engine://models/...
        Play(core::AnimationClipPath("engine://models/hero/anim_Walk")); Draw(std::format("game://ui/{}", Name));)");
    CHECK(Check() == 0);

    const auto [File, Text, Name] = GENERATE(
        table<std::string, std::string, std::string>(
            {{"src/Hero.cpp",
              R"(Play(std::format("engine://models/hero/anim_{}", Name));)",
              "engine://models/hero/anim_"},
             {"src/Hero.cpp",
              R"(Icon.Image = std::string("engine://models/hero") + "/anim_Walk";)",
              "engine://models/hero"},
             {"src/Hero.cpp",
              R"(Show(core::PrefabPath("engine://editor/prefabs/floor.prefab.json"));)",
              "engine://editor/prefabs/floor.prefab.json"},
             {"content/scenes/level.scene.json",
              R"({"mesh": "engine://models/hreo/mesh_0"})",
              "engine://models/hreo/mesh_0"},
             {"content/scenes/level.scene.json",
              R"({"image": "engine://ui/not_cooked.png"})",
              "engine://ui/not_cooked.png"}}
        )
    );
    CAPTURE(File, Text);
    WriteTestFile(Game / File, Text);
    CHECK(Check() == 1);
    WriteTestFile(
        Bin / "games" / "demo" / "content" / "scenes" / "level.scene.json",
        File.ends_with(".json") ? Text : "{}"
    );
    const plana::core::Result<plana::cooker::GamePackageSummary> Packaged = PackageTestGame(Temporary.Path);
    REQUIRE_FALSE(Packaged);
    CHECK(Packaged.error().Message.contains("'" + Name + "'"));
    CHECK_FALSE(std::filesystem::exists(Temporary.Path / "package"));
#else
    SKIP("Built without the cooker");
#endif
}

TEST_CASE("Each level of a game lists the files that nothing else uses", "[cooker]") {
#if defined(PLANA_HAS_COOKER)
    plana::test::ScopedTemporaryDirectory Temporary("plana_level_files_test");
    const std::filesystem::path Game = Temporary.Path / "show";
    const std::filesystem::path Content = Game / "content";
    WriteCookedAssets(
        Content,
        std::vector<TestAsset>{
            {.Key = "game://models/hero/hero.glb/mesh_0", .CookedText = "\"game://models/hero/hero.glb/mat_0\""},
            {.Key = "game://models/hero/hero.glb/mat_0", .CookedText = ""},
            {.Key = "game://models/hero/hero.glb/unused", .CookedText = ""},
            {.Key = "game://models/rock/rock.glb/mesh_0", .CookedText = ""},
            {.Key = "game://ui/icons/sword.png", .CookedText = ""},
            {.Key = "game://ui/badge.png", .CookedText = ""},
        }
    );
    WriteTestFile(
        Content / "scenes" / "ui.scene.json",
        R"({"a": "game://prefabs/hero.prefab.json", "b": "game://models/rock/rock.glb"})"
    );
    WriteTestFile(
        Content / "scenes" / "toon.scene.json",
        R"({"b": "game://models/rock/rock.glb", "night": "game://scenes/toon/night.scene.json"})"
    );
    WriteTestFile(Content / "scenes" / "toon" / "night.scene.json", "{}");
    WriteTestFile(Content / "prefabs" / "hero.prefab.json", R"({"model": "game://models/hero/hero.glb"})");
    WriteTestFile(Content / "models" / "hero" / "hero.glb", "");
    WriteTestFile(Content / "models" / "hero" / "LICENSE.txt", "");
    WriteTestFile(Content / "models" / "rock" / "LICENSE.txt", "");
    WriteTestFile(Content / "ui" / "icons" / "sword.png", "");
    WriteTestFile(Content / "ui" / "badge.png", "");
    WriteTestFile(Content / "ui" / "styles.json", R"({"font": "game://fonts/title.ttf"})");
    WriteTestFile(Content / "fonts" / "title.ttf", "");
    WriteTestFile(Game / "src" / "toon_show" / "Icons.cpp", R"(std::format("game://ui/icons/{}.png", Name))");
    WriteTestFile(Game / "src" / "ShowModule.cpp", R"(Show("game://ui/badge.png");)");

    const plana::core::Result<plana::cooker::LevelFiles> Levels = plana::cooker::FindLevelFiles(Game);
    if (!Levels) {
        FAIL(Levels.error().Message);
    }
    CHECK(
        *Levels ==
        plana::cooker::LevelFiles{
            {"toon",
             {"cooked/asset4.passet", "scenes/toon.scene.json", "scenes/toon/night.scene.json", "ui/icons/sword.png"}},
            {"ui",
             {"cooked/asset0.passet",
              "cooked/asset1.passet",
              "cooked/asset2.passet",
              "models/hero/LICENSE.txt",
              "models/hero/hero.glb",
              "prefabs/hero.prefab.json",
              "scenes/ui.scene.json"}},
        }
    );
#else
    SKIP("Built without the cooker");
#endif
}

TEST_CASE("Engine code names cooked engine assets only in EngineAssets.h", "[cooker][pak]") {
#if defined(PLANA_HAS_COOKER)
    plana::test::ScopedTemporaryDirectory Temporary("plana_check_engine_test");
    const std::vector<TestAsset> Assets{
        {.Key = "engine://particles/smoke", .CookedText = ""},
        {.Key = "engine://editor/models/camera", .CookedText = ""},
    };
    WriteCookedAssets(Temporary.Path / "content", Assets);
    const std::filesystem::path Engine = Temporary.Path / "engine";
    const std::string EngineText = Engine.string();
    const std::string ContentText = (Temporary.Path / "content").string();
    const auto Check = [&] {
        const std::array<std::string_view, 4> Args{"--check-engine", EngineText, "--input", ContentText};
        return plana::cooker::RunCookerCli(Args);
    };
    WriteTestFile(Engine / "core" / "EngineAssets.h", R"(Smoke = "engine://particles/smoke";)");
    WriteTestFile(Engine / "ui" / "Text.cpp", R"(Path.starts_with("engine://"); Load("engine://fonts/a.otf");
        Load("engine://editor/models/camera");)");
    CHECK(Check() == 0);

    WriteTestFile(
        Engine / "ui" / "Text.cpp",
        GENERATE(R"(Load("engine://particles/smoke");)", R"("engine://particles/")")
    );
    CHECK(Check() == 1);
#else
    SKIP("Built without the cooker");
#endif
}
