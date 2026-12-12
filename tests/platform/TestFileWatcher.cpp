#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>

#include "TestResult.h"
#include "TestTemporaryPath.h"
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
