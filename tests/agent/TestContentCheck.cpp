#include <algorithm>
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <string_view>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/core/Json.h"
#include "plana/games/AllGameModules.h"
#include "plana/games/template_3d/Template3dModule.h"
#include "plana/runtime/ContentCheck.h"
#include "plana/runtime/Runtime.h"

namespace {

using namespace plana;

struct WrongFile {
    std::string_view Path;
    std::string_view Text;
    std::string_view Problem;
};

constexpr std::array WrongFiles = {
    WrongFile{.Path = "prefabs/broken.prefab.json", .Text = "{", .Problem = "parse error"},
    WrongFile{
        .Path = "prefabs/lamp.prefab.json",
        .Text =
            R"({"SchemaVersion": 5, "Entities": [{"Name": "Lamp", "Components": {"Transform": {"Positoin": [0, 0, 0]}}}]})",
        .Problem = "Positoin"
    },
    WrongFile{
        .Path = "scenes/yard.scene.json",
        .Text = R"({"SchemaVersion": 5, "Entities": [{"Name": "Lamp", "Components": {"Lihgt": {}}}]})",
        .Problem = "Lihgt"
    },
    WrongFile{
        .Path = "particles/sparks.particle.json",
        .Text = R"({"SchemaVersion": 1, "Emitters": 3})",
        .Problem = "Emitters"
    },
    WrongFile{
        .Path = "audio/hit.soundcue.json",
        .Text = R"({"SchemaVersion": 1, "Sounds": ["engine://audio/hum.wav"], "Volme": 1})",
        .Problem = "Volme"
    },
    WrongFile{
        .Path = "behaviors/guard.behavior.json",
        .Text = R"({"SchemaVersion": 1, "InitialState": "a", "States": 3})",
        .Problem = "States"
    },
    WrongFile{
        .Path = "sequences/intro.sequence.json",
        .Text = R"({"SchemaVersion": 1, "Tracks": 3})",
        .Problem = "Tracks"
    },
    WrongFile{.Path = "animation/hero.animgraph.json", .Text = R"({"Staets": {}})", .Problem = "Staets"},
    WrongFile{
        .Path = "ui/hud.ui.json",
        .Text = R"({"SchemaVersion": 5, "Screen": "hud", "Entities": [{"Name": "A", "Components": {"Txt": {}}}]})",
        .Problem = "Txt"
    },
    WrongFile{
        .Path = "ui/shop.ui.json",
        .Text =
            R"({"SchemaVersion": 5, "Screen": "shop", "Entities": [{"Name": "A", "Components": {"Text": {"Key": "shop.titel", "Style": "body"}}}]})",
        .Problem = "shop.titel"
    },
    WrongFile{
        .Path = "ui/coins.ui.json",
        .Text =
            R"({"SchemaVersion": 5, "Screen": "coins", "Entities": [{"Name": "A", "Components": {"Text": {"Key": "shop.coins", "Style": "body"}}}]})",
        .Problem = "{count}"
    },
    WrongFile{
        .Path = "ui/price.ui.json",
        .Text =
            R"({"SchemaVersion": 5, "Screen": "price", "Entities": [{"Name": "A", "Components": {"Text": {"Key": "shop.coins", "Args": {"count": 3, "cuont": 3}, "Style": "body"}}}]})",
        .Problem = "cuont"
    },
    WrongFile{.Path = "localization/fr.json", .Text = R"({"shop.coins": "{cuont} pièces"})", .Problem = "shop.coins"},
    WrongFile{.Path = "ui/styles.json", .Text = R"({"Txt": {}})", .Problem = "Txt"},
    WrongFile{.Path = "localization/en.json", .Text = R"({"menu.play": 3})", .Problem = "menu.play"},
    WrongFile{
        .Path = "tuning/input_bindngs.json",
        .Text = R"({"SchemaVersion": 1, "Values": {}})",
        .Problem = "game://tuning/input_bindings.json"
    },
    WrongFile{
        .Path = "tuning/render.json",
        .Text = R"({"SchemaVersion": 1, "Values": {"NoSuch": 1}})",
        .Problem = "NoSuch"
    },
    WrongFile{
        .Path = "playtests/run.playtest.json",
        .Text = R"({"SchemaVersion": 1, "Title": "Run", "Stpes": []})",
        .Problem = "Stpes"
    },
    WrongFile{
        .Path = "prefabs/crate.prefab.json",
        .Text =
            R"({"SchemaVersion": 5, "Entities": [{"Name": "Crate", "Components": {"Transform": {}, "Mesh": {"MeshAssetPath": "engine://primitives/Box"}}}]})",
        .Problem = "'engine://primitives/Box'"
    },
    WrongFile{
        .Path = "audio/step.soundcue.json",
        .Text = R"({"SchemaVersion": 1, "Sounds": ["game://audio/setp.wav"]})",
        .Problem = "'game://audio/setp.wav'"
    },
    WrongFile{
        .Path = "prefabs/chest.prefab.json",
        .Text =
            R"({"SchemaVersion": 5, "Entities": [{"Name": "Chest", "Components": {"Transform": {}, "Interactable": {"Actions": [{"Slot": "frnt"}], "Slots": [{"Slot": "front"}]}}}]})",
        .Problem = "unknown slot 'frnt' (known: front)"
    },
    WrongFile{
        .Path = "scenes/cellar.scene.json",
        .Text =
            R"({"SchemaVersion": 5, "Entities": [{"Name": "Lever", "Components": {"Transform": {}, "Interactable": {"Actions": [{"InputAction": "interct"}]}}}]})",
        .Problem = "unknown input action 'interct'"
    },
    WrongFile{
        .Path = "ui/hint.ui.json",
        .Text =
            R"({"SchemaVersion": 5, "Screen": "hint", "Entities": [{"Name": "Key", "Components": {"Node": {}, "ImageNode": {}, "InputPrompt": {"Action": "interct"}}}]})",
        .Problem = "'InputPrompt': unknown input action 'interct'"
    },
    WrongFile{
        .Path = "ui/log.ui.json",
        .Text =
            R"({"SchemaVersion": 5, "Screen": "log", "Entities": [{"Name": "Log", "Components": {"Node": {}, "ScrollPosition": {"Bar": "scrol"}}}]})",
        .Problem = "'ScrollPosition' bar 'scrol'"
    },
    WrongFile{.Path = "notes.json", .Text = "{}", .Problem = "nothing in the engine reads this file"},
};

void CheckAllContent(const runtime::RuntimeConfig& Config, gameplay::IGameModule* Module) {
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config, Module));
    agent::EditorCommandRegistry Commands(Engine);
    for (const runtime::ContentProblem& Problem : Commands.CheckContent().Problems) {
        FAIL_CHECK(
            (Module != nullptr ? Module->GetName() : "tests/content") << ": " << Problem.Path << ": " << Problem.Message
        );
    }
    Engine.Shutdown();
}

}  // namespace

TEST_CASE("content_check names every wrong JSON file with its field, and keeps the right ones", "[agent][content]") {
    const test::ScopedConsoleSilence Silence;
    const test::ScopedTemporaryDirectory Game("plana_content_check");
    for (const WrongFile& File : WrongFiles) {
        const std::filesystem::path Path = Game.Path / File.Path;
        std::filesystem::create_directories(Path.parent_path());
        std::ofstream(Path, std::ios::binary) << File.Text;
    }
    std::ofstream(Game.Path / "localization" / "ko.json", std::ios::binary) << R"({"shop.coins": "동전 {count}개"})";
    games::template_3d::Template3dModule Module;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-content-check");
    Config.GameContentRootDirectory = Game.Path.string();
    Config.EnableHotReload = true;  // so that the wrong config does not stop the start
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config, &Module));
    agent::EditorCommandRegistry Commands(Engine);

    const runtime::ContentCheck Check = Commands.CheckContent();
    for (const WrongFile& File : WrongFiles) {
        CAPTURE(File.Path);
        const auto Found = std::ranges::find_if(Check.Problems, [&File](const runtime::ContentProblem& Problem) {
            return Problem.Path.ends_with(File.Path) ||
                (Problem.Path == "UI styles" && Problem.Message.contains(File.Path));
        });
        REQUIRE(Found != Check.Problems.end());
        INFO(Found->Message);
        CHECK(Found->Message.contains(File.Problem));
    }
    CHECK(Check.Problems.size() == WrongFiles.size());
    CHECK(Check.CheckedFiles > WrongFiles.size());

    agent::AgentDispatcher Dispatcher(Commands, "test");
    const core::Json Reply = Dispatcher.ExecuteRequest(
        {{"jsonrpc", "2.0"}, {"id", 1}, {"method", "content_check"}, {"params", core::Json::MakeObject()}}
    );
    CHECK(Reply["result"]["Problems"].Size() == WrongFiles.size());
    Engine.Shutdown();
}

TEST_CASE("Every JSON file of the engine and of every game passes content_check", "[games][content]") {
    const test::ScopedConsoleSilence Silence;
    const runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-game-content");
    for (const std::unique_ptr<gameplay::IGameModule>& Module : games::CreateAllGameModules()) {
        CheckAllContent(Config, Module.get());
    }
    CheckAllContent(test::InTestGame(Config), nullptr);
}
