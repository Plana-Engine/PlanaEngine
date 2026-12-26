#include <array>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "TestResult.h"
#include "TestTemporaryPath.h"
#include "plana/core/ByteIo.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Platform.h"

TEST_CASE("Atomic file writes say which step failed", "[platform][file]") {
    plana::test::ScopedTemporaryDirectory Temporary("plana_file_utility_errors");
    const std::string Text = "text";

    std::ofstream(Temporary.Path / "file") << "not a folder";
    const std::filesystem::path UnderFile = Temporary.Path / "file" / "target.txt";
    CHECK(
        plana::test::FailureMessage(plana::platform::WriteFileAtomic(UnderFile, plana::core::TextBytes(Text)))
            .ends_with("cannot be created")
    );

    const std::filesystem::path Folder = Temporary.Path / "folder";
    std::filesystem::create_directories(Folder);
    std::ofstream(Folder / "inside.txt") << "kept";
    const std::string Message =
        plana::test::FailureMessage(plana::platform::WriteFileAtomic(Folder, plana::core::TextBytes(Text)));
    CHECK(Message.starts_with("'" + plana::platform::PathToUtf8(Folder) + "' cannot be replaced: "));
    CHECK(std::filesystem::is_directory(Folder));
    CHECK(std::filesystem::exists(Folder / "inside.txt"));

    const std::filesystem::path EmptyFolder = Temporary.Path / "empty_folder";
    std::filesystem::create_directories(EmptyFolder);
    CHECK_FALSE(plana::platform::WriteFileAtomic(EmptyFolder, plana::core::TextBytes(Text)));
    CHECK(std::filesystem::is_directory(EmptyFolder));
}

TEST_CASE("A file only its owner reads and an addition to a file say when they fail", "[platform][file]") {
    plana::test::ScopedTemporaryDirectory Temporary("plana_file_owner");
    const std::filesystem::path File = Temporary.Path / "secret";
    REQUIRE(plana::platform::WriteFileAtomic(File, plana::core::TextBytes("ab"), plana::platform::FileReaders::Owner));
#if !defined(_WIN32)
    CHECK(
        std::filesystem::status(File).permissions() ==
        (std::filesystem::perms::owner_read | std::filesystem::perms::owner_write)
    );
#endif
    REQUIRE(plana::platform::AppendToFile(File, plana::core::TextBytes("c")));
    CHECK(*plana::platform::ReadFileText(File) == "abc");
    CHECK_FALSE(plana::platform::AppendToFile(Temporary.Path, plana::core::TextBytes("c")));
}

TEST_CASE("Reading a file returns its exact bytes or says why it cannot", "[platform][file]") {
    plana::test::ScopedTemporaryDirectory Temporary("plana_file_read");
    const std::vector<plana::u8> Bytes = {0x00, 0x0D, 0x0A, 0x1A, 0xFF};
    REQUIRE(plana::platform::WriteFileAtomic(Temporary.Path / "bytes", Bytes));
    std::ofstream(Temporary.Path / "empty").close();

    const plana::core::Result<std::vector<plana::u8>> Read = plana::platform::ReadFileBytes(Temporary.Path / "bytes");
    REQUIRE(Read);
    CHECK(*Read == Bytes);
    const plana::core::Result<std::vector<plana::u8>> Empty = plana::platform::ReadFileBytes(Temporary.Path / "empty");
    REQUIRE(Empty);
    CHECK(Empty->empty());
    REQUIRE(plana::platform::ReadFileText(Temporary.Path / "bytes"));
    CHECK(*plana::platform::ReadFileText(Temporary.Path / "bytes") == std::string(Bytes.begin(), Bytes.end()));

    CHECK(
        plana::test::FailureMessage(plana::platform::ReadFileBytes(Temporary.Path / "missing"))
            .ends_with("cannot be opened")
    );
    CHECK(plana::platform::ReadFileBytes(Temporary.Path / "missing").error().Code == plana::core::ErrorCode::NotFound);
    REQUIRE_FALSE(plana::platform::ReadFileBytes(Temporary.Path));
    CHECK(plana::platform::ReadFileBytes(Temporary.Path).error().Code == plana::core::ErrorCode::IoFailed);
}

TEST_CASE("A file name time stamp sorts by time", "[platform][file]") {
    const std::string Stamp = plana::platform::LocalTimeStampForFileName();
    REQUIRE(Stamp.size() == std::string("YYYYMMDD_HHMMSS").size());
    CHECK(Stamp[8] == '_');
    CHECK(Stamp.find_first_not_of("0123456789_") == std::string::npos);
    CHECK(Stamp <= plana::platform::LocalTimeStampForFileName());
}

TEST_CASE("An exclusive file lock lets one holder in at a time", "[platform][file]") {
    using plana::platform::ExclusiveFileLock;
    plana::test::ScopedTemporaryDirectory Temporary("plana_file_lock");
    const std::filesystem::path Path = Temporary.Path / "folder" / "held.lock";

    {
        plana::core::Result<ExclusiveFileLock> First = ExclusiveFileLock::TryAcquire(Path);
        REQUIRE(First);
        const plana::core::Result<ExclusiveFileLock> Second = ExclusiveFileLock::TryAcquire(Path);
        REQUIRE_FALSE(Second);
        CHECK(Second.error().Code == plana::core::ErrorCode::Refused);

        const ExclusiveFileLock Moved(std::move(*First));
        CHECK_FALSE(ExclusiveFileLock::TryAcquire(Path));
    }
    CHECK(ExclusiveFileLock::TryAcquire(Path));
}

TEST_CASE("Everyone who waits for an exclusive file lock gets it", "[platform][file]") {
    using plana::platform::ExclusiveFileLock;
    plana::test::ScopedTemporaryDirectory Temporary("plana_file_lock_wait");
    const std::filesystem::path Path = Temporary.Path / "held.lock";

    std::atomic<plana::i32> InsideCount = 0;
    std::atomic<plana::i32> OverlapCount = 0;
    std::atomic<plana::i32> FailureCount = 0;
    {
        plana::core::Result<ExclusiveFileLock> Held = ExclusiveFileLock::TryAcquire(Path);
        REQUIRE(Held);
        constexpr plana::usize WaitingCount = 8;
        std::vector<std::jthread> Waiting;
        Waiting.reserve(WaitingCount);
        const ExclusiveFileLock Released(std::move(*Held));
        for (plana::usize Index = 0; Index < WaitingCount; ++Index) {
            Waiting.emplace_back([&] {
                for (plana::i32 Turn = 0; Turn < 50; ++Turn) {
                    const plana::core::Result<ExclusiveFileLock> Lock = ExclusiveFileLock::Acquire(Path);
                    if (!Lock) {
                        ++FailureCount;
                        continue;
                    }
                    if (++InsideCount != 1) {
                        ++OverlapCount;
                    }
                    --InsideCount;
                }
            });
        }
        CHECK(InsideCount == 0);
    }
    CHECK(OverlapCount == 0);
    CHECK(FailureCount == 0);
}

TEST_CASE("A headless platform says why it has no clipboard", "[platform]") {
    const std::array<plana::u8, 16> Rgba{};
    plana::platform::Platform Headless;
    REQUIRE(Headless.Initialize(plana::platform::PlatformConfig{}));
#if defined(PLANA_HEADLESS_ONLY)
    CHECK(
        plana::test::FailureMessage(Headless.CopyImageToClipboard(2, 2, Rgba)) ==
        "this build has no window or clipboard"
    );
#else
    CHECK(
        plana::test::FailureMessage(Headless.CopyImageToClipboard(2, 2, Rgba)) ==
        "the clipboard is reached only in window mode"
    );
#endif
    Headless.Shutdown();
}

TEST_CASE("A headless platform always has the window focus", "[platform]") {
    plana::platform::Platform Headless;
    REQUIRE(Headless.Initialize(plana::platform::PlatformConfig{}));
    CHECK(Headless.HasWindowFocus());
    Headless.Shutdown();
}

TEST_CASE("Injected text reaches TakeTextInput only while text input is on", "[platform]") {
    plana::platform::Platform Headless;
    REQUIRE(Headless.Initialize(plana::platform::PlatformConfig{}));
    Headless.InjectTextInput("ignored");
    CHECK(Headless.TakeTextInput().Edits.empty());

    Headless.SetTextInput(plana::platform::TextInputState{.On = true, .AreaSizePixels = {10.0f, 10.0f}});
    Headless.InjectTextInput("sun");
    Headless.InjectTextInput("light");
    const plana::platform::TextInputFrame Typed = Headless.TakeTextInput();
    REQUIRE(Typed.Edits.size() == 1u);
    CHECK(Typed.Edits[0].Typed == "sunlight");
    CHECK(Headless.TakeTextInput().Edits.empty());

    // What follows Enter waits, because Enter may send the text or leave the field.
    Headless.InjectTextInput("a");
    Headless.InjectTextEditKey(plana::platform::KeyCode::Backspace);
    Headless.InjectTextInput("b");
    Headless.InjectTextEditKey(plana::platform::KeyCode::Enter);
    Headless.InjectTextInput("c");
    CHECK(Headless.TakeTextInput().Edits.size() == 4u);
    CHECK(Headless.TakeTextInput().Edits.size() == 1u);

    Headless.InjectTextInput("stale");
    Headless.SetTextInput(plana::platform::TextInputState{.On = true, .DropComposition = true});
    CHECK(Headless.TakeTextInput().Edits.empty());
    Headless.Shutdown();
}

TEST_CASE("Files given to the window reach TakeOpenedFiles once, oldest first", "[platform]") {
    plana::platform::Platform Headless;
    REQUIRE(Headless.Initialize(plana::platform::PlatformConfig{}));
    CHECK(Headless.TakeOpenedFiles().empty());
    Headless.InjectOpenedFile("/art/rock.glb");
    Headless.InjectOpenedFile("/art/grass.png");
    CHECK(Headless.TakeOpenedFiles() == std::vector<std::string>{"/art/rock.glb", "/art/grass.png"});
    CHECK(Headless.TakeOpenedFiles().empty());
    // Without a window there is no dialog to pick files with.
    CHECK_FALSE(Headless.ShowOpenFileDialog("Models", "glb"));
    Headless.Shutdown();
}

#if !defined(_WIN32)
TEST_CASE("A link to nothing does not hide the other files of a folder", "[platform][file]") {
    plana::test::ScopedTemporaryDirectory Temporary("plana_list_files");
    for (const char* const Name : {"a.json", "b.json", "c.json", "d.json"}) {
        std::ofstream(Temporary.Path / Name) << "{}";
        std::filesystem::create_symlink(Temporary.Path / "missing", Temporary.Path / (std::string("link_") + Name));
    }
    plana::platform::VirtualFileSystem Vfs;
    plana::platform::VfsConfig Config{};
    Config.GameContentRoot = Temporary.Path.string();
    Vfs.Initialize(Config);
    CHECK(Vfs.ListFiles("game://", ".json", true).size() == 4u);
    CHECK(Vfs.ListFiles("game://", ".json", false).size() == 4u);
}
#endif
