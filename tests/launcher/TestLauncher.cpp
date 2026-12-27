#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/launcher/Installation.h"
#include "plana/launcher/LauncherSession.h"
#include "plana/launcher/ReleaseManifest.h"
#include "plana/launcher/ReleaseSignature.h"
#include "plana/launcher/ReleaseSource.h"
#include "plana/platform/ChildProcess.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Process.h"
#include "plana/platform/Sha256.h"

namespace {

using namespace plana;
using launcher::LauncherPhase;
using launcher::LauncherSession;
using launcher::ReleaseAsset;
using launcher::ReleaseManifest;
using launcher::ReleasePack;
namespace fs = std::filesystem;

void WriteText(const fs::path& Path, std::string_view Text) {
    fs::create_directories(Path.parent_path());
    std::ofstream(Path, std::ios::binary) << Text;
}

std::string ReadText(const fs::path& Path) {
    std::ifstream File(Path, std::ios::binary);
    return {std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>()};
}

std::string TarPath() {
#if defined(_WIN32)
    return platform::ReadEnvironmentVariable("SystemRoot") + "\\System32\\tar.exe";
#else
    return platform::FindExecutableOnPath("tar");
#endif
}

using TextByPath = std::map<std::string, std::string>;

// Releases in a folder, as GitHub serves them.
class FolderReleaseSource final : public launcher::IReleaseSource {
public:
    explicit FolderReleaseSource(fs::path InFolder)
        : Folder(std::move(InFolder)) {}

    core::Result<std::string> FetchLatestManifest() override {
        if (IsOffline) {
            return core::Fail(core::ErrorCode::NotFound, "no network");
        }
        return launcher::WriteReleaseManifest(Latest);
    }

    core::Result<void> Download(
        const ReleaseAsset& Asset,
        const fs::path& Destination,
        const std::function<void(u64)>& OnBytes,
        const std::stop_token& Stop
    ) override {
        std::string Text = ReadText(Folder / Asset.FileName);
        std::error_code Error;
        const usize Present = fs::file_size(Destination, Error);
        const usize Start = Error ? 0U : Present;
        std::ofstream Out(Destination, std::ios::binary | std::ios::app);
        const usize Half = Start + (Text.size() - Start) / 2;
        Out << Text.substr(Start, Half - Start);
        OnBytes(Half - Start);
        if (IsStoppedHalfway || Stop.stop_requested()) {
            return core::Fail(core::ErrorCode::Cancelled, "stopped");
        }
        if (IsDamaging) {
            Text.back() = static_cast<char>(Text.back() + 1);
        }
        Out << Text.substr(Half);
        OnBytes(Text.size() - Half);
        Downloaded.push_back(Asset.FileName);
        return {};
    }

    void AddPack(ReleaseManifest& Manifest, const std::string& Name, const TextByPath& Files) const {
        const fs::path Content = Folder / "content" / (Name + Manifest.Version);
        ReleasePack Pack{.Name = Name};
        for (const auto& [Path, Text] : Files) {
            WriteText(Content / Path, Text);
            Pack.Files.push_back(
                {.Path = Path, .Size = Text.size(), .Sha256 = test::ValueOf(platform::Sha256HexOfFile(Content / Path))}
            );
        }
        const std::string FileName = Name + Manifest.Version + ".tar.gz";
        platform::ChildProcess Tar;
        REQUIRE(Tar.Start(
            {.ExecutablePath = TarPath(),
             .Arguments = {"-czf", platform::PathToUtf8(Folder / FileName), "-C", platform::PathToUtf8(Content), "."}},
            platform::PathToUtf8(Folder)
        ));
        while (!Tar.TryGetExitCode().has_value()) {
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        REQUIRE(Tar.TryGetExitCode() == 0);
        Pack.Archive = {
            .ReleaseTag = "v" + Manifest.Version,
            .FileName = FileName,
            .Size = fs::file_size(Folder / FileName),
            .Sha256 = test::ValueOf(platform::Sha256HexOfFile(Folder / FileName)),
        };
        Manifest.Packs.push_back(std::move(Pack));
    }

    ReleaseManifest Latest;
    std::vector<std::string> Downloaded;
    bool IsOffline = false;
    bool IsStoppedHalfway = false;
    bool IsDamaging = false;

private:
    fs::path Folder;
};

constexpr std::string_view SomeHash = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";

ReleaseManifest MakeRelease(std::string Version) {
    ReleaseManifest Manifest;
    Manifest.Version = std::move(Version);
    Manifest.ReleaseDate = "2030-01-02";
    Manifest.Launcher = {.ReleaseTag = "v1", .FileName = "Setup.exe", .Size = 1, .Sha256 = std::string(SomeHash)};
    Manifest.Products = {
        {.Name = "editor", .DisplayName = "Editor", .Executable = "plana.exe", .DefaultScene = "engine://a.scene.json"}
    };
    return Manifest;
}

struct InstalledEngine {
    explicit InstalledEngine(std::string_view Name)
        : Folder(Name)
        , Source(Folder.Path / "releases")
        , Session(launcher::Installation(Folder.Path / "install"), Folder.Path / "PlanaLauncher.exe", "1", Source) {
        Source.Latest = MakeRelease("1");
        Source.AddPack(Source.Latest, "program", {{"plana.exe", "program 1"}, {"old.dll", "library"}});
        Source.AddPack(Source.Latest, "content", {{"content/a.json", "a 1"}, {"content/b.json", "b 1"}});
    }

    void Update(std::string NewProduct = {}) {
        Session.Update(std::move(NewProduct));
        Session.WaitUntilIdle();
    }

    void RemoveProduct(std::string Name) {
        Session.RemoveProduct(std::move(Name));
        Session.WaitUntilIdle();
    }

    // Two levels of one game: they share its program.
    void AddLevels() {
        for (const std::string Name : {"ui", "toon"}) {
            Source.Latest.Products.push_back(
                {.Name = Name,
                 .DisplayName = Name,
                 .Executable = "game.exe",
                 .DefaultScene = "game://a.scene.json",
                 .IsGame = true,
                 .Packs = {"game_program", Name}}
            );
            Source.AddPack(Source.Latest, Name, {{"games/" + Name + ".json", Name}});
        }
        Source.AddPack(Source.Latest, "game_program", {{"game.exe", "game"}});
    }

    [[nodiscard]] bool HasEngineFile(std::string_view Path) const {
        return fs::exists(Session.GetInstallation().GetEngineFolder() / Path);
    }

    [[nodiscard]] std::string ReadEngineFile(std::string_view Path) const {
        return ReadText(Session.GetInstallation().GetEngineFolder() / Path);
    }

    [[nodiscard]] std::optional<u64> FindPackSize(std::string_view Name) const {
        const ReleasePack* Pack = launcher::FindPack(Source.Latest, Name);
        return Pack == nullptr ? std::nullopt : std::optional(Pack->Archive.Size);
    }

    [[nodiscard]] std::vector<std::string> ReadKeptChanges() const {
        std::vector<std::string> Texts;
        std::error_code Error;
        for (const auto& Entry :
             fs::recursive_directory_iterator(Session.GetInstallation().GetKeptChangesFolder(), Error)) {
            if (Entry.is_regular_file()) {
                Texts.push_back(ReadText(Entry.path()));
            }
        }
        std::ranges::sort(Texts);
        return Texts;
    }

    test::ScopedTemporaryDirectory Folder;
    FolderReleaseSource Source;
    LauncherSession Session;
};

}  // namespace

#if defined(_WIN32)
TEST_CASE("Only a text that our key signed counts as ours", "[launcher]") {
    // Made with OpenSSL, for a key that was thrown away.
    constexpr std::string_view Key =
        "RUNTMSAAAAAsOgsnyixqp1lhaX/w+aYO0KsLY+gaScUjn68CP9b7EC9++HNZVhnGJrA6PoQW6GFEnp0ChSQm4Ff9wm51AAkf";
    constexpr std::string_view Signature =
        "zeYzH1pZt1Va9xSYb1b1K20Lw0+XBLnf8iPI4O4Efb2RJq9WZoYOieFzwD6m32Zqx+bl0MJeLMLhePqaIU/o6g==\r\n";
    CHECK(launcher::IsSignatureValid(R"({"version": "1"})", Signature, Key));
    CHECK_FALSE(launcher::IsSignatureValid(R"({"version": "2"})", Signature, Key));
    CHECK_FALSE(launcher::IsSignatureValid(R"({"version": "1"})", "", Key));
    CHECK_FALSE(launcher::IsSignatureValid(R"({"version": "1"})", "not base64!", Key));
    CHECK_FALSE(launcher::IsSignatureValid(R"({"version": "1"})", Key, Key));
    CHECK_FALSE(launcher::IsSignatureValid(R"({"version": "1"})", Signature, ""));
}
#endif

TEST_CASE("A release manifest survives writing and reading", "[launcher]") {
    ReleaseManifest Manifest = MakeRelease("3");
    Manifest.Notes = {"first", "second"};
    Manifest.Products.at(0).Packs = {"program"};
    Manifest.Packs = {
        {.Name = "program",
         .Archive =
             {.ReleaseTag = "v2",
              .FileName = "program.tar.gz",
              .Size = 5'000'000'000U,
              .Sha256 = std::string(SomeHash)},
         .Files = {{.Path = "a/b.txt", .Size = 3, .Sha256 = std::string(SomeHash)}}}
    };
    const ReleaseManifest Read =
        test::ValueOf(launcher::ParseReleaseManifest(launcher::WriteReleaseManifest(Manifest)));
    CHECK(Read.Version == "3");
    CHECK(Read.Notes == Manifest.Notes);
    CHECK(Read.Products.at(0).DefaultScene == "engine://a.scene.json");
    CHECK(Read.Products.at(0).Packs == Manifest.Products.at(0).Packs);
    CHECK(Read.Packs.at(0).Archive.Size == 5'000'000'000U);
    CHECK(Read.Packs.at(0).Archive.ReleaseTag == "v2");
    CHECK(Read.Packs.at(0).Files.at(0).Path == "a/b.txt");
}

TEST_CASE("A release manifest cannot name a file outside the engine folder", "[launcher]") {
    for (const std::string_view Path : {"../a", "a/../../b", "/etc/a", "C:/a", "a\\b", "", "a//b"}) {
        ReleaseManifest Manifest = MakeRelease("1");
        Manifest.Packs = {
            {.Name = "program",
             .Archive = {.ReleaseTag = "v1", .FileName = "p", .Size = 1, .Sha256 = std::string(SomeHash)},
             .Files = {{.Path = std::string(Path), .Size = 3, .Sha256 = std::string(SomeHash)}}}
        };
        INFO(Path);
        CHECK_FALSE(launcher::ParseReleaseManifest(launcher::WriteReleaseManifest(Manifest)));
    }
}

TEST_CASE("A release manifest cannot use a hash that is not one", "[launcher]") {
    for (const std::string& Hash : {std::string("../a"), std::string{}, std::string(63, 'a'), std::string(64, 'g')}) {
        ReleaseManifest Manifest = MakeRelease("1");
        Manifest.Launcher.Sha256 = Hash;
        INFO(Hash);
        CHECK_FALSE(launcher::ParseReleaseManifest(launcher::WriteReleaseManifest(Manifest)));
    }
}

TEST_CASE("Release versions compare as numbers", "[launcher]") {
    CHECK(launcher::IsOlderVersion("0.1.9", "0.1.10"));
    CHECK(launcher::IsOlderVersion("", "0.1.1"));
    CHECK_FALSE(launcher::IsOlderVersion("0.1.10", "0.1.10"));
    CHECK_FALSE(launcher::IsOlderVersion("0.2.0", "0.1.10"));
    for (const std::string_view Version : {"1.", ".1", "1..2", "a", "-1", "1 ", "99999999999"}) {
        INFO(Version);
        CHECK_FALSE(launcher::ParseReleaseManifest(launcher::WriteReleaseManifest(MakeRelease(std::string(Version)))));
    }
}

TEST_CASE("A launcher refuses a manifest of another schema and says so", "[launcher]") {
    const core::Result<ReleaseManifest> Read = launcher::ParseReleaseManifest(R"({"schema_version": 2})");
    REQUIRE_FALSE(Read);
    CHECK(Read.error().Code == core::ErrorCode::Unsupported);
}

TEST_CASE("The launcher installs the newest release", "[launcher]") {
    InstalledEngine Engine("launcher_install");
    Engine.Session.CheckForUpdate();
    Engine.Session.WaitUntilIdle();
    CHECK(Engine.Session.GetState().Phase == LauncherPhase::NotInstalled);

    Engine.Update();
    const launcher::LauncherState State = Engine.Session.GetState();
    CHECK(State.Phase == LauncherPhase::Ready);
    INFO((State.Failure.has_value() ? State.Failure->Message : std::string{}));
    CHECK_FALSE(State.Failure.has_value());
    CHECK(State.InstalledVersion == "1");
    CHECK(State.DownloadedBytes == State.DownloadBytes);
    CHECK(Engine.ReadEngineFile("plana.exe") == "program 1");
    CHECK(Engine.ReadEngineFile("content/b.json") == "b 1");
    CHECK_FALSE(fs::exists(Engine.Session.GetInstallation().GetDownloadFolder()));

    const core::Json Page = launcher::ToPageJson(State, {});
    CHECK(Page["Phase"] == core::Json("Ready"));
    CHECK(Page["Products"].Size() == 1);
}

TEST_CASE("An update downloads only the packs that changed", "[launcher]") {
    InstalledEngine Engine("launcher_update");
    Engine.Update();
    Engine.Source.Downloaded.clear();

    const ReleasePack Content = Engine.Source.Latest.Packs.at(1);
    Engine.Source.Latest = MakeRelease("2");
    Engine.Source.AddPack(Engine.Source.Latest, "program", {{"plana.exe", "program 2"}});
    Engine.Source.Latest.Packs.push_back(Content);
    Engine.Session.CheckForUpdate();
    Engine.Session.WaitUntilIdle();
    CHECK(Engine.Session.GetState().Phase == LauncherPhase::UpdateAvailable);

    Engine.Update();
    CHECK(Engine.Session.GetState().Phase == LauncherPhase::Ready);
    CHECK(Engine.Source.Downloaded == std::vector<std::string>{"program2.tar.gz"});
    CHECK(Engine.ReadEngineFile("plana.exe") == "program 2");
    CHECK_FALSE(fs::exists(Engine.Session.GetInstallation().GetEngineFolder() / "old.dll"));
    CHECK(Engine.ReadKeptChanges().empty());
}

TEST_CASE("An update keeps the files the user changed or added", "[launcher]") {
    InstalledEngine Engine("launcher_kept_changes");
    Engine.Update();
    const fs::path EngineFolder = Engine.Session.GetInstallation().GetEngineFolder();
    WriteText(EngineFolder / "content/a.json", "my a");
    WriteText(EngineFolder / "content/b.json", "my b");
    WriteText(EngineFolder / "content/new.json", "my new scene");
    WriteText(EngineFolder / "ai_agents/installed.json", "downloaded by the Editor");

    const ReleasePack Program = Engine.Source.Latest.Packs.at(0);
    Engine.Source.Latest = MakeRelease("2");
    Engine.Source.Latest.Packs.push_back(Program);
    // b.json is no longer part of the engine.
    Engine.Source.AddPack(Engine.Source.Latest, "content", {{"content/a.json", "a 2"}});
    Engine.Update();

    CHECK(Engine.Session.GetState().KeptChangeCount == 2);
    CHECK(Engine.ReadKeptChanges() == std::vector<std::string>{"my a", "my b"});
    CHECK(Engine.ReadEngineFile("content/a.json") == "a 2");
    CHECK(Engine.ReadEngineFile("ai_agents/installed.json") == "downloaded by the Editor");
    CHECK(Engine.ReadEngineFile("content/new.json") == "my new scene");
}

TEST_CASE("An update drops a pack the release no longer has", "[launcher]") {
    InstalledEngine Engine("launcher_dropped_pack");
    Engine.Update();
    Engine.Source.Latest.Version = "2";
    // The dropped pack's a.json moved to another pack, so it must stay.
    Engine.Source.Latest.Packs.pop_back();
    Engine.Source.AddPack(Engine.Source.Latest, "samples", {{"content/a.json", "a 1"}});
    Engine.Update();
    CHECK(Engine.Session.GetState().Phase == LauncherPhase::Ready);
    CHECK(Engine.ReadEngineFile("content/a.json") == "a 1");
    CHECK_FALSE(fs::exists(Engine.Session.GetInstallation().GetEngineFolder() / "content/b.json"));
}

TEST_CASE("A game comes when the user asks and goes when the user removes it", "[launcher]") {
    InstalledEngine Engine("launcher_chosen_games");
    Engine.AddLevels();
    Engine.Update();
    CHECK(Engine.Session.GetState().Phase == LauncherPhase::Ready);
    CHECK_FALSE(Engine.HasEngineFile("game.exe"));
    CHECK_FALSE(Engine.Session.StartProduct("ui", launcher::ProductMode::Play));

    Engine.Update("ui");
    CHECK(Engine.HasEngineFile("game.exe"));
    CHECK(Engine.HasEngineFile("games/ui.json"));
    CHECK_FALSE(Engine.HasEngineFile("games/toon.json"));
    const core::Json Page = launcher::ToPageJson(Engine.Session.GetState(), {});
    CHECK(Page["Products"][1]["IsRemovable"] == core::Json(true));
    CHECK(Page["Products"][2]["IsInstalled"] == core::Json(false));
    CHECK(Page["Products"][2]["DownloadBytes"] == core::Json(test::ValueOf(Engine.FindPackSize("toon"))));

    Engine.Update("toon");
    WriteText(Engine.Session.GetInstallation().GetEngineFolder() / "games/ui.json", "my ui");
    Engine.RemoveProduct("ui");
    CHECK(Engine.Session.GetState().Phase == LauncherPhase::Ready);
    CHECK_FALSE(Engine.HasEngineFile("games/ui.json"));
    CHECK(Engine.ReadKeptChanges() == std::vector<std::string>{"my ui"});
    CHECK(Engine.HasEngineFile("game.exe"));
    Engine.RemoveProduct("toon");
    CHECK_FALSE(Engine.HasEngineFile("game.exe"));
    CHECK(Engine.HasEngineFile("plana.exe"));
}

TEST_CASE("An update brings the chosen games only", "[launcher]") {
    InstalledEngine Engine("launcher_update_chosen_games");
    Engine.AddLevels();
    Engine.Update("ui");
    Engine.Source.Latest = MakeRelease("2");
    Engine.Source.AddPack(Engine.Source.Latest, "program", {{"plana.exe", "program 2"}});
    Engine.AddLevels();
    Engine.Update();
    CHECK(Engine.Session.GetState().InstalledVersion == "2");
    CHECK(Engine.HasEngineFile("games/ui.json"));
    CHECK_FALSE(Engine.HasEngineFile("games/toon.json"));
}

TEST_CASE("An engine from before games could be chosen keeps all of them", "[launcher]") {
    InstalledEngine Engine("launcher_all_games");
    Engine.Source.Latest = MakeRelease("1");
    Engine.Source.AddPack(Engine.Source.Latest, "program", {{"plana.exe", "program 1"}, {"game.exe", "old game"}});
    Engine.Update();
    Engine.Source.Latest = MakeRelease("2");
    // Before and after the pack that game.exe leaves.
    const bool IsGameFirst = GENERATE(false, true);
    if (IsGameFirst) {
        Engine.AddLevels();
    }
    Engine.Source.AddPack(Engine.Source.Latest, "program", {{"plana.exe", "program 2"}});
    if (!IsGameFirst) {
        Engine.AddLevels();
    }
    Engine.Update();
    CHECK(Engine.ReadEngineFile("game.exe") == "game");
    CHECK(Engine.HasEngineFile("games/ui.json"));
    CHECK(Engine.HasEngineFile("games/toon.json"));
    CHECK(Engine.ReadKeptChanges().empty());
}

TEST_CASE("A stopped download continues where it stopped", "[launcher]") {
    InstalledEngine Engine("launcher_resume");
    Engine.Source.IsStoppedHalfway = true;
    Engine.Update();
    CHECK(Engine.Session.GetState().Phase == LauncherPhase::NotInstalled);
    CHECK_FALSE(Engine.Session.GetState().Failure.has_value());

    Engine.Source.IsStoppedHalfway = false;
    Engine.Update();
    CHECK(Engine.Session.GetState().Phase == LauncherPhase::Ready);
    CHECK(Engine.Session.GetState().DownloadedBytes == Engine.Session.GetState().DownloadBytes);
}

TEST_CASE("A damaged download is refused and downloaded again", "[launcher]") {
    InstalledEngine Engine("launcher_damaged_download");
    Engine.Source.IsDamaging = true;
    Engine.Update();
    const std::optional<core::Error> Failure = Engine.Session.GetState().Failure;
    CHECK(test::ValueOf(Failure).Code == core::ErrorCode::InvalidData);
    CHECK(Engine.Session.GetState().Phase == LauncherPhase::NotInstalled);

    Engine.Source.IsDamaging = false;
    Engine.Update();
    CHECK(Engine.Session.GetState().Phase == LauncherPhase::Ready);
}

TEST_CASE("A broken list of installed files is told, not taken for no installation", "[launcher]") {
    InstalledEngine Engine("launcher_broken_list");
    Engine.Update();
    REQUIRE_FALSE(Engine.Session.GetState().Failure.has_value());
    WriteText(Engine.Folder.Path / "install" / "installed.json", "{ half written");
    Engine.Session.CheckForUpdate();
    Engine.Session.WaitUntilIdle();
    CHECK(test::ValueOf(Engine.Session.GetState().Failure).Message.contains("installed.json"));
}

TEST_CASE("Repair brings back missing files and keeps changed ones aside", "[launcher]") {
    InstalledEngine Engine("launcher_repair");
    Engine.Update();
    Engine.Source.Downloaded.clear();
    const fs::path EngineFolder = Engine.Session.GetInstallation().GetEngineFolder();
    fs::remove(EngineFolder / "content/b.json");
    WriteText(EngineFolder / "content/a.json", "my a");

    Engine.Session.Repair();
    Engine.Session.WaitUntilIdle();
    CHECK(Engine.Session.GetState().Phase == LauncherPhase::Ready);
    CHECK(Engine.Source.Downloaded == std::vector<std::string>{"content1.tar.gz"});
    CHECK(Engine.ReadEngineFile("content/a.json") == "a 1");
    CHECK(Engine.ReadEngineFile("content/b.json") == "b 1");
    CHECK(Engine.ReadKeptChanges() == std::vector<std::string>{"my a"});
}

TEST_CASE("Without a network the installed engine still starts", "[launcher]") {
    InstalledEngine Engine("launcher_offline");
    Engine.Update();
    Engine.Source.IsOffline = true;
    Engine.Session.CheckForUpdate();
    Engine.Session.WaitUntilIdle();
    CHECK(Engine.Session.GetState().Phase == LauncherPhase::Ready);
    CHECK(Engine.Session.GetState().IsOffline);

    const core::Result<void> Unknown = Engine.Session.StartProduct("no_such_game", launcher::ProductMode::Play);
    REQUIRE_FALSE(Unknown);
    CHECK(Unknown.error().Code == core::ErrorCode::NotFound);
}

TEST_CASE("A check replaces an older launcher", "[launcher]") {
    InstalledEngine Engine("launcher_replaces_itself");
    const fs::path Program = Engine.Folder.Path / "PlanaLauncher.exe";
    WriteText(Program, "old launcher");
    WriteText(Engine.Folder.Path / "releases" / "Setup.exe", "new launcher");
    Engine.Source.Latest.Launcher.Size = 12;
    Engine.Source.Latest.Launcher.Sha256 =
        test::ValueOf(platform::Sha256HexOfFile(Engine.Folder.Path / "releases" / "Setup.exe"));

    Engine.Session.CheckForUpdate();
    Engine.Session.WaitUntilIdle();
    CHECK(Engine.Session.GetState().IsLauncherReplaced);
    CHECK(ReadText(Program) == "new launcher");

    Engine.Source.Downloaded.clear();
    Engine.Session.CheckForUpdate();
    Engine.Session.WaitUntilIdle();
    CHECK(Engine.Source.Downloaded.empty());
}

TEST_CASE("A launcher refuses a release older than itself or the installed engine", "[launcher]") {
    InstalledEngine Engine("launcher_refuses_older");
    const auto IsRefused = [&Engine] {
        const std::optional<core::Error> Failure = Engine.Session.GetState().Failure;
        return Failure.has_value() && Failure->Code == core::ErrorCode::Unsupported;
    };
    Engine.Source.Latest.Version = "0.9";
    Engine.Update();
    CHECK(IsRefused());
    CHECK(Engine.Session.GetState().Phase == LauncherPhase::NotInstalled);

    Engine.Source.Latest.Version = "3";
    Engine.Update();
    CHECK(Engine.Session.GetState().InstalledVersion == "3");

    const fs::path Program = Engine.Folder.Path / "PlanaLauncher.exe";
    WriteText(Program, "launcher 3");
    Engine.Source.Latest.Version = "2";
    Engine.Source.Downloaded.clear();
    Engine.Session.CheckForUpdate();
    Engine.Session.WaitUntilIdle();
    CHECK(IsRefused());
    Engine.Update();
    CHECK(IsRefused());
    CHECK(Engine.Source.Downloaded.empty());
    CHECK(ReadText(Program) == "launcher 3");
    CHECK(Engine.Session.GetState().InstalledVersion == "3");
}

TEST_CASE("Uninstalling keeps what the user made", "[launcher]") {
    InstalledEngine Engine("launcher_uninstall");
    Engine.Update();
    const launcher::Installation& Install = Engine.Session.GetInstallation();
    WriteText(Install.GetEngineFolder() / "content/a.json", "my a");
    WriteText(Install.GetEngineFolder() / "content/new.json", "my new scene");
    WriteText(Install.GetEngineFolder() / "shader_cache/a.spv", "made again when missing");
    WriteText(Install.GetEngineFolder() / "ai_agents/codex-acp/1.0/index.js", "downloaded by the Editor");
    Engine.Session.Uninstall();
    Engine.Session.WaitUntilIdle();
    CHECK(Engine.Session.GetState().Phase == LauncherPhase::Uninstalled);
    CHECK(Engine.Session.GetState().KeptChangeCount == 1);
    CHECK_FALSE(fs::exists(Install.GetEngineFolder() / "plana.exe"));
    CHECK_FALSE(fs::exists(Install.GetEngineFolder() / "shader_cache"));
    CHECK_FALSE(fs::exists(Install.GetEngineFolder() / "ai_agents"));
    CHECK(Engine.ReadEngineFile("content/new.json") == "my new scene");
    CHECK(Engine.ReadKeptChanges() == std::vector<std::string>{"my a"});
    CHECK_FALSE(test::ValueOf(Install.ReadInstalled()).has_value());
}

#if !defined(_WIN32)
TEST_CASE("An update waits for the engine to close", "[launcher]") {
    InstalledEngine Engine("launcher_running");
    Engine.Update();
    const fs::path Program = Engine.Session.GetInstallation().GetEngineFolder() / "plana.exe";
    // Waits for its input. Not one of the coreutils: those may be one program that acts by the name it is run with.
    fs::copy_file("/bin/bash", Program, fs::copy_options::overwrite_existing);
    platform::ChildProcess Running;
    REQUIRE(Running.Start({.ExecutablePath = Program.string(), .Arguments = {"-c", "read -r Line"}}, {}));
    Engine.Session.RefreshEngineRunning();
    CHECK(Engine.Session.GetState().IsEngineRunning);

    Engine.Source.Latest.Version = "2";
    Engine.Source.AddPack(Engine.Source.Latest, "samples", {{"games/a.json", "a"}});
    Engine.Update();
    CHECK(test::ValueOf(Engine.Session.GetState().Failure).Code == core::ErrorCode::Refused);
    CHECK(Engine.Session.GetState().InstalledVersion == "1");

    Running.Terminate();
    Engine.Update();
    CHECK(Engine.Session.GetState().InstalledVersion == "2");
}
#endif
