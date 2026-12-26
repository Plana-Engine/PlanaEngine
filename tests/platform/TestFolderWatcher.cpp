#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <functional>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <vector>

#include "TestTemporaryPath.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/FileWatcher.h"
#include "plana/platform/FolderWatcher.h"

namespace {

using plana::platform::FileWatcher;
using plana::platform::FolderChanges;
using plana::platform::FolderWatcher;

void WriteText(const std::filesystem::path& File, std::string_view Text) {
    std::ofstream(File, std::ios::binary | std::ios::trunc) << Text;
}

// The operating system may tell a little later than the write returns.
[[nodiscard]] bool HappensSoon(const std::function<bool()>& Happened) {
    const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
    while (!Happened()) {
        if (std::chrono::steady_clock::now() > Deadline) {
            return false;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

[[nodiscard]] bool TellsOf(FolderWatcher& Watcher, const std::filesystem::path& File) {
    return HappensSoon([&] {
        const FolderChanges Changes = Watcher.TakeChanges();
        return Changes.AnyFile || std::ranges::contains(Changes.Files, File.lexically_normal());
    });
}

}  // namespace

TEST_CASE("A watched folder tells of files written, renamed and removed at any depth", "[platform]") {
    const plana::test::ScopedTemporaryDirectory Temporary("plana_folder_watcher");
    const std::filesystem::path Below = Temporary.Path / "a" / "b";
    std::filesystem::create_directories(Below);
    WriteText(Temporary.Path / "old.json", "{}");

    FolderWatcher Watcher;
    CHECK_FALSE(Watcher.IsWatching(Below / "new.json"));
    Watcher.Watch(Temporary.Path);
    CHECK(Watcher.IsWatching(Below / "new.json"));
    CHECK_FALSE(Watcher.IsWatching(Temporary.Path));
    CHECK_FALSE(Watcher.IsWatching(Temporary.Path.parent_path() / "other.json"));
    CHECK(Watcher.TakeChanges().IsEmpty());

    WriteText(Below / "new.json", "{}");
    CHECK(TellsOf(Watcher, Below / "new.json"));

    // Editors save to another file and rename it over the old one.
    WriteText(Temporary.Path / "old.json.tmp", "[]");
    std::filesystem::rename(Temporary.Path / "old.json.tmp", Temporary.Path / "old.json");
    CHECK(TellsOf(Watcher, Temporary.Path / "old.json"));

    std::filesystem::remove(Below / "new.json");
    CHECK(TellsOf(Watcher, Below / "new.json"));

    const std::filesystem::path Added = Temporary.Path / "added";
    std::filesystem::create_directory(Added);
    CHECK(TellsOf(Watcher, Added));
    WriteText(Added / "inside.json", "{}");
    CHECK(TellsOf(Watcher, Added / "inside.json"));

    Watcher.Clear();
    WriteText(Below / "new.json", "{}");
    CHECK(Watcher.TakeChanges().IsEmpty());
}

TEST_CASE("A folder is not told of a file before its writer closed it", "[platform]") {
    const plana::test::ScopedTemporaryDirectory Temporary("plana_folder_watcher_open");
    const std::filesystem::path File = Temporary.Path / "big.bin";
    FolderWatcher Watcher;
    Watcher.Watch(Temporary.Path);

    std::ofstream Writer(File, std::ios::binary);
    Writer << "first half" << std::flush;
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(Watcher.TakeChanges().IsEmpty());
    Writer << "second half";
    Writer.close();
    CHECK(TellsOf(Watcher, File));
}

TEST_CASE("A watched file's change is found without reading the files that did not change", "[platform]") {
    const plana::test::ScopedTemporaryDirectory Temporary("plana_file_watcher_notices");
    FileWatcher Watcher;
    for (const std::string_view Name : {"a.json", "b.json"}) {
        WriteText(Temporary.Path / Name, "1");
        REQUIRE(Watcher.WatchFile(Name, plana::platform::PathToUtf8(Temporary.Path / Name)));
    }
    CHECK(Watcher.PollChanges(false).empty());

    // Same size and same time stamp: only the operating system's notice shows that it changed.
    std::error_code Ec;
    const auto Stamp = std::filesystem::last_write_time(Temporary.Path / "b.json", Ec);
    WriteText(Temporary.Path / "b.json", "2");
    std::filesystem::last_write_time(Temporary.Path / "b.json", Stamp, Ec);

    std::vector<plana::platform::WatchedFileEvent> Events;
    REQUIRE(HappensSoon([&] {
        Events = Watcher.PollChanges(false);
        return !Events.empty();
    }));
    REQUIRE(Events.size() == 1u);
    CHECK(Events.front().LogicalPath == "b.json");
    CHECK(Events.front().Content == "2");
}
