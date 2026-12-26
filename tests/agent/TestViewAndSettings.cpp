// How the person looks at the world is no project setting, and a setting is unsaved exactly while it differs from its
// file.

#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <fstream>
#include <string>
#include <string_view>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/agent/EditSource.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/UndoStack.h"
#include "plana/agent/UnsavedWork.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

// An engine whose settings, its own and the game's, are in one temporary folder.
struct SettingsEditor {
    test::ScopedConsoleSilence ConsoleSilence;
    test::ScopedTemporaryDirectory Content{"plana_view_and_settings"};
    runtime::Runtime Engine;
    agent::EditorCommandRegistry Commands{Engine};

    SettingsEditor() {
        std::filesystem::create_directories(Content.Path / "tuning");
    }
    ~SettingsEditor() {
        Engine.Shutdown();
    }
    SettingsEditor(const SettingsEditor&) = delete;
    SettingsEditor& operator=(const SettingsEditor&) = delete;

    void Start() {
        runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-view-and-settings");
        Config.ContentRootDirectory = Content.Path.string();
        Config.GameContentRootDirectory = Content.Path.string();
        Config.EnableHotReload = true;
        REQUIRE(Engine.Initialize(Config));
    }
    [[nodiscard]] std::filesystem::path FileOf(std::string_view Domain) const {
        return Content.Path / "tuning" / (std::string(Domain) + ".json");
    }
    void WriteConfig(std::string_view Domain, const core::Json& Values) const {
        std::ofstream(FileOf(Domain)) << core::ToCanonicalJsonText({{"schema_version", 1}, {"values", Values}});
    }
    [[nodiscard]] core::Json ReadConfig(std::string_view Domain) const {
        return test::ValueOf(
            core::Json::Parse(
                test::ValueOf(Engine.GetVfs().ReadText("engine://tuning/" + std::string(Domain) + ".json"))
            )
        )["values"];
    }
    [[nodiscard]] core::Result<core::Json> Try(std::string_view Command, const core::Json& Params) {
        return Commands.Invoke(Command, Params, agent::EditSource::Person());
    }
    void Do(std::string_view Command, const core::Json& Params = core::Json::MakeObject()) {
        const core::Result<core::Json> Done = Try(Command, Params);
        INFO(Command << ": " << test::WhyFailed(Done));
        REQUIRE(Done.has_value());
    }
    void Patch(std::string_view Domain, const core::Json& Values) {
        Do("tuning_patch", {{"domain", std::string(Domain)}, {"patch", Values}});
    }
    void Save(std::string_view Domain) {
        Do("tuning_save", {{"domain", std::string(Domain)}});
    }
    [[nodiscard]] core::Json Read(std::string_view Domain, std::string_view Field) const {
        return Engine.GetWorld().TuningToJson(Domain, core::FieldFilter::Saved)[Field];
    }
    [[nodiscard]] std::vector<std::string> ListUnsaved() const {
        return agent::FindUnsavedWork(Engine, agent::WorkLostBy::Quitting).Tunings;
    }
};

[[nodiscard]] core::Json Wireframe() {
    return {{"visualization_mode", "Wireframe"}};
}

}  // namespace

TEST_CASE("A saved setting taken back by undo is unsaved again", "[agent][tuning]") {
    SettingsEditor Editor;
    Editor.Start();
    Editor.Patch("spring_bone", {{"reference_rate_hz", 77.0}});
    Editor.Save("spring_bone");
    CHECK(Editor.ListUnsaved().empty());
    Editor.Do("edit_undo");
    CHECK(Editor.ListUnsaved() == std::vector<std::string>{"spring_bone"});
    Editor.Save("spring_bone");
    CHECK(Editor.ListUnsaved().empty());
    Editor.Do("edit_redo");
    CHECK(Editor.ListUnsaved() == std::vector<std::string>{"spring_bone"});
}

TEST_CASE("How the world is viewed is not in the config file and is never unsaved", "[agent][tuning]") {
    SettingsEditor Editor;
    Editor.Start();
    Editor.Patch("render", Wireframe());
    Editor.Patch("debug_draw", {{"physics_colliders", true}});
    CHECK(Editor.ListUnsaved().empty());
    Editor.Patch("render", {{"auto_exposure_enabled", false}});
    Editor.Save("render");
    CHECK(Editor.ReadConfig("render") == core::Json{{"auto_exposure_enabled", false}});

    // Nor does a file that changes outside switch the view back.
    Editor.WriteConfig("render", {{"auto_exposure_enabled", true}});
    REQUIRE(Editor.Engine.PollHotReload() == 1u);
    CHECK(Editor.Read("render", "auto_exposure_enabled") == core::Json(true));
    CHECK(Editor.Read("render", "visualization_mode") == core::Json("Wireframe"));
}

TEST_CASE("Changing the view is no undo step and keeps what can be redone", "[agent][tuning][undo]") {
    SettingsEditor Editor;
    Editor.Start();
    Editor.Patch("spring_bone", {{"reference_rate_hz", 77.0}});
    Editor.Do("edit_undo");
    Editor.Patch("render", Wireframe());
    CHECK(Editor.Commands.GetUndoStack().GetSteps().empty());
    Editor.Do("edit_redo");
    CHECK(test::ValueOf(Editor.Read("spring_bone", "reference_rate_hz").AsF64()) == 77.0);
    CHECK(Editor.Read("render", "visualization_mode") == core::Json("Wireframe"));
}

TEST_CASE("A setting changed right after a save is not read back from the saved file", "[agent][tuning]") {
    SettingsEditor Editor;
    Editor.WriteConfig("spring_bone", {{"reference_rate_hz", 20.0}});
    Editor.Start();
    Editor.Patch("spring_bone", {{"reference_rate_hz", 77.0}});
    Editor.Save("spring_bone");
    Editor.Patch("spring_bone", {{"reference_rate_hz", 88.0}});
    CHECK(Editor.Engine.PollHotReload() == 0u);
    CHECK(test::ValueOf(Editor.Read("spring_bone", "reference_rate_hz").AsF64()) == 88.0);
}

TEST_CASE("A config file that cannot be read is not replaced by a save", "[agent][tuning]") {
    SettingsEditor Editor;
    constexpr std::string_view Broken = "<<<<<<< HEAD\n{";
    SECTION("broken before the start") {
        std::ofstream(Editor.FileOf("spring_bone"), std::ios::binary) << Broken;
        Editor.Start();
    }
    SECTION("broken while the Editor runs") {
        Editor.WriteConfig("spring_bone", {{"reference_rate_hz", 20.0}});
        Editor.Start();
        std::ofstream(Editor.FileOf("spring_bone"), std::ios::binary) << Broken;
        Editor.Engine.PollHotReload();
    }
    Editor.Patch("spring_bone", {{"reference_rate_hz", 77.0}});
    const core::Json Save{{"domain", "spring_bone"}};
    CHECK_FALSE(Editor.Try("tuning_save", Save).has_value());
    CHECK(test::ValueOf(Editor.Engine.GetVfs().ReadText("engine://tuning/spring_bone.json")) == Broken);

    Editor.WriteConfig("spring_bone", {{"max_tail_speed_mps", 99.0}});
    REQUIRE(Editor.Engine.PollHotReload() == 1u);
    CHECK(Editor.Try("tuning_save", Save).has_value());
}
