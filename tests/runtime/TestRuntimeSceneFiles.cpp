#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <filesystem>
#include <fstream>
#include <string>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Result.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SceneEditSet.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/TuningFile.h"
#include "plana/world/World.h"

using namespace plana;
using Catch::Matchers::ContainsSubstring;

namespace {

void CheckFails(const core::Result<void>& Outcome, core::ErrorCode Code, const char* Text) {
    REQUIRE_FALSE(Outcome);
    CHECK(Outcome.error().Code == Code);
    CHECK_THAT(Outcome.error().Message, ContainsSubstring(Text));
}

}  // namespace

TEST_CASE("Runtime scene and tuning files say why they cannot be loaded or saved", "[runtime][scene]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Content("plana_runtime_scene_files");
    std::filesystem::create_directories(Content.Path / "scenes");
    std::filesystem::create_directories(Content.Path / "tuning");

    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-runtime-scene-files");
    Config.ContentRootDirectory = Content.Path.generic_string();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    platform::VirtualFileSystem& Vfs = Engine.GetVfs();

    CheckFails(Engine.LoadScene("engine://scenes/missing.scene.json"), core::ErrorCode::NotFound, "not found");
    REQUIRE(Vfs.WriteTextAtomic("engine://scenes/broken.scene.json", "{"));
    CheckFails(
        Engine.LoadScene("engine://scenes/broken.scene.json"),
        core::ErrorCode::InvalidData,
        "is not valid JSON: parse error at line"
    );
    REQUIRE(Vfs.WriteTextAtomic("engine://scenes/array.scene.json", "[]"));
    REQUIRE_FALSE(Engine.LoadScene("engine://scenes/array.scene.json"));

    REQUIRE(Engine.GetWorld().FindTuning("render") != nullptr);
    CheckFails(
        world::LoadTuningFile(Engine.GetWorld(), "render", Vfs, "engine://tuning/missing.json"),
        core::ErrorCode::NotFound,
        "not found"
    );
    REQUIRE(Vfs.WriteTextAtomic("engine://tuning/broken.json", "{"));
    CheckFails(
        world::LoadTuningFile(Engine.GetWorld(), "render", Vfs, "engine://tuning/broken.json"),
        core::ErrorCode::InvalidData,
        "JSON"
    );

    const core::Result<core::Json> Recording = Engine.BuildInputRecording();
    REQUIRE_FALSE(Recording);
    CHECK(Recording.error().Code == core::ErrorCode::Refused);

    const world::World Empty;
    REQUIRE(Vfs.WriteTextAtomic(
        "engine://scenes/good.scene.json",
        core::ToCanonicalJsonText(world::SceneSerializer::ToJson(Empty))
    ));
    REQUIRE(Engine.LoadScene("engine://scenes/good.scene.json"));
    REQUIRE(Engine.SaveScene("engine://scenes/good.scene.json"));
    REQUIRE(Vfs.WriteTextAtomic("engine://scenes/good.scene.json", "{"));
    CheckFails(
        Engine.SaveScene("engine://scenes/good.scene.json"),
        core::ErrorCode::InvalidData,
        "no longer valid JSON"
    );
    REQUIRE(Engine.SaveScene("engine://scenes/copy.scene.json"));
    CHECK(Vfs.Exists("engine://scenes/copy.scene.json"));

    Engine.ClearWorldScene();
    CheckFails(Engine.SaveScene("engine://scenes"), core::ErrorCode::IoFailed, "atomic write failed");
    REQUIRE_FALSE(world::SaveTuningFile(Engine.GetWorld(), "render", Vfs, "engine://scenes"));
    Engine.Shutdown();
}

TEST_CASE("Runtime does not start when its first scene cannot be loaded", "[runtime][scene]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    runtime::Runtime Engine;
    CHECK_FALSE(Engine.Initialize(test::MakeHeadlessConfig("plana-missing-first-scene", "engine://scenes/none.json")));
}

TEST_CASE("Saving refuses while the loaded scene file cannot be read, and keeps the edits", "[runtime][scene]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Content("plana_runtime_scene_unreadable");
    std::filesystem::create_directories(Content.Path / "scenes");
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-runtime-scene-unreadable");
    Config.ContentRootDirectory = Content.Path.generic_string();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    platform::VirtualFileSystem& Vfs = Engine.GetVfs();

    world::World Authored;
    const world::EntityId AuthoredA = Authored.Spawn("A");
    Authored.AddOrReplace<world::TransformComponent>(AuthoredA);
    const world::EntityId AuthoredB = Authored.Spawn("B");
    Authored.AddOrReplace<world::TransformComponent>(AuthoredB);
    const core::Uuid UuidA = Authored.GetUuid(AuthoredA);
    const core::Uuid UuidB = Authored.GetUuid(AuthoredB);
    const std::string ScenePath = "engine://scenes/two.scene.json";
    REQUIRE(Vfs.WriteTextAtomic(ScenePath, core::ToCanonicalJsonText(world::SceneSerializer::ToJson(Authored))));
    REQUIRE(Engine.LoadScene(ScenePath));

    world::World& World = Engine.GetWorld();
    const world::EntityId A = World.FindEntityByUuid(UuidA);
    REQUIRE(World.IsAlive(A));
    World.GetOrAdd<world::NameComponent>(A).Name = "Renamed";
    Engine.GetSceneEdits().RecordName(World, A);

    const std::filesystem::path Physical = Content.Path / "scenes" / "two.scene.json";
    const std::filesystem::path Aside = Content.Path / "two.scene.json.aside";
    std::filesystem::rename(Physical, Aside);
    CheckFails(Engine.SaveScene(ScenePath), core::ErrorCode::NotFound, "can no longer be read");
    CHECK_FALSE(Vfs.Exists(ScenePath));
    CHECK(Engine.GetSceneEdits().GetEntityCount() == 1u);

    std::filesystem::rename(Aside, Physical);
    REQUIRE(Engine.SaveScene(ScenePath));
    world::World Reloaded;
    const plana::core::Result<std::string> SavedRead = Vfs.ReadText(ScenePath);
    REQUIRE(SavedRead);
    const std::string& Saved = *SavedRead;
    REQUIRE(world::SceneSerializer::FromJson(Reloaded, test::ValueOf(core::Json::Parse(Saved))));
    const auto* SavedA = Reloaded.TryGet<world::NameComponent>(Reloaded.FindEntityByUuid(UuidA));
    REQUIRE(SavedA != nullptr);
    CHECK(SavedA->Name == "Renamed");
    CHECK(Reloaded.IsAlive(Reloaded.FindEntityByUuid(UuidB)));

    REQUIRE(Engine.StepFrame());
    const core::Result<core::Json> Recording = Engine.BuildInputRecording();
    REQUIRE(Recording);
    CHECK(core::ToCompactJsonText((*Recording)["start_scene"]).find("Renamed") != std::string::npos);
    Engine.Shutdown();
}

TEST_CASE("Runtime does not start with a tuning file it cannot read", "[runtime][tuning]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Content("plana_runtime_bad_tuning");
    std::filesystem::create_directories(Content.Path / "tuning");
    std::ofstream(Content.Path / "tuning" / "spring_bone.json") << R"({"schema_version": 1, "values": {"no_such": 1}})";
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-runtime-bad-tuning");
    Config.ContentRootDirectory = Content.Path.generic_string();
    runtime::Runtime Engine;
    CheckFails(Engine.Initialize(Config), core::ErrorCode::InvalidData, "engine://tuning/spring_bone.json");
}

TEST_CASE("Runtime says where a tuning file in the old config folder belongs", "[runtime][tuning]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Content("plana_runtime_old_tuning_folder");
    std::filesystem::create_directories(Content.Path / "config");
    std::ofstream(Content.Path / "config" / "spring_bone.json") << R"({"schema_version": 1, "values": {}})";
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-runtime-old-tuning-folder");
    Config.ContentRootDirectory = Content.Path.generic_string();
    runtime::Runtime Engine;
    CheckFails(
        Engine.Initialize(Config),
        core::ErrorCode::InvalidData,
        "engine://config/spring_bone.json: move this file to engine://tuning/spring_bone.json"
    );
}
