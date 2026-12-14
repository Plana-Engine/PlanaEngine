#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>

#include "TestTemporaryPath.h"
#include "plana/core/Result.h"
#include "plana/platform/PakFile.h"

#if defined(PLANA_HAS_COOKER)
#include <array>

#include "plana/cooker/CookerApp.h"
#include "plana/cooker/GamePackager.h"
#endif

// The game package: one folder with the executable, its libraries, one .pak of all content, cooked shaders and the
// license notices, and never local-only content.

#if defined(PLANA_HAS_COOKER)
namespace {

void WriteTestFile(const std::filesystem::path& Path, std::string_view Text) {
    std::filesystem::create_directories(Path.parent_path());
    std::ofstream Stream(Path, std::ios::binary);
    Stream << Text;
}

// A shipping bin folder as the build leaves it for game "demo".
std::filesystem::path MakeShippingBin(const std::filesystem::path& Root) {
    const std::filesystem::path Bin = Root / "bin";
    WriteTestFile(
        Bin / "projects.json",
        R"({"schema_version": 1, "projects": [{"name": "demo", "executable": "demo_game", "display_name": "Demo"}]})"
    );
    WriteTestFile(Bin / "demo_game", "executable");
    WriteTestFile(Bin / "libplana_demo.so", "library");
    WriteTestFile(Bin / "plana_cooker", "a tool, not part of the game");
    WriteTestFile(Bin / "shaders" / "cooked" / "PbrLit.VsMain.vertex.spv", "spirv");
    WriteTestFile(Bin / "shaders" / "PbrLit.slang", "shader source");
    WriteTestFile(Bin / "licenses" / "third_party" / "glm.txt", "MIT");
    WriteTestFile(Bin / "content" / "scenes" / "menu.scene.json", R"({"prefab": "engine://prefabs/door.prefab.json"})");
    WriteTestFile(Bin / "content" / "models" / "kit" / "LICENSE.txt", "CC0");
    WriteTestFile(Bin / "content" / "local" / "models" / "private.glb", "not redistributable");
    WriteTestFile(Bin / "content" / "cooked" / "asset_manifest.json", "{}");
    WriteTestFile(Bin / "games" / "demo" / "content" / "scenes" / "level.scene.json", "{}");
    WriteTestFile(Bin / "games" / "demo" / "content" / "cooked" / "asset_manifest.json", "{}");
    WriteTestFile(Bin / "games" / "demo" / "content" / "local" / "scenes" / "test.scene.json", "{}");
    return Bin;
}

}  // namespace
#endif

TEST_CASE(
    "A game package holds the executable, its libraries, one .pak, cooked shaders and licenses",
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
    // plana_cooker --package runs the same packaging.
    const std::string BinText = Bin.string();
    const std::string CliOut = (Temporary.Path / "cli_package").string();
    const std::array<std::string_view, 6> Args{"--package", "demo", "--input", BinText, "--output", CliOut};
    CHECK(plana::cooker::RunCookerCli(Args) == 0);
    CHECK(std::filesystem::exists(Temporary.Path / "cli_package" / "demo.pak"));
    CHECK(std::filesystem::exists(Out / "demo_game"));
    CHECK(std::filesystem::exists(Out / "libplana_demo.so"));
    CHECK_FALSE(std::filesystem::exists(Out / "plana_cooker"));
    CHECK(std::filesystem::exists(Out / "shaders" / "cooked" / "PbrLit.VsMain.vertex.spv"));
    CHECK_FALSE(std::filesystem::exists(Out / "shaders" / "PbrLit.slang"));
    CHECK(std::filesystem::exists(Out / "licenses" / "third_party" / "glm.txt"));
    CHECK(std::filesystem::exists(Out / "licenses" / "content" / "engine" / "models" / "kit" / "LICENSE.txt"));
    CHECK_FALSE(std::filesystem::exists(Out / "content"));

    const plana::core::Result<plana::platform::PakIndex> Index =
        plana::platform::ReadPakIndex((Out / "demo.pak").string());
    REQUIRE(Index);
    CHECK(Index->Files.contains("engine://scenes/menu.scene.json"));
    CHECK(Index->Files.contains("cooked://asset_manifest.json"));
    CHECK(Index->Files.contains("game://scenes/level.scene.json"));
    // The game's cooked images stay in its own folder, where its manifest names them.
    CHECK(Index->Files.contains("game://cooked/asset_manifest.json"));
    CHECK_FALSE(Index->Files.contains("engine://local/models/private.glb"));
    CHECK_FALSE(Index->Files.contains("game://local/scenes/test.scene.json"));
    CHECK_FALSE(Index->Files.contains("engine://cooked/asset_manifest.json"));
    CHECK(Packaged->PackedFileCount == Index->Files.size());

    // A second package into the same folder is refused instead of mixing two packages.
    const plana::core::Result<plana::cooker::GamePackageSummary> Again =
        plana::cooker::PackageGame(Bin.string(), "demo", Out.string());
    REQUIRE_FALSE(Again);
    CHECK(Again.error().Code == plana::core::ErrorCode::Refused);
#else
    SKIP("Built without the cooker");
#endif
}

TEST_CASE("Packaging refuses a game whose content names local-only assets, and writes nothing", "[cooker][pak]") {
#if defined(PLANA_HAS_COOKER)
    plana::test::ScopedTemporaryDirectory Temporary("plana_package_local_test");
    const std::filesystem::path Bin = MakeShippingBin(Temporary.Path);
    WriteTestFile(
        Bin / "games" / "demo" / "content" / "scenes" / "level.scene.json",
        R"({"prefab": "engine://local/prefabs/private.prefab.json"})"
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
