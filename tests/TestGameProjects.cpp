#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestTemporaryPath.h"
#include "plana/cli/CliApp.h"
#include "plana/core/Log.h"
#if !defined(PLANA_HEADLESS_ONLY)
#include "plana/devtools/DevToolsApp.h"
#include "plana/devtools/SceneHandoff.h"
#endif
#include "plana/games/first_person_sample/FirstPersonSampleModule.h"
#include "plana/games/third_person_sample/ThirdPersonSampleModule.h"
#include "plana/platform/Process.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/World.h"

namespace {

[[nodiscard]] std::filesystem::path GetContentDirectory() {
    return {PLANA_TEST_CONTENT_DIR};
}

[[nodiscard]] std::filesystem::path GetSourceRoot() {
    return GetContentDirectory().parent_path();
}

[[nodiscard]] nlohmann::json ReadJsonFile(const std::filesystem::path& Path) {
    std::ifstream Stream(Path);
    REQUIRE(Stream.is_open());
    return nlohmann::json::parse(Stream, nullptr, true, true);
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

// Engine content never declares `required_game_module` (CTest plana_content_paths_check), so the mismatch
// tests write a temp copy of an engine scene that declares the third person sample's module. Loaded by its
// physical path, so no game:// mount is needed when the module is absent.
[[nodiscard]] std::filesystem::path WriteSceneRequiringThirdPersonSample() {
    nlohmann::json Scene =
        ReadJsonFile(std::filesystem::path(PLANA_TEST_SCENE_DIR) / "m5_humanoid_showcase.scene.json");
    Scene["required_game_module"] = "ThirdPersonSample";
    const std::filesystem::path Path =
        plana::test::MakeUniqueTemporaryPath("plana_requires_third_person", ".scene.json");
    std::ofstream Stream(Path, std::ios::binary | std::ios::trunc);
    REQUIRE(Stream.is_open());
    Stream << Scene.dump(2);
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
    Config.DemoScene = plana::render::DemoSceneKind::WorldScene;
    Config.ContentRootDirectory = GetContentDirectory().string();
    Config.InitialScenePath = ScenePath.generic_string();
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;
    return Config;
}

}  // namespace

TEST_CASE("Scene required_game_module header round-trips and is validated", "[world][scene][game_project]") {
    using namespace plana;

    world::World Source;
    Source.SetSceneName("needs_module");
    Source.SetRequiredGameModule("ThirdPersonSample");
    (void)Source.CreateEntity("Probe");

    const nlohmann::json Saved = world::SceneSerializer::SaveToJson(Source);
    REQUIRE(Saved.contains("required_game_module"));
    CHECK(Saved["required_game_module"] == "ThirdPersonSample");

    world::World Loaded;
    std::string Error;
    REQUIRE(world::SceneSerializer::LoadFromJson(Loaded, Saved, Error));
    CHECK(Loaded.GetRequiredGameModule() == "ThirdPersonSample");

    // Engine-only scenes keep the header absent so existing scene files do not churn on save.
    world::World EngineOnly;
    EngineOnly.SetSceneName("engine_only");
    CHECK_FALSE(world::SceneSerializer::SaveToJson(EngineOnly).contains("required_game_module"));

    nlohmann::json Bad = Saved;
    Bad["required_game_module"] = 42;
    world::World Rejected;
    CHECK_FALSE(world::SceneSerializer::LoadFromJson(Rejected, Bad, Error));
    CHECK(Error.find("required_game_module") != std::string::npos);
}

TEST_CASE(
    "Game executable argument policy: bare launch opens a window and adds the default scene",
    "[cli][game_project]"
) {
    using plana::cli::BuildGameCliArgs;
    constexpr std::string_view DefaultScene = "game://scenes/third_person_sample.scene.json";

    SECTION("bare launch") {
        const std::vector<std::string> Out = BuildGameCliArgs({}, DefaultScene, true);
        CHECK(Out == std::vector<std::string>{"--window", "--scene", std::string(DefaultScene)});
        const std::vector<std::string> HeadlessOnly = BuildGameCliArgs({}, DefaultScene, false);
        CHECK(HeadlessOnly == std::vector<std::string>{"--scene", std::string(DefaultScene)});
    }
    SECTION("explicit mode keeps the caller's flags and still adds the default scene") {
        const std::vector<std::string_view> Args{"--headless", "--frames", "4"};
        const std::vector<std::string> Out = BuildGameCliArgs(Args, DefaultScene, true);
        CHECK(Out == std::vector<std::string>{"--headless", "--frames", "4", "--scene", std::string(DefaultScene)});
    }
    SECTION("explicit scene or help is never overridden") {
        const std::vector<std::string_view> SceneArgs{"--devtools", "--scene", "engine://scenes/other.scene.json"};
        CHECK(
            BuildGameCliArgs(SceneArgs, DefaultScene, true) ==
            std::vector<std::string>{"--devtools", "--scene", "engine://scenes/other.scene.json"}
        );
        const std::vector<std::string_view> HelpArgs{"--help"};
        CHECK(BuildGameCliArgs(HelpArgs, DefaultScene, true) == std::vector<std::string>{"--help"});
    }
    SECTION("generated executables parse the composed arguments") {
        const std::vector<std::string> Out = BuildGameCliArgs({}, DefaultScene, true);
        const std::vector<std::string_view> Views(Out.begin(), Out.end());
        const plana::cli::ParseResult Parsed = plana::cli::ParseArgs(Views);
        REQUIRE(Parsed.Ok);
        CHECK(Parsed.Options.Mode == plana::runtime::RuntimeMode::Window);
        CHECK(Parsed.Options.SceneFilePath == DefaultScene);
    }
}

TEST_CASE("Engine runner argument policy: bare launch opens an empty scene in a window", "[cli]") {
    using plana::cli::BuildEngineCliArgs;

    SECTION("bare launch opens a maximized window on an empty scene") {
        const std::vector<std::string> Out = BuildEngineCliArgs({}, true);
        CHECK(Out == std::vector<std::string>{"--window", "--maximized", "--scene", "empty"});
        const std::vector<std::string_view> Views(Out.begin(), Out.end());
        const plana::cli::ParseResult Parsed = plana::cli::ParseArgs(Views);
        REQUIRE(Parsed.Ok);
        CHECK(Parsed.Options.Mode == plana::runtime::RuntimeMode::Window);
        CHECK(Parsed.Options.Maximized);
        CHECK_FALSE(Parsed.Options.LaunchDevTools);
        CHECK(Parsed.Options.DemoScene == plana::render::DemoSceneKind::WorldScene);
        CHECK(Parsed.Options.StartEmptyWorldScene);
        CHECK(Parsed.Options.SceneFilePath.empty());
        CHECK(Parsed.Options.Frames == 0u);
    }
    SECTION("headless-only builds keep the headless default") {
        CHECK(BuildEngineCliArgs({}, false).empty());
    }
    SECTION("explicit arguments pass through unchanged") {
        const std::vector<std::string_view> Args{"--headless", "--frames", "4"};
        CHECK(BuildEngineCliArgs(Args, true) == std::vector<std::string>{"--headless", "--frames", "4"});
    }
    SECTION("each option has one spelling") {
        for (const std::vector<std::string_view>& Args : std::vector<std::vector<std::string_view>>{
                 {"--scene", "rotating_cube"},
                 {"--scene", "tri"},
                 {"--json"},
             }) {
            CHECK_FALSE(plana::cli::ParseArgs(Args).Ok);
        }
        const std::vector<std::string_view> Canonical{"--scene", "triangle", "--inspect"};
        CHECK(plana::cli::ParseArgs(Canonical).Ok);
    }
}

TEST_CASE("Runtime reports scenes opened without their required game module", "[runtime][game_project]") {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    const std::filesystem::path ScenePath = WriteSceneRequiringThirdPersonSample();

    SECTION("engine-only runner flags the third person sample scene") {
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(MakeHeadlessSceneConfig("plana-game-module-mismatch", ScenePath)));
        CHECK(Engine.IsSceneGameModuleMismatched());
        const nlohmann::json Inspect = Engine.Inspect();
        CHECK(Inspect["game_module"]["active"] == "");
        CHECK(Inspect["game_module"]["scene_required"] == "ThirdPersonSample");
        CHECK(Inspect["game_module"]["scene_mismatch"] == true);

        // Clearing to an empty scene drops the requirement.
        Engine.ClearWorldScene("empty");
        CHECK_FALSE(Engine.IsSceneGameModuleMismatched());
        CHECK(Engine.GetWorld().GetRequiredGameModule().empty());
        Engine.Shutdown();
    }
    SECTION("the providing game module satisfies the requirement") {
        games::third_person_sample::ThirdPersonSampleModule Module;
        runtime::RuntimeConfig Config = MakeHeadlessSceneConfig("plana-game-module-match", ScenePath);
        Config.GameModule = &Module;
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(Config));
        CHECK_FALSE(Engine.IsSceneGameModuleMismatched());
        CHECK(Engine.Inspect()["game_module"]["active"] == "ThirdPersonSample");
        Engine.Shutdown();
    }

    std::error_code Ec;
    std::filesystem::remove(ScenePath, Ec);
}

TEST_CASE("Game project descriptors are complete and consistent with their content", "[guardrails][game_project]") {
    const std::vector<std::filesystem::path> Descriptors = FindProjectDescriptors();
    REQUIRE_FALSE(Descriptors.empty());

    for (const std::filesystem::path& DescriptorPath : Descriptors) {
        INFO("descriptor: " << DescriptorPath.string());
        const nlohmann::json Description = ReadJsonFile(DescriptorPath);
        REQUIRE(Description.is_object());
        CHECK(Description.value("schema_version", 0) == 1);
        for (const char* Key :
             {"name",
              "display_name",
              "executable",
              "game_module",
              "module_target",
              "module_header",
              "module_class",
              "default_scene"}) {
            INFO("key: " << Key);
            REQUIRE(Description.contains(Key));
            REQUIRE(Description[Key].is_string());
            CHECK_FALSE(Description[Key].get<std::string>().empty());
        }
        CHECK(Description["name"] == DescriptorPath.parent_path().filename().string());

        // The default scene exists and, when it declares a required game module, names this project's.
        // default_scene carries an explicit content-root prefix: engine:// is the root content/ folder, game://
        // this project's own content/ folder.
        constexpr std::string_view EnginePrefix = "engine://";
        constexpr std::string_view GamePrefix = "game://";
        const std::string DefaultScene = Description["default_scene"].get<std::string>();
        std::filesystem::path ScenePath;
        if (DefaultScene.starts_with(EnginePrefix)) {
            ScenePath = GetContentDirectory() / DefaultScene.substr(EnginePrefix.size());
        } else {
            REQUIRE(DefaultScene.starts_with(GamePrefix));
            ScenePath = DescriptorPath.parent_path() / "content" / DefaultScene.substr(GamePrefix.size());
        }
        REQUIRE(std::filesystem::exists(ScenePath));
        const nlohmann::json Scene = ReadJsonFile(ScenePath);
        // A project's own scenes must name its game module, otherwise DevTools in another executable would open
        // them in place (game rules inactive) instead of handing off to this project's executable.
        REQUIRE(Scene.contains("required_game_module"));
        CHECK(Scene["required_game_module"] == Description["game_module"]);
    }

    // The third person sample descriptor names the module its generated main() instantiates.
    const nlohmann::json ThirdPerson = ReadJsonFile(GetSourceRoot() / "games/third_person_sample/plana_project.json");
    const plana::games::third_person_sample::ThirdPersonSampleModule Module;
    CHECK(ThirdPerson["game_module"] == std::string(Module.GetName()));
    // The module names its own project folder, whose content/ becomes game:// when it runs.
    CHECK(ThirdPerson["name"] == std::string(Module.GetProjectName()));
    CHECK(ThirdPerson["module_class"] == "plana::games::third_person_sample::ThirdPersonSampleModule");
}

TEST_CASE("Detached process command lines round-trip Windows argument quoting", "[platform][process][game_project]") {
    using plana::platform::QuoteWindowsCommandLineArgument;
    CHECK(QuoteWindowsCommandLineArgument("--devtools") == "--devtools");
    CHECK(QuoteWindowsCommandLineArgument("") == "\"\"");
    // Raw strings keep the expected Windows command lines readable: R"(...)" text is taken literally.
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

TEST_CASE("Configure-time staged content mirrors the source content tree", "[guardrails][content]") {
    // <bin>/content is mounted under the source content/ by the VFS overlay, so a staged file whose source was
    // moved or deleted would surface as a duplicate (e.g. a scene listed twice in DevTools "Load Scene").
    const std::filesystem::path Staged(PLANA_TEST_STAGED_CONTENT_DIR);
    if (!std::filesystem::is_directory(Staged)) {
        SKIP("No staged content directory in this build");
    }
    std::vector<std::string> Orphans;
    for (const auto& Entry : std::filesystem::recursive_directory_iterator(Staged)) {
        if (!Entry.is_regular_file()) {
            continue;
        }
        const std::filesystem::path Relative = std::filesystem::relative(Entry.path(), Staged);
        if (Relative.begin() != Relative.end() && *Relative.begin() == "cooked") {
            continue;  // The cooker writes <bin>/content/cooked directly.
        }
        if (!std::filesystem::exists(GetContentDirectory() / Relative)) {
            Orphans.push_back(Relative.generic_string());
        }
    }
    INFO("staged files without a source counterpart (re-run CMake configure to prune): " << Orphans.size());
    for (const std::string& Orphan : Orphans) {
        UNSCOPED_INFO(Orphan);
    }
    CHECK(Orphans.empty());
}

#if defined(_WIN32)
TEST_CASE("LaunchDetachedProcess starts a real process and reports missing executables", "[platform][process]") {
    std::string Error;
    const std::filesystem::path Command = R"(C:\Windows\System32\cmd.exe)";
    if (!std::filesystem::exists(Command)) {
        SKIP("cmd.exe not found");
    }
    const plana::platform::ProcessLaunchRequest Shell{
        .ExecutablePath = Command.string(),
        .Arguments = {"/c", "exit", "0"},
    };
    CHECK(plana::platform::LaunchDetachedProcess(Shell, Error));

    const plana::platform::ProcessLaunchRequest Missing{.ExecutablePath = "C:/definitely/missing/plana_game.exe"};
    CHECK_FALSE(plana::platform::LaunchDetachedProcess(Missing, Error));
    CHECK(Error.find("CreateProcessW failed") != std::string::npos);
}
#endif

#if !defined(PLANA_HEADLESS_ONLY)
TEST_CASE("DevTools scene handoff resolves the providing game executable", "[devtools][game_project]") {
    using namespace plana;

    SECTION("registry lookup and successor arguments") {
        const nlohmann::json Registry = {
            {"schema_version", 1},
            {"projects",
             {
                 {{"name", "third_person_sample"},
                  {"game_module", "ThirdPersonSample"},
                  {"executable", "plana_third_person_sample.exe"}},
             }},
        };
        CHECK(
            devtools::FindProjectExecutableForGameModule(Registry, "ThirdPersonSample") ==
            "plana_third_person_sample.exe"
        );
        CHECK(devtools::FindProjectExecutableForGameModule(Registry, "Unknown").empty());
        CHECK(devtools::FindProjectExecutableForGameModule(Registry, "").empty());
        CHECK(devtools::FindProjectExecutableForGameModule(nlohmann::json::array(), "ThirdPersonSample").empty());

        // Other projects' own scenes come from each registry entry's content_dir; the running project is skipped.
        nlohmann::json WithContent = Registry;
        WithContent["projects"][0]["content_dir"] =
            (GetSourceRoot() / "games" / "third_person_sample" / "content").generic_string();
        const std::vector<devtools::GameProjectScene> Listed = devtools::ListRegisteredGameScenes(WithContent, "");
        CHECK(std::ranges::any_of(Listed, [](const devtools::GameProjectScene& Scene) {
            return Scene.Project == "third_person_sample" && Scene.GameModule == "ThirdPersonSample" &&
                Scene.ScenePath == "game://scenes/third_person_sample.scene.json";
        }));
        CHECK(devtools::ListRegisteredGameScenes(WithContent, "third_person_sample").empty());
        CHECK(devtools::ListRegisteredGameScenes(Registry, "").empty());

        runtime::RuntimeConfig Config{};
        Config.ContentRootDirectory = "content";
        Config.EnableAgentIpc = true;
        Config.AgentIpcPort = 19777;
        Config.InstanceName = "plana-0";
        Config.Window.Maximized = true;
        const std::vector<std::string> Args =
            devtools::BuildSceneHandoffArguments(Config, "game://scenes/third_person_sample.scene.json");
        CHECK(
            Args ==
            std::vector<std::string>{
                "--devtools",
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
        // The successor is a game executable: its argument policy must accept exactly these flags.
        const std::vector<std::string_view> Views(Args.begin(), Args.end());
        const cli::ParseResult Parsed = cli::ParseArgs(Views);
        REQUIRE(Parsed.Ok);
        CHECK(Parsed.Options.LaunchDevTools);
        CHECK(Parsed.Options.SceneFilePath == "game://scenes/third_person_sample.scene.json");
        CHECK(Parsed.Options.AgentPort == 19777);
    }

    SECTION("engine-only DevTools hands a game scene off and asks the runtime to quit") {
        const plana::test::ScopedConsoleSilence ConsoleSilence;
        runtime::RuntimeConfig Config = MakeHeadlessSceneConfig("plana-devtools-handoff");
        Config.Graphics = runtime::GraphicsMode::Enabled;
        Config.InitialScenePath = "engine://scenes/lookdev_day.scene.json";
        runtime::Runtime Engine;
        if (!Engine.Initialize(Config)) {
            PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping DevTools handoff test");
        }

        // Registry written next to the test so the lookup does not depend on which game targets were built.
        const std::filesystem::path TemporaryDirectory = plana::test::MakeUniqueTemporaryPath("plana_handoff_test");
        std::filesystem::create_directories(TemporaryDirectory);
        const std::filesystem::path FakeExe = TemporaryDirectory / "plana_third_person_sample.exe";
        std::ofstream(FakeExe) << "stub";
        nlohmann::json Registry = {
            {"schema_version", 1},
            {"projects",
             {{{"name", "third_person_sample"},
               {"game_module", "ThirdPersonSample"},
               {"executable", "plana_third_person_sample.exe"},
               {"content_dir", (GetSourceRoot() / "games" / "third_person_sample" / "content").generic_string()}}}},
        };
        std::ofstream(TemporaryDirectory / "projects.json") << Registry.dump();

        devtools::DevToolsConfig ToolsConfig{};
        ToolsConfig.ProjectRegistryPath = (TemporaryDirectory / "projects.json").string();
        devtools::DevToolsSession Session;
        REQUIRE(Session.Initialize(Engine, ToolsConfig));

        std::string Error;
        // Engine-only scenes run here: no handoff.
        CHECK_FALSE(Session.RequestSceneHandoff("engine://scenes/lookdev_day.scene.json", Error));
        CHECK_FALSE(Session.TakePendingHandoff().has_value());

        // The third person sample's own scenes are listed for handoff; this engine-only process cannot read them.
        const std::vector<devtools::GameProjectScene> Others = Session.ListOtherProjectScenes();
        const auto GameScene = std::ranges::find_if(Others, [](const devtools::GameProjectScene& Other) {
            return Other.ScenePath == "game://scenes/third_person_sample.scene.json";
        });
        REQUIRE(GameScene != Others.end());
        CHECK(GameScene->Project == "third_person_sample");
        CHECK(GameScene->GameModule == "ThirdPersonSample");

        REQUIRE(Session.RequestSceneHandoff(GameScene->ScenePath, GameScene->GameModule, Error));
        const std::optional<platform::ProcessLaunchRequest> Handoff = Session.TakePendingHandoff();
        REQUIRE(Handoff.has_value());
        const platform::ProcessLaunchRequest Request = Handoff.value_or(platform::ProcessLaunchRequest{});
        CHECK(std::filesystem::path(Request.ExecutablePath).filename() == "plana_third_person_sample.exe");
        REQUIRE(Request.Arguments.size() >= 3u);
        CHECK(Request.Arguments[0] == "--devtools");
        CHECK(Request.Arguments[2] == "game://scenes/third_person_sample.scene.json");
        CHECK_FALSE(Session.TakePendingHandoff().has_value());
        // The current process stops so the successor can take over the agent port and GPU.
        CHECK(Engine.GetPlatform().PollEvents(0, 0.0f).QuitRequested);

        Session.Shutdown();
        Engine.Shutdown();
        std::filesystem::remove_all(TemporaryDirectory);
    }
}
#endif

TEST_CASE(
    "Every system declares the components it touches in every shipped scene",
    "[runtime][ecs][scheduler][guardrails]"
) {
    using namespace plana;
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    // Scene path and the project whose game module runs it (engine scenes: empty, run without a game module).
    std::vector<std::pair<std::string, std::string>> ScenePaths;
    for (const auto& Entry : std::filesystem::directory_iterator(GetContentDirectory() / "scenes")) {
        if (Entry.path().string().ends_with(".scene.json")) {
            ScenePaths.emplace_back("engine://scenes/" + Entry.path().filename().string(), std::string{});
        }
    }
    // Test-only engine scenes (tests/scenes/), loaded by physical path.
    for (const auto& Entry : std::filesystem::directory_iterator(PLANA_TEST_SCENE_DIR)) {
        if (Entry.path().string().ends_with(".scene.json")) {
            ScenePaths.emplace_back(Entry.path().generic_string(), std::string{});
        }
    }
    for (const std::filesystem::path& Descriptor : FindProjectDescriptors()) {
        const std::filesystem::path SceneDirectory = Descriptor.parent_path() / "content" / "scenes";
        if (!std::filesystem::is_directory(SceneDirectory)) {
            continue;
        }
        for (const auto& Entry : std::filesystem::directory_iterator(SceneDirectory)) {
            if (Entry.path().string().ends_with(".scene.json")) {
                ScenePaths.emplace_back(
                    "game://scenes/" + Entry.path().filename().string(),
                    Descriptor.parent_path().filename().string()
                );
            }
        }
    }
    std::ranges::sort(ScenePaths);
    REQUIRE_FALSE(ScenePaths.empty());

    for (const auto& [ScenePath, Project] : ScenePaths) {
        // Each game's scenes run with its own module; engine scenes run without one.
        games::third_person_sample::ThirdPersonSampleModule ThirdPersonModule;
        games::first_person_sample::FirstPersonSampleModule FirstPersonModule;
        gameplay::IGameModule* Module = nullptr;
        if (Project == ThirdPersonModule.GetProjectName()) {
            Module = &ThirdPersonModule;
        } else if (Project == FirstPersonModule.GetProjectName()) {
            Module = &FirstPersonModule;
        } else {
            INFO("game project without a module in this check: " << Project);
            REQUIRE(Project.empty());
        }
        runtime::RuntimeConfig Config = MakeHeadlessSceneConfig("plana-system-access-check");
        Config.InitialScenePath = ScenePath;
        Config.GameModule = Module;
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(Config));
        // On regardless of build type (Runtime turns it on by default only in builds with asserts).
        Engine.GetSystems().SetAccessCheckEnabled(true);
        REQUIRE(Engine.StepFrames(30) == 30);

        std::string Report;
        for (const auto& Violation : Engine.GetSystems().GetAccessViolations()) {
            Report += Violation.System + ":";
            for (const std::string& Component : Violation.Components) {
                Report += " " + Component;
            }
            Report += "\n";
        }
        INFO("Scene " << ScenePath << " - add these components to the system's Reads or Writes:\n" << Report);
        CHECK(Report.empty());
        Engine.Shutdown();
    }
}
