#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/LogHistory.h"
#include "plana/launch/Launch.h"
#if defined(PLANA_BUILD_EDITOR)
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/editor/EditorApp.h"
#include "plana/editor/SceneHandoff.h"
#endif
#include "TestJsonText.h"
#include "plana/games/AllGameModules.h"
#include "plana/games/first_person_sample/FirstPersonSampleModule.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/platform/FileUtility.h"
#include "plana/platform/Process.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

namespace {

[[nodiscard]] std::filesystem::path GetSourceRoot() {
    return plana::test::GetContentDirectory().parent_path();
}

[[nodiscard]] plana::core::Json ReadJsonFile(const std::filesystem::path& Path) {
    REQUIRE(std::filesystem::is_regular_file(Path));
    return plana::test::ReadJsonFile(Path);
}

[[nodiscard]] std::vector<std::filesystem::path> FindProjectDescriptors() {
    std::vector<std::filesystem::path> Out;
    for (const char* Root : {"games"}) {
        const std::filesystem::path RootDirectory = GetSourceRoot() / Root;
        if (!std::filesystem::is_directory(RootDirectory)) {
            continue;
        }
        for (const auto& Entry : std::filesystem::directory_iterator(RootDirectory)) {
            const std::filesystem::path Descriptor = Entry.path() / "plana_project.json";
            if (Entry.is_directory() && std::filesystem::exists(Descriptor)) {
                Out.push_back(Descriptor);
            }
        }
    }
    return Out;
}

[[nodiscard]] std::filesystem::path WriteSceneRequiringThirdPersonSample() {
    plana::core::Json Scene =
        ReadJsonFile(plana::test::GetTestGameContentDirectory() / "scenes" / "humanoid_showcase.scene.json");
    Scene["required_game_module"] = "third_person_sample";
    const std::filesystem::path Path =
        plana::test::MakeUniqueTemporaryPath("plana_requires_third_person", ".scene.json");
    std::ofstream Stream(Path, std::ios::binary | std::ios::trunc);
    REQUIRE(Stream.is_open());
    Stream << plana::core::ToCanonicalJsonText(Scene);
    return Path;
}

[[nodiscard]] plana::runtime::RuntimeConfig MakeHeadlessSceneConfig(
    std::string_view InstanceName,
    const std::filesystem::path& ScenePath = {}
) {
    plana::runtime::RuntimeConfig Config{};
    Config.InstanceName = std::string(InstanceName);
    Config.Mode = plana::runtime::RuntimeMode::Headless;
    Config.Graphics = plana::runtime::GraphicsMode::Disabled;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = ScenePath.generic_string();
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;
    return Config;
}

}  // namespace

TEST_CASE("Scene required_game_module header round-trips and is validated", "[games][world][scene][game_project]") {
    using namespace plana;

    world::World Source;
    Source.SetSceneName("needs_module");
    Source.SetRequiredGameModule("third_person_sample");
    REQUIRE(Source.Spawn("Probe").IsValid());

    const plana::core::Json Saved = world::SceneSerializer::ToJson(Source);
    REQUIRE(Saved.Contains("required_game_module"));
    CHECK(Saved["required_game_module"] == "third_person_sample");

    world::World Loaded;
    REQUIRE(world::SceneSerializer::FromJson(Loaded, Saved));
    CHECK(Loaded.GetRequiredGameModule() == "third_person_sample");

    world::World EngineOnly;
    EngineOnly.SetSceneName("engine_only");
    CHECK_FALSE(world::SceneSerializer::ToJson(EngineOnly).Contains("required_game_module"));

    plana::core::Json Bad = Saved;
    Bad["required_game_module"] = 42;
    world::World Rejected;
    const plana::core::Result<void> Refused = world::SceneSerializer::FromJson(Rejected, Bad);
    REQUIRE_FALSE(Refused);
    CHECK(Refused.error().Message.find("required_game_module") != std::string::npos);
}

TEST_CASE("Runtime reports scenes opened without their required game module", "[games][runtime][game_project]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const std::filesystem::path ScenePath = WriteSceneRequiringThirdPersonSample();

    SECTION("engine-only runner flags the third person sample scene") {
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(test::InTestGame(MakeHeadlessSceneConfig("plana-game-module-mismatch", ScenePath))));
        CHECK(Engine.IsSceneGameModuleMismatched());
        const plana::core::Json Inspect = Engine.Inspect();
        CHECK(Inspect["game_module"]["active"] == "");
        CHECK(Inspect["game_module"]["scene_required"] == "third_person_sample");
        CHECK(Inspect["game_module"]["scene_mismatch"] == true);

        Engine.ClearWorldScene("empty");
        CHECK_FALSE(Engine.IsSceneGameModuleMismatched());
        CHECK(Engine.GetWorld().GetRequiredGameModule().empty());
        Engine.Shutdown();
    }
    SECTION("the providing game module satisfies the requirement") {
        games::third_person_sample::ThirdPersonSampleModule Module;
        runtime::RuntimeConfig Config = test::InTestGame(MakeHeadlessSceneConfig("plana-game-module-match", ScenePath));
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(Config, &Module));
        CHECK_FALSE(Engine.IsSceneGameModuleMismatched());
        CHECK(Engine.Inspect()["game_module"]["active"] == "third_person_sample");
        CHECK(Engine.BuildCaptureMetadata()["game_module"] == "third_person_sample");
        Engine.Shutdown();
    }

    std::error_code Ec;
    std::filesystem::remove(ScenePath, Ec);
}

TEST_CASE(
    "Game project descriptors are complete and consistent with their content",
    "[games][guardrails][game_project]"
) {
    const std::vector<std::filesystem::path> Descriptors = FindProjectDescriptors();
    REQUIRE_FALSE(Descriptors.empty());

    for (const std::filesystem::path& DescriptorPath : Descriptors) {
        INFO("descriptor: " << DescriptorPath.string());
        const plana::core::Json Description = ReadJsonFile(DescriptorPath);
        REQUIRE(Description.IsObject());
        CHECK(Description["schema_version"] == 1);
        for (const char* Key :
             {"name",
              "display_name",
              "executable",
              "module_target",
              "module_header",
              "module_class",
              "default_scene"}) {
            INFO("key: " << Key);
            REQUIRE(Description.Contains(Key));
            REQUIRE(Description[Key].IsString());
            CHECK_FALSE(Description[Key].AsString()->empty());
        }
        CHECK(Description["name"] == DescriptorPath.parent_path().filename().string());
        for (const char* Key :
             {"fixed_tick_hz",
              "gravity_mps2",
              "max_physics_bodies",
              "max_contacts",
              "ui_reference_width_pixels",
              "ui_reference_height_pixels"}) {
            INFO("key: " << Key);
            REQUIRE(Description.Contains(Key));
            CHECK(Description[Key].IsNumber());
        }
        REQUIRE(Description["languages"].IsArray());
        CHECK(Description["languages"].Size() > 0u);
        bool DefaultListed = false;
        for (const plana::core::Json& Language : Description["languages"].Elements()) {
            DefaultListed = DefaultListed || Language == Description["default_language"];
        }
        CHECK(DefaultListed);

        constexpr std::string_view EnginePrefix = "engine://";
        constexpr std::string_view GamePrefix = "game://";
        const std::string DefaultScene = *Description["default_scene"].AsString();
        std::filesystem::path ScenePath;
        if (DefaultScene.starts_with(EnginePrefix)) {
            ScenePath = plana::test::GetContentDirectory() / DefaultScene.substr(EnginePrefix.size());
        } else {
            REQUIRE(DefaultScene.starts_with(GamePrefix));
            ScenePath = DescriptorPath.parent_path() / "content" / DefaultScene.substr(GamePrefix.size());
        }
        REQUIRE(std::filesystem::exists(ScenePath));
        const plana::core::Json Scene = ReadJsonFile(ScenePath);
        REQUIRE(Scene.Contains("required_game_module"));
        CHECK(Scene["required_game_module"] == Description["name"]);
    }

    const plana::core::Json ThirdPerson =
        ReadJsonFile(GetSourceRoot() / "games/third_person_sample/plana_project.json");
    const plana::games::third_person_sample::ThirdPersonSampleModule Module;
    CHECK(ThirdPerson["name"] == std::string(Module.GetName()));
    CHECK_FALSE(ThirdPerson.Contains("game_module"));
    CHECK(ThirdPerson["module_class"] == "plana::games::third_person_sample::ThirdPersonSampleModule");

    std::vector<std::string> ExpectedGames;
    ExpectedGames.reserve(Descriptors.size());
    for (const std::filesystem::path& DescriptorPath : Descriptors) {
        ExpectedGames.push_back(DescriptorPath.parent_path().filename().string());
    }
    std::ranges::sort(ExpectedGames);

    const std::vector<std::unique_ptr<plana::gameplay::IGameModule>> GeneratedModules =
        plana::games::CreateAllGameModules();
    std::vector<std::string> GeneratedGames;
    GeneratedGames.reserve(GeneratedModules.size());
    for (const std::unique_ptr<plana::gameplay::IGameModule>& GameModule : GeneratedModules) {
        REQUIRE(GameModule != nullptr);
        GeneratedGames.emplace_back(GameModule->GetName());
    }
    std::ranges::sort(GeneratedGames);
    CHECK(GeneratedGames == ExpectedGames);
}

TEST_CASE(
    "Detached process command lines round-trip Windows argument quoting",
    "[games][platform][process][game_project]"
) {
    using plana::platform::QuoteWindowsCommandLineArgument;
    CHECK(QuoteWindowsCommandLineArgument("--editor") == "--editor");
    CHECK(QuoteWindowsCommandLineArgument("") == "\"\"");
    CHECK(QuoteWindowsCommandLineArgument(R"(C:\My Games\plana.exe)") == R"("C:\My Games\plana.exe")");
    CHECK(QuoteWindowsCommandLineArgument(R"(dir with space\)") == R"("dir with space\\")");
    CHECK(QuoteWindowsCommandLineArgument(R"(say "hi")") == R"("say \"hi\"")");
    CHECK(QuoteWindowsCommandLineArgument(R"(a\\"b)") == R"("a\\\\\"b")");

    const plana::platform::ProcessLaunchRequest Request{
        .ExecutablePath = R"(bin\plana_third_person_sample.exe)",
        .Arguments =
            {"--scene", "game://scenes/third_person_sample.scene.json", "--content-root", R"(C:\Plana Content)"},
    };
    CHECK(
        plana::platform::BuildWindowsCommandLine(Request) ==
        R"(bin\plana_third_person_sample.exe --scene game://scenes/third_person_sample.scene.json --content-root "C:\Plana Content")"
    );
}

#if defined(PLANA_BUILD_EDITOR)
TEST_CASE("Editor scene handoff resolves the providing game executable", "[games][editor][game_project]") {
    using namespace plana;

    SECTION("registry lookup and successor arguments") {
        const plana::core::Json Registry = {
            {"schema_version", 1},
            {"projects",
             {
                 {{"name", "third_person_sample"}, {"executable", "plana_third_person_sample.exe"}},
             }},
        };
        CHECK(editor::FindProjectExecutable(Registry, "third_person_sample") == "plana_third_person_sample.exe");
        CHECK(editor::FindProjectExecutable(Registry, "unknown").empty());
        CHECK(editor::FindProjectExecutable(Registry, "").empty());
        CHECK(editor::FindProjectExecutable(plana::core::Json::MakeArray(), "third_person_sample").empty());

        plana::core::Json WithContent = Registry;
        WithContent["projects"][0]["content_dir"] =
            (GetSourceRoot() / "games" / "third_person_sample" / "content").generic_string();
        const std::vector<editor::GameProjectScene> Listed = editor::ListRegisteredGameScenes(WithContent, "");
        CHECK(std::ranges::any_of(Listed, [](const editor::GameProjectScene& Scene) {
            return Scene.Project == "third_person_sample" &&
                Scene.ScenePath == "game://scenes/third_person_sample.scene.json" &&
                std::filesystem::exists(Scene.FilePath);
        }));
        CHECK(editor::ListRegisteredGameScenes(WithContent, "third_person_sample").empty());
        CHECK(editor::ListRegisteredGameScenes(Registry, "").empty());

        runtime::RuntimeConfig Config{};
        Config.ContentRootDirectory = "content";
        Config.EnableAgentIpc = true;
        Config.AgentIpcPort = 19777;
        Config.InstanceName = "plana-0";
        Config.Window.Maximized = true;
        const std::vector<std::string> Args =
            editor::BuildSceneHandoffArguments(Config, "game://scenes/third_person_sample.scene.json");
        CHECK(
            Args ==
            std::vector<std::string>{
                "--editor",
                "--scene",
                "game://scenes/third_person_sample.scene.json",
                "--content-root",
                "content",
                "--agent-port",
                "19777",
                "--instance",
                "plana-0",
                "--maximized"
            }
        );
        const std::vector<std::string_view> Views(Args.begin(), Args.end());
        const plana::core::Result<launch::LaunchOptions> Parsed = launch::ParseArgs(Views);
        if (!Parsed) {
            FAIL(Parsed.error().Message);
        }
        CHECK(Parsed->LaunchEditor);
        CHECK(Parsed->SceneFilePath == "game://scenes/third_person_sample.scene.json");
        CHECK(Parsed->AgentPort == 19777);
    }

    SECTION("a broken list of projects is told, a missing one is not") {
        const plana::test::ScopedConsoleSilence ConsoleSilence;
        const plana::test::ScopedTemporaryDirectory Folder("plana_broken_projects");
        const auto CountProblems = [&Folder] {
            runtime::Runtime Engine;
            REQUIRE(Engine.Initialize(MakeHeadlessSceneConfig("plana-broken-projects")));
            agent::EditorCommandRegistry Commands(Engine);
            editor::EditorSession Session;
            REQUIRE(Session.Initialize(
                Commands,
                {.ProjectRegistryPath = platform::PathToUtf8(Folder.Path / "projects.json")}
            ));
            CHECK(Session.ListOtherProjectScenes().empty());
            const core::LogHistoryReadResult Logs = Engine.GetLogHistory().Read(0, core::LogLevel::Warn, 256);
            Session.Shutdown();
            Engine.Shutdown();
            return std::ranges::count_if(Logs.Entries, [](const core::LogHistoryEntry& Entry) {
                return Entry.Message.contains("projects.json");
            });
        };
        CHECK(CountProblems() == 0);
        std::ofstream(Folder.Path / "projects.json") << "{ half written";
        CHECK(CountProblems() == 1);
    }

    SECTION("engine-only Editor quits for a game scene only once the Editor of that game is up") {
        const plana::test::ScopedConsoleSilence ConsoleSilence;
        runtime::RuntimeConfig Config = MakeHeadlessSceneConfig("plana-editor-handoff");
        Config.Graphics = runtime::GraphicsMode::Enabled;
        Config.InitialScenePath = "engine://scenes/lookdev_day.scene.json";
        runtime::Runtime Engine;
        if (!Engine.Initialize(Config)) {
            PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping Editor handoff test");
        }

        const std::filesystem::path TemporaryDirectory = plana::test::MakeUniqueTemporaryPath("plana_handoff_test");
        std::filesystem::create_directories(TemporaryDirectory);
        plana::core::Json Registry = {
            {"schema_version", 1},
            {"projects",
             {{{"name", "third_person_sample"},
               {"executable", PLANA_TEST_FAKE_ACP_AGENT_PATH},
               {"content_dir", (GetSourceRoot() / "games" / "third_person_sample" / "content").generic_string()}}}},
        };
        std::ofstream(TemporaryDirectory / "projects.json") << plana::core::ToCompactJsonText(Registry);

        editor::EditorConfig ToolsConfig{};
        ToolsConfig.ProjectRegistryPath = (TemporaryDirectory / "projects.json").string();
        agent::EditorCommandRegistry Commands(Engine);
        editor::EditorSession Session;
        REQUIRE(Session.Initialize(Commands, ToolsConfig));

        const core::Result<void> SameProcess = Session.RequestSceneHandoff("engine://scenes/lookdev_day.scene.json");
        REQUIRE_FALSE(SameProcess);
        CHECK(SameProcess.error().Code == core::ErrorCode::Refused);

        const std::vector<editor::GameProjectScene> Others = Session.ListOtherProjectScenes();
        const auto GameScene = std::ranges::find_if(Others, [](const editor::GameProjectScene& Other) {
            return Other.ScenePath == "game://scenes/third_person_sample.scene.json";
        });
        REQUIRE(GameScene != Others.end());
        CHECK(GameScene->Project == "third_person_sample");

        CHECK(
            Session.RequestSceneHandoff(GameScene->ScenePath, "no_such_game").error().Code == core::ErrorCode::NotFound
        );
        REQUIRE(Session.RequestSceneHandoff(GameScene->ScenePath, GameScene->Project));
        const auto AsksToQuit = [&Engine] {
            return Engine.GetPlatform().PollEvents(0, 0.0f).QuitRequested;
        };
        const auto OffersToOpen = [&Session] {
            return Session.FindShellNode("dialog_confirm").has_value();
        };
        REQUIRE(Engine.StepFrames(1) == 1u);
        CHECK_FALSE(AsksToQuit());

        // The stand-in ends without opening the scene, so this Editor stays and offers to try again.
        const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!OffersToOpen() && std::chrono::steady_clock::now() < Deadline) {
            REQUIRE(Engine.StepFrames(1) == 1u);
        }
        CHECK(OffersToOpen());
        CHECK_FALSE(AsksToQuit());

        // Once the other one says that it is up, this one closes.
        REQUIRE(Session.RequestSceneHandoff(GameScene->ScenePath, GameScene->Project));
        const std::filesystem::path Mark = editor::GetTakeOverMark(platform::GetCurrentProcessIdentifier());
        std::filesystem::create_directories(Mark.parent_path());
        std::ofstream(Mark) << "";
        CHECK(Engine.StepFrames(2) < 2u);
        CHECK(AsksToQuit());
        CHECK_FALSE(std::filesystem::exists(Mark));

        Session.Shutdown();
        Engine.Shutdown();
        std::filesystem::remove_all(TemporaryDirectory);
    }
}
#endif
