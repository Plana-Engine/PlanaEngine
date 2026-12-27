#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <format>
#include <fstream>
#include <ios>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/launcher/LauncherSession.h"
#include "plana/launcher/ReleaseManifest.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Process.h"

#if !defined(_WIN32)
namespace {

using namespace plana;
using launcher::LauncherPhase;
using launcher::LauncherState;
using launcher::PageContext;
using launcher::PageMode;
using launcher::ReleaseManifest;
namespace fs = std::filesystem;

std::string FindBrowser() {
    for (const std::string_view Name : {"google-chrome", "chromium", "chromium-browser"}) {
        if (std::string Path = platform::FindExecutableOnPath(Name); !Path.empty()) {
            return Path;
        }
    }
    return {};
}

std::string ReadText(const fs::path& Path) {
    std::ifstream File(Path, std::ios::binary);
    return {std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()};
}

void InsertBefore(std::string& Text, std::string_view Place, std::string_view Added) {
    const usize Position = Text.find(Place);
    REQUIRE(Position != std::string::npos);
    Text.insert(Position, Added);
}

// Opens the launcher's page in a browser, sends it the states and returns the report of launcher_page_probe.js.
core::Json DrawPage(const std::string& Browser, const core::Json& States) {
    const test::ScopedTemporaryDirectory Folder("launcher_page");
    const fs::path Page = fs::path(PLANA_TEST_LAUNCHER_PAGE_DIR);
    std::string Html = ReadText(Page / "index.html");
    InsertBefore(Html, "<meta", std::format("<base href=\"file://{}/\">", platform::PathToUtf8(Page)));
    InsertBefore(
        Html,
        "<script src=\"launcher.js\">",
        std::format(
            "<script>const STATES = {};</script><script src=\"file://{}\"></script>",
            core::ToCompactJsonText(States),
            PLANA_TEST_LAUNCHER_PAGE_PROBE
        )
    );
    const std::string Document = platform::PathToUtf8(Folder.Path / "page.html");
    std::ofstream(Document, std::ios::binary) << Html;

    const platform::FinishedProcess Finished = test::ValueOf(
        platform::RunProcess(
            {.ExecutablePath = Browser,
             .Arguments =
                 {"--headless",
                  "--no-sandbox",
                  "--disable-gpu",
                  "--disable-background-networking",
                  "--user-data-dir=" + platform::PathToUtf8(Folder.Path / "profile"),
                  "--virtual-time-budget=5000",
                  "--dump-dom",
                  "file://" + Document}},
            platform::PathToUtf8(Folder.Path)
        )
    );
    std::string Output;
    for (const std::string& Line : Finished.OutputLines) {
        Output += Line;
    }
    const usize Start = Output.find("<pre>");
    const usize End = Output.find("</pre>");
    INFO(Output.substr(0, 2000));
    REQUIRE(Start != std::string::npos);
    REQUIRE(End != std::string::npos);
    return test::ValueOf(core::Json::Parse(Output.substr(Start + 5, End - Start - 5)));
}

ReleaseManifest MakeRelease(std::string Version) {
    ReleaseManifest Manifest;
    Manifest.Version = std::move(Version);
    Manifest.ReleaseDate = "2030-01-02";
    Manifest.Title = "News " + Manifest.Version;
    Manifest.Notes = {"first", "second"};
    Manifest.Products = {
        {.Name = "editor", .DisplayName = "Editor", .Description = "Makes games", .Executable = "plana.exe"},
        {.Name = "showcase_ui",
         .DisplayName = "UI",
         .Description = "Shows menus",
         .Executable = "game.exe",
         .IsGame = true,
         .Packs = {"ui"}},
    };
    Manifest.Packs = {{.Name = "ui", .Archive = {.Size = 5}}};
    return Manifest;
}

}  // namespace

TEST_CASE("The launcher's page draws every state the launcher sends", "[launcher]") {
    const std::string Browser = FindBrowser();
    if (Browser.empty()) {
        // GitHub's runners have Chrome.
        REQUIRE(platform::ReadEnvironmentVariable("CI").empty());
        SKIP("No Chrome or Chromium on PATH");
    }
    const ReleaseManifest Newest = MakeRelease("2");
    const ReleaseManifest Older = MakeRelease("1");
    core::Json States = core::Json::MakeArray();
    const auto Send = [&States](const LauncherState& State, const PageContext& Context) {
        States.PushBack(launcher::ToPageJson(State, Context));
    };
    Send({.Phase = LauncherPhase::Checking}, {.Mode = PageMode::Install});
    Send({.Phase = LauncherPhase::NotInstalled, .Latest = Newest}, {.Mode = PageMode::Install, .FreeBytes = 100});
    Send(
        {.Phase = LauncherPhase::Downloading,
         .Latest = Newest,
         .DownloadedBytes = 1,
         .DownloadBytes = 2,
         .BytesPerSecond = 1.0},
        {}
    );
    Send({.Phase = LauncherPhase::Ready, .InstalledVersion = "2", .Latest = Newest, .Installed = Newest}, {});
    Send(
        {.Phase = LauncherPhase::UpdateAvailable,
         .InstalledVersion = "1",
         .Latest = Newest,
         .Installed = Older,
         .KeptChangeCount = 1},
        {}
    );
    Send(
        {.Phase = LauncherPhase::Ready,
         .IsOffline = true,
         .InstalledVersion = "1",
         .Installed = Older,
         .Failure = core::Error{.Code = core::ErrorCode::NotFound, .Message = "no network"}},
        {}
    );
    Send({.Phase = LauncherPhase::Ready, .Installed = Older}, {.StartError = "no such file"});
    Send(
        {.Phase = LauncherPhase::Ready, .Installed = Older},
        {.IsGraphicsUnsupported = true, .GraphicsAdapter = "GPU"}
    );
    Send({.Phase = LauncherPhase::Uninstalled}, {.Mode = PageMode::Uninstall});
    Send({.Phase = LauncherPhase::Uninstalling}, {.Mode = PageMode::Uninstall});

    const core::Json Report = DrawPage(Browser, States);
    INFO(core::ToCompactJsonText(Report));
    CHECK(Report["Errors"].IsEmpty());
    CHECK(Report["UnknownNames"].IsEmpty());
    CHECK(Report["Actions"] == core::Json(std::vector<std::string>{"loaded", "drawn"}));
    REQUIRE(Report["Drawn"].Size() == States.Size());
    for (usize Index = 0; Index + 1 < States.Size(); ++Index) {
        INFO(Index);
        CHECK_FALSE(Report["Drawn"][Index]["main-button"] == core::Json(""));
    }
    CHECK(Report["Drawn"][States.Size() - 1]["main-button"] == core::Json(""));
    const core::Json& Ready = Report["Drawn"][3];
    CHECK(Ready["product-title"] == core::Json("Editor"));
    CHECK(Ready["product-description"] == core::Json("Makes games"));
    CHECK(Ready["news-title"] == core::Json("News 2"));
}
#endif
