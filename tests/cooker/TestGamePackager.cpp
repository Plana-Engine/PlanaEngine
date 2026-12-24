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
#include <iterator>
#include <vector>

#include "plana/cooker/CookerApp.h"
#include "plana/cooker/GamePackager.h"
#endif

#if defined(PLANA_HAS_COOKER)
namespace {

void WriteTestFile(const std::filesystem::path& Path, std::string_view Text) {
    std::filesystem::create_directories(Path.parent_path());
    std::ofstream Stream(Path, std::ios::binary);
    Stream << Text;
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
    WriteTestFile(Bin / "content" / "cooked" / "asset_manifest.json", "{}");
    WriteTestFile(Bin / "games" / "demo" / "content" / "scenes" / "level.scene.json", "{}");
    WriteTestFile(Bin / "games" / "demo" / "content" / "cooked" / "asset_manifest.json", "{}");
    WriteTestFile(Bin / "games" / "demo" / "content" / "local" / "scenes" / "test.scene.json", "{}");
    return Bin;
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

    const plana::core::Result<plana::cooker::GamePackageSummary> Packaged =
        plana::cooker::PackageGame(Bin.string(), "demo", Out.string());
    if (!Packaged) {
        FAIL(Packaged.error().Message);
    }
    const std::string BinText = Bin.string();
    const std::string CliOut = (Temporary.Path / "cli_package").string();
    const std::array<std::string_view, 6> Args{"--package", "demo", "--input", BinText, "--output", CliOut};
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

    const plana::core::Result<plana::cooker::GamePackageSummary> Again =
        plana::cooker::PackageGame(Bin.string(), "demo", Out.string());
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

    const plana::core::Result<plana::cooker::GamePackageSummary> Packaged =
        plana::cooker::PackageGame(Bin.string(), "demo", Out.string());
    REQUIRE_FALSE(Packaged);
    CHECK(Packaged.error().Code == plana::core::ErrorCode::Refused);
    CHECK(Packaged.error().Message.find("game://scenes/level.scene.json") != std::string::npos);
    CHECK_FALSE(std::filesystem::exists(Out));
    const std::string BinText = Bin.string();
    const std::string OutText = Out.string();
    const std::array<std::string_view, 6> Args{"--package", "demo", "--input", BinText, "--output", OutText};
    CHECK(plana::cooker::RunCookerCli(Args) == 1);

    const plana::core::Result<plana::cooker::GamePackageSummary> Unknown =
        plana::cooker::PackageGame(Bin.string(), "other", Out.string());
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

    const plana::core::Result<plana::cooker::GamePackageSummary> Packaged =
        plana::cooker::PackageGame(Bin.string(), "demo", Out.string());
    REQUIRE_FALSE(Packaged);
    CHECK(Packaged.error().Code == plana::core::ErrorCode::NotFound);
    CHECK(Packaged.error().Message.contains("scripts/dev/package_game.py"));
    CHECK_FALSE(std::filesystem::exists(Out));
#else
    SKIP("Built without the cooker");
#endif
}
