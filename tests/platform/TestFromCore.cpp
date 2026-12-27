// From tests/core, where it stood beside the tests of core.

#include <algorithm>
#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <cstring>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "TestResult.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/core/AsciiText.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Uuid.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileWatcher.h"
#include "plana/world/Components.h"
#include "plana/world/EntityRef.h"

TEST_CASE(
    "VirtualFileSystem logical mounts, atomic writes, and FileWatcher detection",
    "[core][platform][vfs][hotreload]"
) {
    const std::filesystem::path TemporaryDirectory = plana::test::MakeUniqueTemporaryPath("plana_vfs_test");
    std::error_code Ec;
    std::filesystem::remove_all(TemporaryDirectory, Ec);
    std::filesystem::create_directories(TemporaryDirectory, Ec);

    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig Config{};
    Config.CustomContentRoot = TemporaryDirectory.generic_string();
    Vfs.Initialize(Config);

    REQUIRE(Vfs.WriteTextAtomic("engine://tuning/test_live.json", R"({"Speed": 10})"));
    REQUIRE(Vfs.Exists("engine://tuning/test_live.json"));

    const plana::core::Result<std::string> LiveRead = Vfs.ReadText("engine://tuning/test_live.json");
    REQUIRE(LiveRead);
    const std::string& ReadBack = *LiveRead;
    REQUIRE(ReadBack == R"({"Speed": 10})");

    const std::string PhysicalPath = plana::test::ValueOf(Vfs.FindLooseFile("engine://tuning/test_live.json"));

    plana::platform::FileWatcher Watcher;
    REQUIRE(Watcher.WatchFile("engine://tuning/test_live.json", PhysicalPath));
    REQUIRE(Watcher.PollChanges().empty());

    REQUIRE(Vfs.WriteTextAtomic("engine://tuning/test_live.json", R"({"Speed": 25})"));
    const auto Events = Watcher.PollChanges(true);
    REQUIRE(Events.size() == 1);
    REQUIRE(Events[0].LogicalPath == "engine://tuning/test_live.json");
    REQUIRE(Events[0].Revision == 1);
    REQUIRE(Events[0].Content == R"({"Speed": 25})");

    REQUIRE(Watcher.PollChanges().empty());

    const std::filesystem::path AltDirectory = TemporaryDirectory / "alt_override";
    std::filesystem::create_directories(AltDirectory / "tuning", Ec);
    Vfs.MountDirectory("engine", AltDirectory.generic_string(), 10, true);
    REQUIRE(Vfs.WriteTextAtomic((AltDirectory / "tuning/test_live.json").generic_string(), R"({"Speed": 999})"));
    REQUIRE(plana::test::ValueOf(Vfs.ReadText("engine://tuning/test_live.json")) == R"({"Speed": 25})");
    Vfs.MountDirectory("engine", AltDirectory.generic_string(), 200, true);
    REQUIRE(plana::test::ValueOf(Vfs.ReadText("engine://tuning/test_live.json")) == R"({"Speed": 999})");

    REQUIRE_FALSE(Vfs.FindLooseFile("engine://C:/Windows/win.ini").has_value());
    REQUIRE(Vfs.ResolveWritePath("engine://C:/Windows/win.ini").empty());
    REQUIRE_FALSE(Vfs.FindLooseFile("engine://../outside.json").has_value());
    REQUIRE(Vfs.ResolveWritePath("engine://../outside.json").empty());
    // ':' never forms a logical path on any platform (Windows drives / NTFS alternate data streams).
    REQUIRE(Vfs.ResolveWritePath("engine://tuning/test_live.json:stream").empty());
    REQUIRE(Vfs.ResolveWritePath("/engine/C:/Windows/win.ini").empty());

    // UTF-8 non-ASCII (Korean) logical paths round-trip cleanly on Windows & Linux.
    const std::string Utf8Logical = "engine://scenes/한글_유니코드_테스트.json";
    REQUIRE(Vfs.WriteTextAtomic(Utf8Logical, R"({"Utf8Ok": true})"));
    const plana::core::Result<std::string> Utf8Text = Vfs.ReadText(Utf8Logical);
    REQUIRE(Utf8Text);
    const std::string& Utf8Read = *Utf8Text;
    REQUIRE(Utf8Read == R"({"Utf8Ok": true})");

    Vfs.Shutdown();
    std::filesystem::remove_all(TemporaryDirectory, Ec);
}

TEST_CASE(
    "VirtualFileSystem refuses writes that name no mount instead of using the working directory",
    "[platform][vfs]"
) {
    const plana::test::ScopedTemporaryDirectory Content("plana_vfs_bare_write");
    plana::platform::VirtualFileSystem Vfs;
    Vfs.Initialize({.CustomContentRoot = Content.Path.generic_string()});

    const auto RequireRefused = [&Vfs](std::string_view Path, std::string_view Reason) {
        const plana::core::Result<void> Written = Vfs.WriteTextAtomic(Path, "{}");
        REQUIRE_FALSE(Written);
        CHECK(Written.error().Code == plana::core::ErrorCode::Refused);
        CHECK_THAT(Written.error().Message, Catch::Matchers::ContainsSubstring(std::string(Reason)));
    };
    RequireRefused("plana_bare_write_test.json", "names no mount");
    RequireRefused("plana_bare_write_test/config.json", "names no mount");
    RequireRefused("engine/plana_bare_write_test.json", "names no mount");
    CHECK_FALSE(std::filesystem::exists(std::filesystem::current_path() / "plana_bare_write_test.json"));
    CHECK_FALSE(std::filesystem::exists(std::filesystem::current_path() / "plana_bare_write_test"));
    CHECK(Vfs.ResolveWritePath("plana_bare_write_test.json").empty());
    CHECK_FALSE(Vfs.ReadBytes("plana_bare_write_test.json"));
    std::array<plana::u8, 4> Range{};
    CHECK_FALSE(Vfs.ReadRange("plana_bare_write_test.json", 0, Range.size(), Range));
    RequireRefused("nowhere://plana_bare_write_test.json", "no writable location");

    REQUIRE(Vfs.WriteTextAtomic("engine://plana_bare_write_test.json", "{}"));
    CHECK(std::filesystem::exists(Content.Path / "plana_bare_write_test.json"));
}

TEST_CASE("Atomic file writes replace the file and keep UTF-8 names", "[core][platform][file]") {
    const std::filesystem::path Directory = test::MakeUniqueTemporaryPath("plana_file_util");
    const std::string NameUtf8 = "\xED\x94\x84\xEB\x9D\xBC\xEB\x82\x98.txt";  // "프라나.txt"
    const std::filesystem::path Target = Directory / "sub" / platform::Utf8ToPath(NameUtf8);

    const std::string First = "first";
    REQUIRE(platform::WriteFileAtomic(Target, std::span(reinterpret_cast<const u8*>(First.data()), First.size())));
    const std::string Second = "second";
    REQUIRE(platform::WriteFileAtomic(Target, std::span(reinterpret_cast<const u8*>(Second.data()), Second.size())));

    std::ifstream In(Target, std::ios::binary);
    const std::string Read((std::istreambuf_iterator<char>(In)), std::istreambuf_iterator<char>());
    In.close();
    CHECK(Read == Second);
    CHECK(platform::PathToUtf8(Target.filename()) == NameUtf8);
    std::size_t Entries = 0;
    for ([[maybe_unused]] const auto& Entry : std::filesystem::directory_iterator(Target.parent_path())) {
        ++Entries;
    }
    CHECK(Entries == 1u);  // no temporary file left behind

    std::error_code Ec;
    std::filesystem::remove_all(Directory, Ec);
}
