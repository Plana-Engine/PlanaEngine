#include <array>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "TestTemporaryPath.h"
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
    WriteTestFile(Content / "pak_test_local" / "secret.txt", "local only");
    WriteTestFile(Cooked / "pak_test_asset.passet", "cooked bytes");

    const std::vector<plana::platform::PakSource> Sources{
        {.Alias = "engine", .Directory = Content.generic_string(), .SkipFolders = {"pak_test_local"}},
        {.Alias = "cooked", .Directory = Cooked.generic_string()},
    };
    const std::string PakPath = (Root / "test.pak").generic_string();
    REQUIRE(plana::platform::WritePakFile(PakPath, Sources));
    // The packed folders are gone, so every read below comes from the .pak.
    std::filesystem::remove_all(Content, Ec);
    std::filesystem::remove_all(Cooked, Ec);

    plana::platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize());
    REQUIRE(Vfs.MountPak(PakPath, 200));

    std::string Text;
    REQUIRE(Vfs.ReadText("engine://pak_test/a.scene.json", Text));
    CHECK(Text == "{\"a\":1}");
    std::vector<u8> Bytes;
    REQUIRE(Vfs.ReadBytes("cooked/pak_test_asset.passet", Bytes));
    CHECK(std::string(Bytes.begin(), Bytes.end()) == "cooked bytes");
    CHECK(Vfs.Exists("cooked://pak_test_asset.passet"));
    CHECK_FALSE(Vfs.Exists("engine://pak_test_local/secret.txt"));
    CHECK_FALSE(Vfs.Exists("engine://pak_test/missing.txt"));
    // A file inside a .pak has no loose file to name.
    CHECK(Vfs.ResolveReadPath("engine://pak_test/a.scene.json").empty());

    u64 SizeBytes = 0;
    REQUIRE(Vfs.GetFileSize("engine://pak_test/notes.txt", SizeBytes));
    CHECK(SizeBytes == 10u);

    // Range reads stay inside the file: one in the middle, one cut at the file's end, one past it.
    std::array<u8, 8> Buffer{};
    usize BytesRead = 0;
    REQUIRE(Vfs.ReadRange("engine://pak_test/notes.txt", 2, 3, Buffer, BytesRead));
    CHECK(std::string(Buffer.begin(), Buffer.begin() + static_cast<std::ptrdiff_t>(BytesRead)) == "234");
    REQUIRE(Vfs.ReadRange("engine://pak_test/notes.txt", 7, 8, Buffer, BytesRead));
    CHECK(std::string(Buffer.begin(), Buffer.begin() + static_cast<std::ptrdiff_t>(BytesRead)) == "789");
    CHECK_FALSE(Vfs.ReadRange("engine://pak_test/notes.txt", 11, 1, Buffer, BytesRead));

    CHECK(
        Vfs.ListFiles("engine://pak_test", ".scene.json") == std::vector<std::string>{"engine://pak_test/a.scene.json"}
    );
    CHECK(
        Vfs.ListFiles("engine://pak_test", ".scene.json", true) ==
        std::vector<std::string>{"engine://pak_test/a.scene.json", "engine://pak_test/deep/b.scene.json"}
    );

    // A loose folder mounted above the .pak wins, as between folders.
    const std::filesystem::path Loose = Root / "loose";
    WriteTestFile(Loose / "pak_test" / "a.scene.json", "{\"loose\":true}");
    REQUIRE(Vfs.MountDirectory("engine", Loose.generic_string(), 300));
    REQUIRE(Vfs.ReadText("engine://pak_test/a.scene.json", Text));
    CHECK(Text == "{\"loose\":true}");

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

    // Cut off the end of the index: the .pak no longer reads.
    const std::filesystem::path Truncated = Root / "truncated.pak";
    std::filesystem::copy_file(PakPath, Truncated, Ec);
    std::filesystem::resize_file(Truncated, std::filesystem::file_size(Truncated) - 2u, Ec);
    REQUIRE_FALSE(Ec);
    CHECK_FALSE(plana::platform::ReadPakIndex(Truncated.generic_string()));

    WriteTestFile(Root / "not_a.pak", "this is not a pak file at all");
    plana::platform::VirtualFileSystem Vfs;
    REQUIRE(Vfs.Initialize());
    CHECK_FALSE(Vfs.MountPak((Root / "not_a.pak").generic_string()));
    CHECK_FALSE(Vfs.MountPak((Root / "absent.pak").generic_string()));

    std::filesystem::remove_all(Root, Ec);
}
