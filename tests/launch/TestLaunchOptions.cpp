#include <catch2/catch_test_macros.hpp>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "plana/core/EnumNames.h"
#include "plana/games/first_person_sample/FirstPersonSampleModule.h"
#include "plana/launch/Launch.h"

namespace {

using plana::launch::LaunchBuild;
using plana::launch::ParseArgs;

struct ParseOutcome {
    bool Ok = false;
    plana::launch::LaunchOptions Options{};
    plana::core::ErrorCode Code = plana::core::ErrorCode::Internal;
    std::string ErrorMessage;
};

[[nodiscard]] ParseOutcome Parse(std::vector<std::string_view> Args, LaunchBuild Build = LaunchBuild::Development) {
    plana::core::Result<plana::launch::LaunchOptions> Parsed = ParseArgs(Args, Build);
    if (!Parsed) {
        return {.Ok = false, .Code = Parsed.error().Code, .ErrorMessage = Parsed.error().Message};
    }
    return {.Ok = true, .Options = std::move(*Parsed)};
}

[[nodiscard]] std::vector<char*> MakeArgv(std::vector<std::string>& Args) {
    std::vector<char*> Argv;
    Argv.reserve(Args.size());
    for (std::string& Arg : Args) {
        Argv.push_back(Arg.data());
    }
    return Argv;
}

}  // namespace

TEST_CASE("The option table has one row per option and every row is in --help", "[launch]") {
    std::set<std::string_view> Names;
    const std::string Help = plana::launch::GetUsageText(LaunchBuild::Development);
    const std::string ShippingHelp = plana::launch::GetUsageText(LaunchBuild::Shipping);
    for (const plana::launch::LaunchFlag& Flag : plana::launch::GetLaunchFlags()) {
        INFO(Flag.Name);
        CHECK(Names.insert(Flag.Name).second);
        CHECK(Flag.Apply != nullptr);
        if (Flag.Help.empty()) {
            continue;
        }
        CHECK(Help.find(Flag.Name) != std::string::npos);
        CHECK((ShippingHelp.find(std::string(Flag.Name) + " ") != std::string::npos) == !Flag.DevelopmentOnly);
    }
    CHECK(Names.contains("-h"));
}

TEST_CASE("Options parse into LaunchOptions and resolve their defaults", "[launch]") {
    const ParseOutcome Defaults = Parse({});
    REQUIRE(Defaults.Ok);
    CHECK(Defaults.Options.Mode == plana::runtime::RuntimeMode::Headless);
    CHECK_FALSE(Defaults.Options.RenderHeadless);
    CHECK(Defaults.Options.GetFrames() == 1u);
    CHECK(Defaults.Options.EnableHotReload);
    CHECK(Defaults.Options.ScenePath.empty());

    const ParseOutcome Parsed = Parse({
        "--frames",
        "10",
        "--warmup-frames",
        "2",
        "--seed",
        "0xABCD",
        "--no-hot-reload",
        "--no-validation",
        "--game-content-root",
        "scratch/game_content",
        "--content-root",
        "content",
        "--capture-dir",
        "scratch/captures",
        "--width",
        "320",
        "--height",
        "240",
        "--scene",
        "engine://scenes/default_sandbox.scene.json",
        "--language",
        "en",
        "--pseudo-localize",
        "--render",
        "--ui-screen",
        "engine://ui/pause_menu.ui.json",
        "--cook-shaders",
        "scratch/cooked_shaders",
    });
    REQUIRE(Parsed.Ok);
    CHECK(Parsed.Options.GetFrames() == 10u);
    CHECK(Parsed.Options.WarmupFrames == 2u);
    CHECK(Parsed.Options.Seed == 0xABCDu);
    CHECK_FALSE(Parsed.Options.EnableHotReload);
    CHECK_FALSE(Parsed.Options.EnableValidation);
    CHECK(Parsed.Options.GameContentRootDirectory == "scratch/game_content");
    CHECK(Parsed.Options.ContentRootDirectory == "content");
    CHECK(Parsed.Options.CaptureDirectory == "scratch/captures");
    CHECK(Parsed.Options.Width == 320u);
    CHECK(Parsed.Options.Height == 240u);
    CHECK(Parsed.Options.ScenePath == "engine://scenes/default_sandbox.scene.json");
    CHECK(Parsed.Options.ShaderCookDirectory == "scratch/cooked_shaders");

    const plana::runtime::RuntimeConfig Config = plana::launch::BuildRuntimeConfig(Parsed.Options);
    CHECK(Config.MaxFrames == 12u);
    CHECK(Config.TimingWarmupFrames == 2u);
    CHECK(Config.RandomSeed == 0xABCDu);
    CHECK(Config.Window.Width == 320u);
    CHECK(Config.InitialScenePath == "engine://scenes/default_sandbox.scene.json");
    CHECK(Config.UiLanguage == "en");
    CHECK(Config.UiPseudoLocalized);
    CHECK(Config.InitialUiScreenPath == "engine://ui/pause_menu.ui.json");
    CHECK_FALSE(Config.EnableAgentIpc);
    CHECK(Config.Graphics == plana::runtime::GraphicsMode::Required);
    CHECK(
        plana::launch::BuildRuntimeConfig(Parse({"--editor"}).Options).Graphics ==
        plana::runtime::GraphicsMode::Required
    );

    SECTION("a window runs until closed; requests and MCP run no frames by themselves") {
        CHECK(Parse({"--window"}).Options.GetFrames() == 0u);
        CHECK(Parse({"--mcp"}).Options.GetFrames() == 0u);
        CHECK(Parse({"--rpc", "{}"}).Options.GetFrames() == 0u);
        CHECK(Parse({"--agent-port", "0"}).Options.GetFrames() == 0u);
        CHECK(Parse({"--agent-port", "0", "--frames", "3"}).Options.GetFrames() == 3u);
        CHECK(Parse({"--rpc-file", "requests.jsonl"}).Options.RpcFilePath == "requests.jsonl");
    }
    SECTION("--editor opens a window and nothing else") {
        const ParseOutcome Editor = Parse({"--editor"});
        REQUIRE(Editor.Ok);
        CHECK(Editor.Options.LaunchEditor);
        CHECK(plana::launch::BuildRuntimeConfig(Editor.Options).Graphics == plana::runtime::GraphicsMode::Required);
        CHECK(plana::launch::BuildRuntimeConfig(Editor.Options).GameQuit == plana::runtime::GameQuitMode::StopPlay);
        CHECK(
            plana::launch::BuildRuntimeConfig(Parse({"--window"}).Options).GameQuit ==
            plana::runtime::GameQuitMode::EndProgram
        );
        CHECK(Editor.Options.Mode == plana::runtime::RuntimeMode::Window);
        CHECK_FALSE(Editor.Options.Maximized);
        CHECK(Parse({"--window", "--maximized"}).Options.Maximized);
        CHECK(Editor.Options.AiChatDirectory.empty());
        CHECK(Parse({"--editor", "--ai-chat-dir", "chat_2"}).Options.AiChatDirectory == "chat_2");
        CHECK_FALSE(Editor.Options.CrashedProcessId.has_value());
        CHECK(Parse({"--editor", "--after-crash", "4711"}).Options.CrashedProcessId == std::optional<plana::u32>{4711});
        CHECK(Parse({"--editor", "--after-restart", "12"}).Options.RestartedProcess == std::optional<plana::u32>{12});
        CHECK(Parse({"--editor", "--takes-over", "4711"}).Options.ReplacedProcess == std::optional<plana::u32>{4711});
        CHECK(plana::launch::BuildRuntimeConfig(Parse({"--save-dir", "saves_a"}).Options).SaveDirectory == "saves_a");
    }
    SECTION("image outputs render") {
        CHECK(Parse({"--capture", "a.png"}).Options.RenderHeadless);
        CHECK(Parse({"--render", "--inspect"}).Options.PrintInspectJson);
    }
    SECTION("agent options") {
        const ParseOutcome Agent = Parse({"--agent-port", "0"});
        REQUIRE(Agent.Ok);
        CHECK(Agent.Options.AgentPort == std::optional<plana::u16>{0});
        CHECK(plana::launch::BuildRuntimeConfig(Agent.Options).EnableAgentIpc);
        CHECK_FALSE(Parse({"--agent-port", "70000"}).Ok);
        CHECK_FALSE(Parse({"--connect-port", "19777"}).Ok);
        CHECK_FALSE(Parse({"--connect-running", "--mcp"}).Ok);
    }
    SECTION("a development window serves agents on a free port so a separate agent finds it; headless does not") {
        CHECK(Parse({"--window"}).Options.AgentPort == std::optional<plana::u16>{0});
        CHECK(Parse({"--editor"}).Options.AgentPort == std::optional<plana::u16>{0});
        CHECK(Parse({"--window", "--agent-port", "19777"}).Options.AgentPort == std::optional<plana::u16>{19777});
        CHECK_FALSE(Parse({}).Options.AgentPort.has_value());
        CHECK_FALSE(Parse({"--window"}, LaunchBuild::Shipping).Options.AgentPort.has_value());
    }
    SECTION("--log-level takes a level or Category=level") {
        const ParseOutcome Levels = Parse({"--log-level", "warn", "--log-level", "Physics=debug"});
        REQUIRE(Levels.Ok);
        REQUIRE(Levels.Options.LogLevels.size() == 2u);
        CHECK_FALSE(Levels.Options.LogLevels[0].Category.has_value());
        CHECK(Levels.Options.LogLevels[0].Level == plana::core::LogLevel::Warn);
        CHECK(Levels.Options.LogLevels[1].Category == plana::core::LogCategory::Physics);
        CHECK_FALSE(Parse({"--log-level", "Physic=debug"}).Ok);
        CHECK_FALSE(Parse({"--log-level", "loud"}).Ok);
    }
}

TEST_CASE("The write-movie option runs headless with rendering and a 15 s default", "[launch][movie]") {
    const ParseOutcome Default = Parse({"--write-movie", "scratch/video/clip"});
    REQUIRE(Default.Ok);
    CHECK(Default.Options.MovieDirectory == "scratch/video/clip");
    CHECK(Default.Options.RenderHeadless);
    CHECK(plana::launch::GetMovieFrames(Default.Options, plana::launch::BuildRuntimeConfig(Default.Options)) == 900u);
    CHECK(plana::launch::BuildRuntimeConfig(Default.Options).EnableFrameReadback);
    const ParseOutcome Short = Parse({"--write-movie", "clip", "--frames", "120"});
    CHECK(plana::launch::GetMovieFrames(Short.Options, plana::launch::BuildRuntimeConfig(Short.Options)) == 120u);
    CHECK_FALSE(Parse({"--window", "--write-movie", "clip"}).Ok);
    CHECK_FALSE(Parse({"--mcp", "--write-movie", "clip"}).Ok);
    CHECK_FALSE(Parse({"--write-movie", "clip", "--frames", "0"}).Ok);
    CHECK(plana::launch::BuildRuntimeConfig(Default.Options).DeterministicFrameDeltaSec == 0.0);

    const ParseOutcome HighRate = Parse({"--write-movie", "clip", "--frame-rate", "144"});
    REQUIRE(HighRate.Ok);
    CHECK(HighRate.Options.FrameRateHz == 144u);
    const plana::runtime::RuntimeConfig HighRateConfig = plana::launch::BuildRuntimeConfig(HighRate.Options);
    CHECK(plana::launch::GetMovieFrames(HighRate.Options, HighRateConfig) == 2160u);
    CHECK(HighRateConfig.DeterministicFrameDeltaSec == 1.0 / 144.0);
    CHECK(HighRateConfig.GetDeterministicFrameSec() == 1.0 / 144.0);
    CHECK(
        plana::launch::BuildRuntimeConfig(Default.Options).GetDeterministicFrameSec() ==
        plana::launch::BuildRuntimeConfig(Default.Options).GetFixedTimestepSec()
    );
    CHECK_FALSE(Parse({"--window", "--frame-rate", "144"}).Ok);

    const plana::runtime::GameProjectConfig SlowGame{.FixedTickHz = 30u};
    CHECK(
        plana::launch::GetMovieFrames(Default.Options, plana::launch::BuildRuntimeConfig(Default.Options, SlowGame)) ==
        450u
    );
    CHECK_FALSE(Parse({"--write-movie", "clip", "--frame-rate", "0"}).Ok);
}

TEST_CASE("The multiplayer options open or join a game and keep it running", "[launch][multiplayer]") {
    const ParseOutcome Host = Parse({"--host", "7777"});
    REQUIRE(Host.Ok);
    CHECK(Host.Options.HostPort == 7777u);
    CHECK(Host.Options.GetFrames() == 0u);
    CHECK_FALSE(plana::launch::BuildRuntimeConfig(Host.Options).Person.has_value());

    const ParseOutcome Join = Parse({"--join", "192.168.0.5", "--player", "ben"});
    REQUIRE(Join.Ok);
    CHECK(Join.Options.JoinAddress == "192.168.0.5");
    CHECK(Join.Options.GetFrames() == 0u);
    const auto Ben = plana::launch::BuildRuntimeConfig(Join.Options).Person;
    REQUIRE(Ben.has_value());
    CHECK(Ben == plana::launch::BuildRuntimeConfig(Parse({"--player", "ben"}).Options).Person);
    CHECK(Ben != plana::launch::BuildRuntimeConfig(Parse({"--player", "ann"}).Options).Person);

    CHECK_FALSE(Parse({"--host", "70000"}).Ok);
    CHECK_FALSE(Parse({"--host", "7777", "--join", "localhost"}).Ok);
}

TEST_CASE("Bad options fail with a message", "[launch]") {
    for (const std::vector<std::string_view>& Args : std::vector<std::vector<std::string_view>>{
             {"--headless"},
             {"--no-render"},
             {"--script", "a.jsonl"},
             {"--scene", "sandbox"},
             {"--scene", "empty"},
             {"--ui-screen", "engine://scenes/default_sandbox.scene.json"},
             {"--frames"},
             {"--frames", "abc"},
             {"--warmup-frames", "-1"},
             {"--width", "0"},
             {"--seed", "0x"},
             {"--frames", "18446744073709551615", "--warmup-frames", "1"},
             {"--tick-rate", "5"},
             {"--tick-rate", "500"},
             {"--ui-screen", "engine://ui/pause_menu.ui.json"},
             {"--maximized"},
         }) {
        const ParseOutcome Result = Parse(Args);
        INFO(Args.front());
        CHECK_FALSE(Result.Ok);
        CHECK_FALSE(Result.ErrorMessage.empty());
    }
    CHECK(Parse({"--help", "--not-an-option"}).Options.ShowHelp);
    CHECK(Parse({"--not-an-option"}).Code == plana::core::ErrorCode::NotFound);
    CHECK(Parse({"--frames", "abc"}).Code == plana::core::ErrorCode::InvalidData);
    CHECK(Parse({"--maximized"}).ErrorMessage.contains("--window"));
    CHECK(Parse({"--ui-screen", "engine://ui/pause_menu.ui.json"}).ErrorMessage.contains("--render"));
}

TEST_CASE("An unknown option names the closest one the build has", "[launch]") {
    CHECK(Parse({"--rpc-fil"}).ErrorMessage.contains("did you mean '--rpc-file'?"));
    CHECK(Parse({"--frames=3"}).ErrorMessage.contains("did you mean '--frames'?"));
    CHECK_FALSE(Parse({"--headless"}).ErrorMessage.contains("did you mean"));
    CHECK_FALSE(Parse({"--rpc-fil"}, LaunchBuild::Shipping).ErrorMessage.contains("--rpc-file"));
}

TEST_CASE("The tick-rate option replaces the game's fixed_tick_hz", "[launch][tick_rate]") {
    const plana::runtime::GameProjectConfig Game{.FixedTickHz = 60u};
    const ParseOutcome Plain = Parse({});
    REQUIRE(Plain.Ok);
    CHECK(plana::launch::BuildRuntimeConfig(Plain.Options, Game).Project.FixedTickHz == 60u);
    const ParseOutcome Fast = Parse({"--tick-rate", "120"});
    REQUIRE(Fast.Ok);
    const plana::runtime::RuntimeConfig FastConfig = plana::launch::BuildRuntimeConfig(Fast.Options, Game);
    CHECK(FastConfig.Project.FixedTickHz == 120u);
    CHECK(FastConfig.GetFixedTimestepSec() == 1.0 / 120.0);
    CHECK(Parse({"--tick-rate", "500"}).Code == plana::core::ErrorCode::InvalidData);
}

TEST_CASE("A shipped game neither validates the GPU, nor records input, nor watches files", "[launch]") {
    const ParseOutcome Shipping = Parse({"--window"}, LaunchBuild::Shipping);
    REQUIRE(Shipping.Ok);
    const plana::runtime::RuntimeConfig Shipped = plana::launch::BuildRuntimeConfig(Shipping.Options);
    CHECK_FALSE(Shipped.EnableGpuValidation);
    CHECK(Shipped.InputRecording == plana::runtime::InputRecordingMode::Off);
    CHECK_FALSE(Shipped.EnableHotReload);
    const ParseOutcome Development = Parse({"--window"});
    REQUIRE(Development.Ok);
    const plana::runtime::RuntimeConfig Developed = plana::launch::BuildRuntimeConfig(Development.Options);
    CHECK(Developed.EnableGpuValidation);
    CHECK(Developed.InputRecording == plana::runtime::InputRecordingMode::InputAndKeyframes);
    CHECK(Developed.EnableHotReload);
}

TEST_CASE("Shipping builds refuse development options", "[launch]") {
    CHECK(Parse({"--window", "--frames", "3"}, LaunchBuild::Shipping).Ok);
    for (const plana::launch::LaunchFlag& Flag : plana::launch::GetLaunchFlags()) {
        if (!Flag.DevelopmentOnly) {
            continue;
        }
        std::vector<std::string_view> Args{Flag.Name};
        if (!Flag.ValueName.empty()) {
            Args.emplace_back("1");
        }
        const ParseOutcome Result = Parse(Args, LaunchBuild::Shipping);
        INFO(Flag.Name);
        CHECK_FALSE(Result.Ok);
        CHECK(Result.Code == plana::core::ErrorCode::Unsupported);
        CHECK(Result.ErrorMessage.find("shipping") != std::string::npos);
    }
}

TEST_CASE("AddDefaultArgs: a game opens a window on its default scene unless it runs on its own", "[launch]") {
    constexpr std::string_view DefaultScene = "game://scenes/first_person_sample.scene.json";
    using plana::launch::AddDefaultArgs;
    CHECK(
        AddDefaultArgs({}, DefaultScene, true) ==
        std::vector<std::string>{"--window", "--maximized", "--scene", std::string(DefaultScene)}
    );
    CHECK(AddDefaultArgs({}, "", true) == std::vector<std::string>{"--window", "--maximized"});
    CHECK(AddDefaultArgs({}, DefaultScene, false) == std::vector<std::string>{"--scene", std::string(DefaultScene)});
    const std::vector<std::string_view> Frames{"--frames", "4"};
    CHECK(
        AddDefaultArgs(Frames, DefaultScene, true) ==
        std::vector<std::string>{"--frames", "4", "--scene", std::string(DefaultScene)}
    );
    const std::vector<std::string_view> Scene{"--scene", "engine://scenes/other.scene.json"};
    CHECK(
        AddDefaultArgs(Scene, DefaultScene, true) ==
        std::vector<std::string>{"--scene", "engine://scenes/other.scene.json", "--window", "--maximized"}
    );
    CHECK(AddDefaultArgs(Scene, DefaultScene, false) == std::vector<std::string>(Scene.begin(), Scene.end()));
    const std::vector<std::string_view> Sized{"--width", "640", "--height", "360"};
    CHECK(AddDefaultArgs(Sized, "", true) == std::vector<std::string>{"--width", "640", "--height", "360", "--window"});
    const std::vector<std::string_view> Editor{"--editor"};
    CHECK(AddDefaultArgs(Editor, "", true) == std::vector<std::string>{"--editor"});
    const std::vector<std::string_view> Help{"-h"};
    CHECK(AddDefaultArgs(Help, DefaultScene, true) == std::vector<std::string>{"-h"});

    std::vector<std::string> Main{"game", "--frames", "2"};
    std::vector<char*> Argv = MakeArgv(Main);
    CHECK(
        AddDefaultArgs(static_cast<plana::i32>(Argv.size()), Argv.data(), DefaultScene, true) ==
        std::vector<std::string>{"--frames", "2", "--scene", std::string(DefaultScene)}
    );
}

TEST_CASE("RunGame runs a shipping game headless and refuses development options", "[launch][games]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    plana::games::first_person_sample::FirstPersonSampleModule Module;
    const plana::runtime::GameProjectConfig Project{.DefaultScene = "game://scenes/first_person_sample.scene.json"};
    const std::string ContentRoot = plana::test::GetContentDirectory().string();
    const std::string GameContentRoot =
        (plana::test::GetContentDirectory().parent_path() / "games" / "first_person_sample" / "content").string();

    std::vector<std::string> Run{
        "first_person_sample",
        "--frames",
        "2",
        "--content-root",
        ContentRoot,
        "--game-content-root",
        GameContentRoot,
    };
    const auto RunGame = [&Module, &Project](std::vector<std::string> Args) {
        std::vector<char*> Argv = MakeArgv(Args);
        return plana::launch::RunGame(static_cast<plana::i32>(Argv.size()), Argv.data(), Module, Project);
    };
    CHECK(RunGame(Run) == 0);
    CHECK(RunGame({"first_person_sample", "--rpc", "{}"}) == 2);
    CHECK(RunGame({"first_person_sample", "--help"}) == 0);
}

TEST_CASE("Only a person's play draws its random seed; runs of agents and scripts repeat one", "[launch]") {
    const auto SeedOf = [](std::vector<std::string_view> Args) {
        const ParseOutcome Parsed = Parse(std::move(Args));
        REQUIRE(Parsed.Ok);
        return plana::launch::BuildRuntimeConfig(Parsed.Options).RandomSeed;
    };
    CHECK(SeedOf({"--window"}) == std::nullopt);
    CHECK(SeedOf({"--editor", "--agent-port", "0"}) == std::nullopt);
    CHECK(SeedOf({}) == plana::runtime::DefaultRandomSeed);
    CHECK(SeedOf({"--mcp", "--render"}) == plana::runtime::DefaultRandomSeed);
    CHECK(SeedOf({"--editor", "--mcp"}) == plana::runtime::DefaultRandomSeed);
    CHECK(SeedOf({"--window", "--rpc", "{}"}) == plana::runtime::DefaultRandomSeed);
    CHECK(SeedOf({"--window", "--frames", "60"}) == plana::runtime::DefaultRandomSeed);
    CHECK(SeedOf({"--window", "--seed", "7"}) == 7u);
}

TEST_CASE("The --check-content option opens no window and no scene", "[launch]") {
    const ParseOutcome Parsed =
        Parse({"--window", "--check-content", "--scene", "game://scenes/broken.scene.json"}, LaunchBuild::Shipping);
    REQUIRE(Parsed.Ok);
    CHECK(Parsed.Options.CheckContent);
    CHECK(Parsed.Options.Mode == plana::runtime::RuntimeMode::Headless);
    CHECK(Parsed.Options.ScenePath.empty());
}
