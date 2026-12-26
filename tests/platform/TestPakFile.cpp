#include <array>
#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/PakFile.h"

namespace {

using plana::u64;
using plana::u8;
using plana::usize;

void WriteTestFile(const std::filesystem::path& Path, std::string_view Text) {
    std::filesystem::create_directories(Path.parent_path());
    std::ofstream Stream(Path, std::ios::binary);
    Stream << Text;
}

}  // namespace

TEST_CASE("A mounted .pak reads the same logical paths as the folders it was packed from", "[platform][vfs][pak]") {
    const std::filesystem::path Root = plana::test::MakeUniqueTemporaryPath("plana_pak_read_test");
    std::error_code Ec;
    std::filesystem::remove_all(Root, Ec);
    const std::filesystem::path Content = Root / "content";
    const std::filesystem::path Cooked = Root / "cooked";
    WriteTestFile(Content / "pak_test" / "a.scene.json", "{\"a\":1}");
    WriteTestFile(Content / "pak_test" / "deep" / "b.scene.json", "{}");
    WriteTestFile(Content / "pak_test" / "notes.txt", "0123456789");
    WriteTestFile(Content / "pak_test" / "broken.json", "{\n  \"a\": }");
    WriteTestFile(Content / "pak_test_local" / "secret.txt", "local only");
    WriteTestFile(Cooked / "pak_test_asset.passet", "cooked bytes");

    const std::vector<plana::platform::PakSource> Sources{
        {.Alias = "engine", .Directory = Content.generic_string(), .SkipFolders = {"pak_test_local"}},
        {.Alias = "cooked", .Directory = Cooked.generic_string()},
    };
    const std::string PakPath = (Root / "test.pak").generic_string();
    REQUIRE(plana::platform::WritePakFile(PakPath, Sources));
    std::filesystem::remove_all(Content, Ec);
    std::filesystem::remove_all(Cooked, Ec);

    plana::platform::VirtualFileSystem Vfs;
    Vfs.Initialize();
    REQUIRE(Vfs.MountPak(PakPath, 200));

    CHECK(plana::test::ValueOf(Vfs.ReadText("engine://pak_test/a.scene.json")) == "{\"a\":1}");
    const plana::core::Result<std::vector<u8>> Bytes = Vfs.ReadBytes("cooked/pak_test_asset.passet");
    REQUIRE(Bytes);
    CHECK(std::string(Bytes->begin(), Bytes->end()) == "cooked bytes");
    CHECK(Vfs.Exists("cooked://pak_test_asset.passet"));
    CHECK_FALSE(Vfs.Exists("engine://pak_test_local/secret.txt"));
    CHECK_FALSE(Vfs.Exists("engine://pak_test/missing.txt"));
    CHECK_FALSE(Vfs.Exists("engine/../secret.txt"));
    CHECK(plana::test::ValueOf(Vfs.ReadJson("engine://pak_test/a.scene.json"))["a"] == 1);
    const plana::core::Result<plana::core::Json> NotJson = Vfs.ReadJson("engine://pak_test/broken.json");
    REQUIRE_FALSE(NotJson);
    CHECK_THAT(
        NotJson.error().Message,
        Catch::Matchers::ContainsSubstring("'engine://pak_test/broken.json' is not valid JSON: ") &&
            Catch::Matchers::ContainsSubstring("line 2")
    );
    CHECK_FALSE(Vfs.FindLooseFile("engine://pak_test/a.scene.json").has_value());

    CHECK(Vfs.FindFileSizeBytes("engine://pak_test/notes.txt") == 10u);

    std::array<u8, 8> Buffer{};
    const plana::core::Result<usize> Middle = Vfs.ReadRange("engine://pak_test/notes.txt", 2, 3, Buffer);
    REQUIRE(Middle);
    CHECK(std::string(Buffer.begin(), Buffer.begin() + static_cast<std::ptrdiff_t>(*Middle)) == "234");
    const plana::core::Result<usize> Tail = Vfs.ReadRange("engine://pak_test/notes.txt", 7, 8, Buffer);
    REQUIRE(Tail);
    CHECK(std::string(Buffer.begin(), Buffer.begin() + static_cast<std::ptrdiff_t>(*Tail)) == "789");
    CHECK_FALSE(Vfs.ReadRange("engine://pak_test/notes.txt", 11, 1, Buffer));

    CHECK(
        Vfs.ListFiles("engine://pak_test", ".scene.json") == std::vector<std::string>{"engine://pak_test/a.scene.json"}
    );
    CHECK(
        Vfs.ListFiles("engine://pak_test", ".scene.json", true) ==
        std::vector<std::string>{"engine://pak_test/a.scene.json", "engine://pak_test/deep/b.scene.json"}
    );

    const std::filesystem::path Loose = Root / "loose";
    WriteTestFile(Loose / "pak_test" / "a.scene.json", "{\"loose\":true}");
    Vfs.MountDirectory("engine", Loose.generic_string(), 300);
    CHECK(plana::test::ValueOf(Vfs.ReadText("engine://pak_test/a.scene.json")) == "{\"loose\":true}");

    std::filesystem::remove_all(Root, Ec);
}

TEST_CASE("A .pak is refused when it is damaged or two sources give one path", "[platform][vfs][pak]") {
    const std::filesystem::path Root = plana::test::MakeUniqueTemporaryPath("plana_pak_refuse_test");
    std::error_code Ec;
    std::filesystem::remove_all(Root, Ec);
    WriteTestFile(Root / "first" / "same.txt", "first");
    WriteTestFile(Root / "second" / "same.txt", "second");

    const std::vector<plana::platform::PakSource> Clashing{
        {.Alias = "engine", .Directory = (Root / "first").generic_string()},
        {.Alias = "engine", .Directory = (Root / "second").generic_string()},
    };
    CHECK_FALSE(plana::platform::WritePakFile((Root / "clash.pak").generic_string(), Clashing));
    const std::vector<plana::platform::PakSource> Missing{
        {.Alias = "engine", .Directory = (Root / "missing").generic_string()},
    };
    CHECK_FALSE(plana::platform::WritePakFile((Root / "missing.pak").generic_string(), Missing));

    const std::string PakPath = (Root / "good.pak").generic_string();
    REQUIRE(plana::platform::WritePakFile(PakPath, std::vector(Clashing.begin(), Clashing.begin() + 1)));
    REQUIRE(plana::platform::ReadPakIndex(PakPath));

    const std::filesystem::path Truncated = Root / "truncated.pak";
    std::filesystem::copy_file(PakPath, Truncated, Ec);
    std::filesystem::resize_file(Truncated, std::filesystem::file_size(Truncated) - 2u, Ec);
    REQUIRE_FALSE(Ec);
    CHECK_FALSE(plana::platform::ReadPakIndex(Truncated.generic_string()));

    WriteTestFile(Root / "not_a.pak", "this is not a pak file at all");
    plana::platform::VirtualFileSystem Vfs;
    Vfs.Initialize();
    CHECK_FALSE(Vfs.MountPak((Root / "not_a.pak").generic_string()));
    CHECK_FALSE(Vfs.MountPak((Root / "absent.pak").generic_string()));

    std::filesystem::remove_all(Root, Ec);
}

TEST_CASE("VFS reads say which file failed and why", "[platform][vfs]") {
    const plana::test::ScopedTemporaryDirectory Root("plana_vfs_read_errors");
    WriteTestFile(Root.Path / "empty.txt", "");
    WriteTestFile(Root.Path / "ten.txt", "0123456789");
    plana::platform::VirtualFileSystem Vfs;
    Vfs.Initialize({.CustomContentRoot = Root.Path.generic_string()});

    CHECK(plana::test::ValueOf(Vfs.ReadText("engine://empty.txt")).empty());
    const plana::core::Result<std::string> Missing = Vfs.ReadText("engine://absent.txt");
    REQUIRE_FALSE(Missing);
    CHECK(Missing.error().Code == plana::core::ErrorCode::NotFound);
    CHECK(Missing.error().Message == "'engine://absent.txt': file not found");

    std::array<u8, 2> Small{};
    const plana::core::Result<usize> TooSmall = Vfs.ReadRange("engine://ten.txt", 0, 4, Small);
    REQUIRE_FALSE(TooSmall);
    CHECK(TooSmall.error().Message.find("smaller than the 4 asked for") != std::string::npos);
    const plana::core::Result<usize> PastEnd = Vfs.ReadRange("engine://ten.txt", 11, 1, Small);
    REQUIRE_FALSE(PastEnd);
    CHECK(PastEnd.error().Message.find("past the end") != std::string::npos);
    CHECK(Vfs.ReadRange("engine://absent.txt", 0, 1, Small).error().Code == plana::core::ErrorCode::NotFound);
}

TEST_CASE("A file in a writable mount tells when it was written and can be removed", "[platform][vfs]") {
    using namespace plana;
    const test::ScopedTemporaryDirectory Folder("plana_vfs_remove");
    platform::VirtualFileSystem Vfs;
    Vfs.Initialize();
    Vfs.MountDirectory("notes", Folder.Path.generic_string(), 300, true);
    CHECK_FALSE(Vfs.FindWriteTimeUnixSec("notes://a.txt").has_value());
    REQUIRE(Vfs.WriteTextAtomic("notes://a.txt", "text"));
    const i64 NowSec =
        std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    const i64 WrittenSec = test::ValueOf(Vfs.FindWriteTimeUnixSec("notes://a.txt"));
    CHECK(WrittenSec <= NowSec + 2);
    CHECK(WrittenSec >= NowSec - 60);

    REQUIRE(Vfs.RemoveFile("notes://a.txt"));
    CHECK_FALSE(Vfs.Exists("notes://a.txt"));
    const core::Result<void> Again = Vfs.RemoveFile("notes://a.txt");
    REQUIRE_FALSE(Again);
    CHECK(Again.error().Code == core::ErrorCode::NotFound);
    const core::Result<void> NoMount = Vfs.RemoveFile("nowhere://a.txt");
    REQUIRE_FALSE(NoMount);
    CHECK(NoMount.error().Code == core::ErrorCode::Refused);
}
