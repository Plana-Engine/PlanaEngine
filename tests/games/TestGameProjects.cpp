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
    Scene["RequiredGameModule"] = "third_person_sample";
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
    Config.Graphics = plana::runtime::GraphicsMode::Off;
    Config.ContentRootDirectory = plana::test::GetContentDirectory().string();
    Config.InitialScenePath = ScenePath.generic_string();
    Config.DeterministicClock = true;
    Config.WorkerThreads = 2;
    return Config;
}

}  // namespace

TEST_CASE("Scene RequiredGameModule header round-trips and is validated", "[games][world][scene][game_project]") {
    using namespace plana;

    world::World Source;
    Source.SetSceneName("needs_module");
    Source.SetRequiredGameModule("third_person_sample");
    REQUIRE(Source.Spawn("Probe").IsValid());

    const plana::core::Json Saved = world::SceneSerializer::ToJson(Source);
    REQUIRE(Saved.Contains("RequiredGameModule"));
    CHECK(Saved["RequiredGameModule"] == "third_person_sample");

    world::World Loaded;
    REQUIRE(world::SceneSerializer::FromJson(Loaded, Saved));
    CHECK(Loaded.GetRequiredGameModule() == "third_person_sample");

    world::World EngineOnly;
    EngineOnly.SetSceneName("engine_only");
    CHECK_FALSE(world::SceneSerializer::ToJson(EngineOnly).Contains("RequiredGameModule"));

    plana::core::Json Bad = Saved;
    Bad["RequiredGameModule"] = 42;
    world::World Rejected;
    const plana::core::Result<void> Refused = world::SceneSerializer::FromJson(Rejected, Bad);
    REQUIRE_FALSE(Refused);
    CHECK(Refused.error().Message.find("RequiredGameModule") != std::string::npos);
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
        CHECK(Inspect["GameModule"]["Active"] == "");
        CHECK(Inspect["GameModule"]["SceneRequired"] == "third_person_sample");
        CHECK(Inspect["GameModule"]["SceneMismatch"] == true);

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
        CHECK(Engine.Inspect()["GameModule"]["Active"] == "third_person_sample");
        CHECK(Engine.BuildCaptureMetadata()["GameModule"] == "third_person_sample");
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
        CHECK(Description["SchemaVersion"] == 1);
        for (const char* Key :
             {"Name", "DisplayName", "Executable", "ModuleTarget", "ModuleHeader", "ModuleClass", "DefaultScene"}) {
            INFO("key: " << Key);
            REQUIRE(Description.Contains(Key));
            REQUIRE(Description[Key].IsString());
            CHECK_FALSE(Description[Key].AsString()->empty());
        }
        CHECK(Description["Name"] == DescriptorPath.parent_path().filename().string());
        for (const char* Key :
             {"FixedTickHz",
              "GravityMps2",
              "MaxPhysicsBodies",
              "MaxContacts",
              "UiReferenceWidthPixels",
              "UiReferenceHeightPixels"}) {
            INFO("key: " << Key);
            REQUIRE(Description.Contains(Key));
            CHECK(Description[Key].IsNumber());
        }
        REQUIRE(Description["Languages"].IsArray());
        CHECK(Description["Languages"].Size() > 0u);
        bool DefaultListed = false;
        for (const plana::core::Json& Language : Description["Languages"].Elements()) {
            DefaultListed = DefaultListed || Language == Description["DefaultLanguage"];
        }
        CHECK(DefaultListed);

        constexpr std::string_view EnginePrefix = "engine://";
        constexpr std::string_view GamePrefix = "game://";
        const std::string DefaultScene = *Description["DefaultScene"].AsString();
        std::filesystem::path ScenePath;
        if (DefaultScene.starts_with(EnginePrefix)) {
            ScenePath = plana::test::GetContentDirectory() / DefaultScene.substr(EnginePrefix.size());
        } else {
            REQUIRE(DefaultScene.starts_with(GamePrefix));
            ScenePath = DescriptorPath.parent_path() / "content" / DefaultScene.substr(GamePrefix.size());
        }
        REQUIRE(std::filesystem::exists(ScenePath));
        const plana::core::Json Scene = ReadJsonFile(ScenePath);
        REQUIRE(Scene.Contains("RequiredGameModule"));
        CHECK(Scene["RequiredGameModule"] == Description["Name"]);
    }

    const plana::core::Json ThirdPerson =
        ReadJsonFile(GetSourceRoot() / "games/third_person_sample/plana_project.json");
    const plana::games::third_person_sample::ThirdPersonSampleModule Module;
    CHECK(ThirdPerson["Name"] == std::string(Module.GetName()));
    CHECK_FALSE(ThirdPerson.Contains("GameModule"));
    CHECK(ThirdPerson["ModuleClass"] == "plana::games::third_person_sample::ThirdPersonSampleModule");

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

    const plana::platform::ProcessLaunchOptions Options{
        .ExecutablePath = R"(bin\plana_third_person_sample.exe)",
        .Arguments =
            {"--scene", "game://scenes/third_person_sample.scene.json", "--content-root", R"(C:\Plana Content)"},
    };
    CHECK(
        plana::platform::BuildWindowsCommandLine(Options) ==
        R"(bin\plana_third_person_sample.exe --scene game://scenes/third_person_sample.scene.json --content-root "C:\Plana Content")"
    );
}
