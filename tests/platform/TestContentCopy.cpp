// The content a build copies beside the executable stands in for the repository's only where there is no repository.

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "plana/platform/FileSystem.h"

namespace {

constexpr std::string_view OldScene = "game://content_copy_test/old.scene.json";
constexpr std::string_view CookedFile = "game://cooked/content_copy_test/a.passet";

// Puts files into the folder a build copies a game's content to.
class ContentCopy {
public:
    ContentCopy() {
        for (const std::string_view File : {OldScene, CookedFile}) {
            const std::filesystem::path Path = Root / File.substr(std::string_view("game://").size());
            std::filesystem::create_directories(Path.parent_path());
            std::ofstream(Path) << "{}";
        }
    }
    ~ContentCopy() {
        std::error_code Ignored;
        std::filesystem::remove_all(Root / "content_copy_test", Ignored);
        std::filesystem::remove_all(Root / "cooked" / "content_copy_test", Ignored);
    }
    ContentCopy(const ContentCopy&) = delete;
    ContentCopy& operator=(const ContentCopy&) = delete;

    std::filesystem::path Root = std::filesystem::path(plana::platform::VirtualFileSystem::GetExecutableDirectory()) /
        "games" / "template_3d" / "content";
};

}  // namespace

TEST_CASE("A file only the build's copy of the game content holds is not there", "[platform][vfs]") {
    const ContentCopy Copy;
    plana::platform::VirtualFileSystem Vfs;
    Vfs.Initialize({.GameProjectName = "template_3d"});
    REQUIRE(Vfs.Exists("game://scenes/main.scene.json"));

    CHECK_FALSE(Vfs.Exists(OldScene));
    CHECK_FALSE(Vfs.ReadText(OldScene).has_value());
    CHECK(Vfs.ListFiles("game://content_copy_test", ".json").empty());

    CHECK(Vfs.Exists(CookedFile));
    CHECK(Vfs.ListFiles("game://cooked/content_copy_test", ".passet") == std::vector{std::string(CookedFile)});

    SECTION("unless that copy is the content folder asked for") {
        Vfs.MountDirectory("game", Copy.Root.string(), 200, true);
        CHECK(Vfs.Exists(OldScene));
    }
}
