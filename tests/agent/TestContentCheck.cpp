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
    WrongFile{"prefabs/broken.prefab.json", "{", "parse error"},
    WrongFile{
        "prefabs/lamp.prefab.json",
        R"({"schema_version": 5, "entities": [{"name": "Lamp", "components": {"Transform": {"positoin": [0, 0, 0]}}}]})",
        "positoin"
    },
    WrongFile{
        "scenes/yard.scene.json",
        R"({"schema_version": 5, "entities": [{"name": "Lamp", "components": {"Lihgt": {}}}]})",
        "Lihgt"
    },
    WrongFile{"particles/sparks.particle.json", R"({"schema_version": 1, "emitters": 3})", "emitters"},
    WrongFile{
        "audio/hit.soundcue.json",
        R"({"schema_version": 1, "sounds": ["engine://audio/hum.wav"], "volme": 1})",
        "volme"
    },
    WrongFile{"behaviors/guard.behavior.json", R"({"schema_version": 1, "initial_state": "a", "states": 3})", "states"},
    WrongFile{"sequences/intro.sequence.json", R"({"schema_version": 1, "tracks": 3})", "tracks"},
    WrongFile{"animation/hero.animgraph.json", R"({"staets": {}})", "staets"},
    WrongFile{
        "ui/hud.ui.json",
        R"({"schema_version": 5, "screen": "hud", "entities": [{"name": "A", "components": {"Txt": {}}}]})",
        "Txt"
    },
    WrongFile{"ui/styles.json", R"({"txt": {}})", "txt"},
    WrongFile{"localization/en.json", R"({"menu.play": 3})", "menu.play"},
    WrongFile{
        "config/input_bindngs.json",
        R"({"schema_version": 1, "values": {}})",
        "game://config/input_bindings.json"
    },
    WrongFile{"config/render.json", R"({"schema_version": 1, "values": {"no_such": 1}})", "no_such"},
    WrongFile{"playtests/run.playtest.json", R"({"schema_version": 1, "title": "Run", "stpes": []})", "stpes"},
    WrongFile{"notes.json", "{}", "nothing in the engine reads this file"},
};

}  // namespace

TEST_CASE("content_check names every wrong JSON file with its field, and keeps the right ones", "[agent][content]") {
    const test::ScopedConsoleSilence Silence;
    const test::ScopedTemporaryDirectory Game("plana_content_check");
    for (const WrongFile& File : WrongFiles) {
        const std::filesystem::path Path = Game.Path / File.Path;
        std::filesystem::create_directories(Path.parent_path());
        std::ofstream(Path, std::ios::binary) << File.Text;
    }
    games::template_3d::Template3dModule Module;
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-content-check");
    Config.GameModule = &Module;
    Config.GameContentRootDirectory = Game.Path.string();
    Config.EnableHotReload = true;  // so that the wrong config does not stop the start
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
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
    CHECK(Reply["result"]["problems"].Size() == WrongFiles.size());
    Engine.Shutdown();
}

TEST_CASE("Every JSON file of the engine and of every game passes content_check", "[games][content]") {
    const test::ScopedConsoleSilence Silence;
    for (const std::unique_ptr<gameplay::IGameModule>& Module : games::CreateAllGameModules()) {
        runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-game-content");
        Config.GameModule = Module.get();
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(Config));
        agent::EditorCommandRegistry Commands(Engine);
        for (const runtime::ContentProblem& Problem : Commands.CheckContent().Problems) {
            FAIL_CHECK(Module->GetName() << ": " << Problem.Path << ": " << Problem.Message);
        }
        Engine.Shutdown();
    }
}
