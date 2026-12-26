#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "TestResult.h"
#include "TestTemporaryPath.h"
#include "plana/core/Types.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/FileWatcher.h"

TEST_CASE("FileWatcher says why it cannot watch a file", "[platform]") {
    const plana::test::ScopedTemporaryDirectory Temporary("plana_file_watcher_reasons");
    plana::platform::FileWatcher Watcher;
    const std::string Folder = plana::platform::PathToUtf8(Temporary.Path);
    const std::string Missing = plana::platform::PathToUtf8(Temporary.Path / "missing.json");

    CHECK(
        plana::test::FailureMessage(Watcher.WatchFile("", Folder)) ==
        "a watched file needs a logical and a physical path"
    );
    CHECK(
        plana::test::FailureMessage(Watcher.WatchFile("engine://missing.json", Missing)) ==
        "'" + Missing + "' is not a file"
    );
    CHECK(
        plana::test::FailureMessage(Watcher.WatchFile("engine://folder", Folder)) == "'" + Folder + "' is not a file"
    );
    CHECK(Watcher.GetWatchedCount() == 0u);

    const std::filesystem::path File = Temporary.Path / "present.json";
    std::ofstream(File) << "{}";
    REQUIRE(Watcher.WatchFile("engine://present.json", plana::platform::PathToUtf8(File)));
    CHECK(Watcher.GetWatchedCount() == 1u);
}

TEST_CASE("FileWatcher tells once that a file is gone, and again when it is back", "[platform]") {
    const plana::test::ScopedTemporaryDirectory Temporary("plana_file_watcher_removed");
    const std::filesystem::path File = Temporary.Path / "level.json";
    std::ofstream(File) << "{}";
    plana::platform::FileWatcher Watcher;
    REQUIRE(Watcher.WatchFile("engine://level.json", plana::platform::PathToUtf8(File)));
    CHECK(Watcher.PollChanges().empty());

    // A program that saves by replacing the file leaves none for a moment.
    std::filesystem::remove(File);
    CHECK(Watcher.PollChanges().empty());
    std::ofstream(File) << "{}";
    CHECK(Watcher.PollChanges().empty());

    std::filesystem::remove(File);
    plana::usize RemovedCount = 0;
    for (plana::u32 Poll = 0; Poll < 10u; ++Poll) {
        for (const plana::platform::WatchedFileEvent& Event : Watcher.PollChanges()) {
            CHECK(Event.LogicalPath == "engine://level.json");
            CHECK(Event.Removed);
            ++RemovedCount;
        }
    }
    CHECK(RemovedCount == 1u);

    std::ofstream(File) << "{}";
    const std::vector<plana::platform::WatchedFileEvent> Back = Watcher.PollChanges();
    REQUIRE(Back.size() == 1u);
    CHECK_FALSE(Back.front().Removed);
    CHECK(Watcher.PollChanges().empty());
}
