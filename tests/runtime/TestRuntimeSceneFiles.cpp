#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_string.hpp>
#include <filesystem>
#include <string>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Result.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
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
    std::filesystem::create_directories(Content.Path / "config");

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
        "invalid JSON syntax"
    );
    REQUIRE(Vfs.WriteTextAtomic("engine://scenes/array.scene.json", "[]"));
    REQUIRE_FALSE(Engine.LoadScene("engine://scenes/array.scene.json"));

    REQUIRE(Engine.GetWorld().FindTuning("render") != nullptr);
    CheckFails(
        world::LoadTuningFile(Engine.GetWorld(), "render", Vfs, "engine://config/missing.json"),
        core::ErrorCode::NotFound,
        "not found"
    );
    REQUIRE(Vfs.WriteTextAtomic("engine://config/broken.json", "{"));
    CheckFails(
        world::LoadTuningFile(Engine.GetWorld(), "render", Vfs, "engine://config/broken.json"),
        core::ErrorCode::InvalidData,
        "JSON"
    );

    // Nothing has ticked since the scene started, so there is nothing to record.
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
    // The loaded file broke on disk since: saving would lose it, so nothing is written.
    REQUIRE(Vfs.WriteTextAtomic("engine://scenes/good.scene.json", "{"));
    CheckFails(
        Engine.SaveScene("engine://scenes/copy.scene.json"),
        core::ErrorCode::InvalidData,
        "no longer valid JSON"
    );
    CHECK_FALSE(Vfs.Exists("engine://scenes/copy.scene.json"));

    // A folder where the file should go cannot be written over.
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
