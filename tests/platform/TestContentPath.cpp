#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <system_error>

#include "TestTemporaryPath.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"

#if defined(_WIN32)
#include <windows.h>

#include <array>
#endif

using namespace plana;

namespace {

struct ContentFolder {
    test::ScopedTemporaryDirectory Folder{"plana_content_path"};
    std::filesystem::path Content = Folder.Path / "a long content folder";
    std::filesystem::path File = Content / "scenes" / "arena.scene.json";
    platform::VirtualFileSystem Vfs;

    ContentFolder() {
        std::filesystem::create_directories(File.parent_path());
        std::ofstream(File) << "{}";
        Vfs.Initialize({.GameContentRoot = platform::PathToUtf8(Content)});
    }

    [[nodiscard]] std::string Find(const std::filesystem::path& Path) const {
        return Vfs.FindContentPath(platform::PathToUtf8(Path)).value_or("nothing");
    }
};

constexpr const char* ArenaPath = "game://scenes/arena.scene.json";

}  // namespace

TEST_CASE("A file on the disk has one content path, however its folder is written", "[platform][vfs]") {
    const ContentFolder Test;
    CHECK(Test.Find(Test.File) == ArenaPath);
    CHECK(Test.Find(Test.Content / "prefabs" / ".." / "scenes" / "arena.scene.json") == ArenaPath);
    CHECK(Test.Find(Test.Content / "scenes" / "not_there_yet.scene.json") == "game://scenes/not_there_yet.scene.json");
    CHECK(Test.Find(Test.Folder.Path / "a long content folder 2" / "arena.scene.json") == "nothing");
    CHECK(Test.Find(Test.Content / ".." / "arena.scene.json") == "nothing");
    CHECK(Test.Find("scenes/arena.scene.json") == "nothing");
    CHECK(Test.Find("") == "nothing");
}

TEST_CASE("A file named through a link to the content folder has its content path", "[platform][vfs]") {
    const ContentFolder Test;
    const std::filesystem::path Link = Test.Folder.Path / "link";
    std::error_code Error;
    std::filesystem::create_directory_symlink(Test.Content, Link, Error);
    if (Error) {
        SKIP("this account may not create links");
    }
    CHECK(Test.Find(Link / "scenes" / "arena.scene.json") == ArenaPath);
}

#if defined(_WIN32)
TEST_CASE("A file named in other letter case or by its short name has its content path", "[platform][vfs]") {
    const ContentFolder Test;
    std::wstring Upper = Test.File.wstring();
    std::ranges::transform(Upper, Upper.begin(), [](wchar_t Letter) {
        return static_cast<wchar_t>(::towupper(Letter));
    });
    CHECK(Test.Find(Upper) == ArenaPath);

    std::array<wchar_t, 1024> Short{};
    REQUIRE(::GetShortPathNameW(Test.File.c_str(), Short.data(), static_cast<DWORD>(Short.size())) > 0);
    CHECK(Test.Find(Short.data()) == ArenaPath);
}
#endif
