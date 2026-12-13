// One-shot sounds (plana/world/Sound.h): a SoundPlayRequest plays the file at its emitter, placed around the active
// camera every tick, and the stream closes when the sound ends.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>

#include "TestConsoleSilence.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "TestTemporaryPath.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/SceneSerializer.h"
#include "plana/world/Sound.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr const char* Blip = "engine://audio/blip.wav";

// The one playing sound's stream as the audio engine reports it.
[[nodiscard]] core::Json OnlyStream(runtime::Runtime& Engine) {
    const core::Json Streams = Engine.GetAudioEngine().Inspect()["streams"];
    REQUIRE(Streams.Size() == 1u);
    return Streams[usize{0}];
}

// A camera at the origin and an emitter in front of it, both made by the running game; returns the emitter.
world::EntityId SpawnListenerAndEmitter(world::World& World) {
    const world::EntityId Camera = World.Spawn("Camera");
    World.AddOrReplace<world::TransformComponent>(Camera);
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.AddOrReplace<world::ProjectionComponent>(Camera);
    const world::EntityId Emitter = World.Spawn("Emitter");
    World.AddOrReplace<world::TransformComponent>(Emitter).Position = {0.0, 0.0, -2.0};
    return Emitter;
}

}  // namespace

TEST_CASE(
    "A requested sound plays at its emitter, placed around the active camera, until it ends",
    "[runtime][audio]"
) {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-sound-play-test")));
    world::World& World = Engine.GetWorld();
    // The camera at the origin looks down -Z; the emitter stands 3 m to its right.
    const world::EntityId Camera = World.Spawn("Camera");
    World.AddOrReplace<world::TransformComponent>(Camera);
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.AddOrReplace<world::ProjectionComponent>(Camera);
    const world::EntityId Emitter = World.Spawn("Emitter");
    World.AddOrReplace<world::TransformComponent>(Emitter).Position = {3.0, 0.0, 0.0};
    REQUIRE(Engine.StepFrames(1) == 1ULL);

    World.SendRequest(
        world::SoundPlayRequest{.Sound = core::SoundPath(Blip), .Emitter = World.MakeRef(Emitter), .VolumeDb = -6.0f}
    );
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    const core::Json Started = OnlyStream(Engine);
    CHECK(Started["playing"] == true);
    CHECK(Started["pan"].AsF32() == 1.0f);
    // 1/3 by distance, 27/29 by the fade to 30 m, and -6 dB.
    CHECK(Started["gain"].AsF32().value_or(0.0f) == Catch::Approx((1.0f / 3.0f) * (27.0f / 29.0f) * 0.501187f));

    // It follows its emitter: straight ahead is centered, past the max distance silent.
    World.TryGet<world::TransformComponent>(Emitter)->Position = {0.0, 0.0, -2.0};
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(OnlyStream(Engine)["pan"].AsF32() == 0.0f);
    World.TryGet<world::TransformComponent>(Emitter)->Position = {0.0, 0.0, -40.0};
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(OnlyStream(Engine)["gain"].AsF32() == 0.0f);

    // The 0.1 s blip ends within a few ticks and its stream is closed.
    REQUIRE(Engine.StepFrames(10) == 10ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 0u);
    Engine.Shutdown();
}

TEST_CASE(
    "A sound keeps playing where its emitter was; one without an emitter or file is dropped",
    "[runtime][audio]"
) {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-sound-play-test")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Camera = World.Spawn("Camera");
    World.AddOrReplace<world::TransformComponent>(Camera);
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.AddOrReplace<world::ProjectionComponent>(Camera);
    const world::EntityId Emitter = World.Spawn("Emitter");
    World.AddOrReplace<world::TransformComponent>(Emitter).Position = {-2.0, 0.0, 0.0};
    REQUIRE(Engine.StepFrames(1) == 1ULL);

    World.SendRequest(world::SoundPlayRequest{.Sound = core::SoundPath(Blip), .Emitter = World.MakeRef(Emitter)});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    REQUIRE(World.Despawn(Emitter));
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    const core::Json Kept = OnlyStream(Engine);
    CHECK(Kept["pan"].AsF32() == -1.0f);
    CHECK(Kept["gain"].AsF32().value_or(0.0f) == Catch::Approx(0.5f * (28.0f / 29.0f)));

    World.SendRequest(world::SoundPlayRequest{.Sound = core::SoundPath(Blip), .Emitter = World.MakeRef(Emitter)});
    World.SendRequest(
        world::SoundPlayRequest{
            .Sound = core::SoundPath("engine://audio/missing.wav"),
            .Emitter = World.MakeRef(Camera)
        }
    );
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 1u);
    Engine.Shutdown();
}

TEST_CASE(
    "A scene change stops the sounds of the scene before and reads sound files again; a failed load keeps them",
    "[runtime][audio]"
) {
    const test::ScopedConsoleSilence Quiet;
    const test::ScopedTemporaryDirectory Content("plana_sound_scene_change");
    std::filesystem::create_directories(Content.Path / "scenes");
    std::filesystem::create_directories(Content.Path / "audio");
    std::filesystem::copy_file(test::GetContentDirectory() / "audio" / "blip.wav", Content.Path / "audio" / "blip.wav");
    runtime::RuntimeConfig Config = test::MakeHeadlessConfig("plana-sound-scene-change");
    Config.ContentRootDirectory = Content.Path.generic_string();
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(Config));
    const world::World Empty;
    const char* const ScenePath = "engine://scenes/empty.scene.json";
    REQUIRE(
        Engine.GetVfs().WriteTextAtomic(ScenePath, core::ToCanonicalJsonText(world::SceneSerializer::ToJson(Empty)))
    );
    REQUIRE(Engine.LoadScene(ScenePath));
    const auto PlayOne = [&](const char* Sound) {
        world::World& World = Engine.GetWorld();
        const world::EntityId Emitter = SpawnListenerAndEmitter(World);
        World.SendRequest(world::SoundPlayRequest{.Sound = core::SoundPath(Sound), .Emitter = World.MakeRef(Emitter)});
        REQUIRE(Engine.StepFrames(1) == 1ULL);
    };

    PlayOne(Blip);
    REQUIRE(Engine.GetAudioEngine().GetStreamCount() == 1u);
    REQUIRE_FALSE(Engine.LoadScene("engine://scenes/missing.scene.json"));
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 1u);
    REQUIRE(Engine.LoadScene(ScenePath));
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 0u);

    PlayOne(Blip);
    REQUIRE(Engine.GetAudioEngine().GetStreamCount() == 1u);
    Engine.ClearWorldScene();
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 0u);

    // A sound file added after it was missing is heard once the scene changes.
    REQUIRE(Engine.LoadScene(ScenePath));
    PlayOne("engine://audio/late.wav");
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 0u);
    std::filesystem::copy_file(Content.Path / "audio" / "blip.wav", Content.Path / "audio" / "late.wav");
    REQUIRE(Engine.LoadScene(ScenePath));
    PlayOne("engine://audio/late.wav");
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 1u);
    Engine.Shutdown();
}
