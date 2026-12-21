#include <array>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <utility>
#include <vector>

#include "TestResult.h"
#include "TestTemporaryPath.h"
#include "plana/core/ByteIo.h"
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
    CHECK(Headless.TakeTextInput().Typed.empty());

    Headless.SetTextInput(true, plana::core::Vec2{0.0f, 0.0f}, plana::core::Vec2{10.0f, 10.0f});
    Headless.InjectTextInput("sun");
    Headless.InjectTextInput("light");
    CHECK(Headless.TakeTextInput().Typed == "sunlight");
    CHECK(Headless.TakeTextInput().Typed.empty());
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
