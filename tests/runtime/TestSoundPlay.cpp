#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "TestValueOf.h"
#include "plana/anim/AnimationTypes.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/Json.h"
#include "plana/gameplay/GameState.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/Components.h"
#include "plana/world/Sound.h"
#include "plana/world/SystemScheduler.h"
#include "plana/world/SystemWorld.h"
#include "plana/world/World.h"

using namespace plana;

namespace {

constexpr const char* Blip = "engine://audio/blip.soundcue.json";
constexpr const char* Hum = "engine://audio/hum.soundcue.json";

[[nodiscard]] core::Json OnlyStream(runtime::Runtime& Engine) {
    const core::Json Streams = Engine.GetAudioEngine().Inspect()["streams"];
    REQUIRE(Streams.Size() == 1u);
    return Streams[usize{0}];
}

world::EntityRef WalkerRef{};

void WriteWalkerFootsteps(world::SystemWorld<world::Reads<>, world::Writes<anim::AnimationNotifyMessage>>& View) {
    View.WriteMessage(anim::AnimationNotifyMessage{.Source = WalkerRef, .EventName = "FootstepLeft"_id});
    View.WriteMessage(anim::AnimationNotifyMessage{.Source = WalkerRef, .EventName = "Land"_id});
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
    const world::EntityId Camera = World.Spawn("Camera");
    World.AddOrReplace<world::TransformComponent>(Camera);
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.AddOrReplace<world::ProjectionComponent>(Camera);
    const world::EntityId Emitter = World.Spawn("Emitter");
    World.AddOrReplace<world::TransformComponent>(Emitter, world::TransformComponent{.Position = {3.0, 0.0, 0.0}});
    REQUIRE(Engine.StepFrames(1) == 1ULL);

    World.SendRequest(world::SoundPlayRequest{.Cue = core::SoundCuePath(Blip), .Emitter = World.MakeRef(Emitter)});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    const core::Json Started = OnlyStream(Engine);
    CHECK(Started["playing"] == true);
    CHECK(Started["pan"].AsF32() == 1.0f);
    CHECK(test::ValueOf(Started["gain"].AsF32()) == Catch::Approx((1.0f / 3.0f) * (27.0f / 29.0f)));

    {
        auto Edited = World.Get<world::TransformComponent>(Emitter);
        Edited.Position = {0.0, 0.0, -2.0};
        World.Set(Emitter, Edited);
    }
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(OnlyStream(Engine)["pan"].AsF32() == 0.0f);
    {
        auto Edited = World.Get<world::TransformComponent>(Emitter);
        Edited.Position = {0.0, 0.0, -40.0};
        World.Set(Emitter, Edited);
    }
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(OnlyStream(Engine)["gain"].AsF32() == 0.0f);

    REQUIRE(Engine.StepFrames(10) == 10ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 0u);
    Engine.Shutdown();
}

TEST_CASE("A sound keeps playing where its emitter was; one without an emitter or cue is dropped", "[runtime][audio]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-sound-play-test")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Camera = World.Spawn("Camera");
    World.AddOrReplace<world::TransformComponent>(Camera);
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.AddOrReplace<world::ProjectionComponent>(Camera);
    const world::EntityId Emitter = World.Spawn("Emitter");
    World.AddOrReplace<world::TransformComponent>(Emitter, world::TransformComponent{.Position = {-2.0, 0.0, 0.0}});
    REQUIRE(Engine.StepFrames(1) == 1ULL);

    World.SendRequest(world::SoundPlayRequest{.Cue = core::SoundCuePath(Blip), .Emitter = World.MakeRef(Emitter)});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    REQUIRE(World.IsAlive(Emitter));
    World.Despawn(Emitter);
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    const core::Json Kept = OnlyStream(Engine);
    CHECK(Kept["pan"].AsF32() == -1.0f);
    CHECK(test::ValueOf(Kept["gain"].AsF32()) == Catch::Approx(0.5f * (28.0f / 29.0f)));

    World.SendRequest(world::SoundPlayRequest{.Cue = core::SoundCuePath(Blip), .Emitter = World.MakeRef(Emitter)});
    World.SendRequest(
        world::SoundPlayRequest{
            .Cue = core::SoundCuePath("engine://audio/missing.soundcue.json"),
            .Emitter = World.MakeRef(Camera)
        }
    );
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 1u);
    Engine.Shutdown();
}

TEST_CASE("A 2D sound plays centered and plays on through a scene change", "[runtime][audio]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-sound-play-test")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Camera = World.Spawn("Camera");
    World.AddOrReplace<world::TransformComponent>(Camera, world::TransformComponent{.Position = {50.0, 0.0, 0.0}});
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.AddOrReplace<world::ProjectionComponent>(Camera);
    const world::EntityId Emitter = World.Spawn("Emitter");
    World.AddOrReplace<world::TransformComponent>(Emitter, world::TransformComponent{.Position = {52.0, 0.0, 0.0}});
    REQUIRE(Engine.StepFrames(1) == 1ULL);

    World.SendRequest(world::SoundPlayRequest{.Cue = core::SoundCuePath(Hum), .Spatial = false});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    const core::Json Flat = OnlyStream(Engine);
    CHECK(Flat["playing"] == true);
    CHECK(Flat["pan"].AsF32() == 0.0f);
    CHECK(Flat["gain"].AsF32() == 1.0f);
    CHECK(Flat["through_effects"] == false);

    World.SendRequest(world::SoundPlayRequest{.Cue = core::SoundCuePath(Hum), .Emitter = World.MakeRef(Emitter)});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    REQUIRE(Engine.GetAudioEngine().GetStreamCount() == 2u);
    Engine.ClearWorldScene();
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(OnlyStream(Engine)["pan"].AsF32() == 0.0f);
    Engine.Shutdown();
}

TEST_CASE(
    "An entity with a FootstepSoundComponent is heard on each footstep notify of its animation",
    "[runtime][audio]"
) {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-sound-play-test")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Walker = World.Spawn("Walker");
    World.AddOrReplace<world::TransformComponent>(Walker);
    World.AddOrReplace<world::FootstepSoundComponent>(Walker).Cue = core::SoundCuePath(Blip);
    WalkerRef = World.MakeRef(Walker);
    REQUIRE(Engine.GetSystemScheduler().AddSystem(
        world::MakeSystem(
            {.Name = "test.walker_footsteps", .Stage = world::SystemStage::Animation, .After = {"anim.finish"}},
            &WriteWalkerFootsteps
        )
    ));

    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 1u);
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 2u);
    World.Remove<world::FootstepSoundComponent>(Walker);
    REQUIRE(Engine.StepFrames(20) == 20ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 0u);
    Engine.Shutdown();
}

TEST_CASE("A sound behind a wall plays quieter and muffled, and clears when the wall is gone", "[runtime][audio]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-sound-play-test")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Camera = World.Spawn("Camera");
    World.AddOrReplace<world::TransformComponent>(Camera, world::TransformComponent{.Position = {0.0, 1.0, 0.0}});
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.AddOrReplace<world::ProjectionComponent>(Camera);
    const world::EntityId Emitter = World.Spawn("Emitter");
    World.AddOrReplace<world::TransformComponent>(Emitter, world::TransformComponent{.Position = {0.0, 1.0, -4.0}});
    const world::EntityId Wall = World.Spawn("Wall");
    World.AddOrReplace<world::TransformComponent>(Wall, world::TransformComponent{.Position = {0.0, 1.0, -2.0}});
    auto& WallCollider = World.AddOrReplace<physics::ColliderComponent>(Wall);
    WallCollider.Shape = physics::ColliderShapeKind::Box;
    WallCollider.HalfExtentsM = core::Vec3{3.0f, 3.0f, 0.1f};
    REQUIRE(Engine.StepFrames(1) == 1ULL);

    World.SendRequest(world::SoundPlayRequest{.Cue = core::SoundCuePath(Hum), .Emitter = World.MakeRef(Emitter)});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    const core::Json Starting = OnlyStream(Engine);
    REQUIRE(Engine.StepFrames(10) == 10ULL);
    const core::Json Behind = OnlyStream(Engine);
    const f32 OpenGain = 0.25f * (26.0f / 29.0f);
    CHECK(test::ValueOf(Behind["gain"].AsF32()) == Catch::Approx(OpenGain * 0.251189f));
    CHECK(test::ValueOf(Behind["low_pass_hz"].AsF32()) == Catch::Approx(1000.0f));
    CHECK(test::ValueOf(Starting["gain"].AsF32()) == Catch::Approx(OpenGain * 0.251189f));
    CHECK(test::ValueOf(Starting["low_pass_hz"].AsF32()) == Catch::Approx(1000.0f));

    REQUIRE(World.IsAlive(Wall));
    World.Despawn(Wall);
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    const core::Json Opening = OnlyStream(Engine);
    CHECK(test::ValueOf(Opening["gain"].AsF32()) < OpenGain);
    CHECK(test::ValueOf(Opening["gain"].AsF32()) > OpenGain * 0.251189f);
    REQUIRE(Engine.StepFrames(10) == 10ULL);
    const core::Json Open = OnlyStream(Engine);
    CHECK(test::ValueOf(Open["gain"].AsF32()) == Catch::Approx(OpenGain));
    CHECK(test::ValueOf(Open["low_pass_hz"].AsF32()) > 15000.0f);
    Engine.Shutdown();
}

TEST_CASE("Sound effects ring with the reverb of the zone the camera is in, and play dry outside", "[runtime][audio]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-sound-play-test")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Camera = World.Spawn("Camera");
    World.AddOrReplace<world::TransformComponent>(Camera);
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.AddOrReplace<world::ProjectionComponent>(Camera);
    const world::EntityId Hall = World.Spawn("Hall");
    World.AddOrReplace<world::TransformComponent>(Hall);
    World.AddOrReplace<world::ReverbZoneComponent>(Hall) =
        world::ReverbZoneComponent{.HalfExtentsM = {10.0f, 3.0f, 10.0f}, .DecaySec = 2.5f, .WetDb = -6.0f};
    const world::EntityId Closet = World.Spawn("Closet");
    world::TransformComponent ClosetPlace{};
    ClosetPlace.Position = {5.0, 0.0, 0.0};
    ClosetPlace.Scale = {2.0f, 2.0f, 2.0f};
    World.AddOrReplace<world::TransformComponent>(Closet, ClosetPlace);
    World.AddOrReplace<world::ReverbZoneComponent>(Closet) =
        world::ReverbZoneComponent{.HalfExtentsM = {0.5f, 1.5f, 0.5f}, .DecaySec = 0.4f, .WetDb = -12.0f};
    const auto Reverb = [&Engine] {
        return Engine.GetAudioEngine().Inspect()["effects_reverb"];
    };

    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Reverb()["decay_sec"].AsF32() == 2.5f);
    CHECK(test::ValueOf(Reverb()["wet_gain"].AsF32()) < 0.501187f);
    REQUIRE(Engine.StepFrames(30) == 30ULL);
    CHECK(test::ValueOf(Reverb()["wet_gain"].AsF32()) == Catch::Approx(0.501187f));

    {
        auto Edited = World.Get<world::TransformComponent>(Camera);
        Edited.Position = {5.0, 0.0, 0.0};
        World.Set(Camera, Edited);
    }
    REQUIRE(Engine.StepFrames(30) == 30ULL);
    CHECK(Reverb()["decay_sec"].AsF32() == 0.4f);
    CHECK(test::ValueOf(Reverb()["wet_gain"].AsF32()) == Catch::Approx(0.251189f));

    {
        auto Edited = World.Get<world::TransformComponent>(Camera);
        Edited.Position = {6.2, 0.0, 0.0};
        World.Set(Camera, Edited);
    }
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Reverb()["decay_sec"].AsF32() == 2.5f);

    {
        auto Edited = World.Get<world::TransformComponent>(Camera);
        Edited.Position = {30.0, 0.0, 0.0};
        World.Set(Camera, Edited);
    }
    World.SendRequest(world::SoundPlayRequest{.Cue = core::SoundCuePath(Blip), .Emitter = World.MakeRef(Camera)});
    REQUIRE(Engine.StepFrames(30) == 30ULL);
    CHECK(Reverb()["wet_gain"].AsF32() == 0.0f);
    World.SendRequest(world::SoundPlayRequest{.Cue = core::SoundCuePath(Hum), .Emitter = World.MakeRef(Camera)});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(OnlyStream(Engine)["through_effects"] == true);
    Engine.Shutdown();
}

TEST_CASE(
    "An ambient sound loops at its entity while it has the component, or plays once every interval",
    "[runtime][audio]"
) {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-sound-play-test")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Fridge = World.Spawn("Fridge");
    World.AddOrReplace<world::TransformComponent>(Fridge);
    World.AddOrReplace<world::AmbientSoundComponent>(Fridge).Cue = core::SoundCuePath(Hum);
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    REQUIRE(Engine.GetAudioEngine().GetStreamCount() == 1u);
    CHECK(OnlyStream(Engine)["looping"] == true);
    REQUIRE(Engine.StepFrames(90) == 90ULL);
    CHECK(OnlyStream(Engine)["playing"] == true);
    const world::EntityId Camera = World.Spawn("Camera");
    World.AddOrReplace<world::TransformComponent>(Camera, world::TransformComponent{.Position = {0.0, 0.0, 40.0}});
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.AddOrReplace<world::ProjectionComponent>(Camera);
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 0u);
    {
        auto Edited = World.Get<world::TransformComponent>(Camera);
        Edited.Position = {0.0, 0.0, 10.0};
        World.Set(Camera, Edited);
    }
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 1u);
    REQUIRE(World.IsAlive(Camera));
    World.Despawn(Camera);
    World.Remove<world::AmbientSoundComponent>(Fridge);
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 0u);

    const world::EntityId Pipe = World.Spawn("Pipe");
    World.AddOrReplace<world::TransformComponent>(Pipe);
    World.AddOrReplace<world::AmbientSoundComponent>(Pipe) = world::AmbientSoundComponent{
        .Cue = core::SoundCuePath(Blip),
        .Looping = false,
        .MinIntervalSec = 0.5f,
        .MaxIntervalSec = 0.5f,
    };
    REQUIRE(Engine.StepFrames(29) == 29ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 0u);
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    REQUIRE(Engine.GetAudioEngine().GetStreamCount() == 1u);
    CHECK(OnlyStream(Engine)["looping"] == false);
    REQUIRE(Engine.StepFrames(20) == 20ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 0u);
    REQUIRE(Engine.StepFrames(10) == 10ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 1u);
    Engine.Shutdown();
}

TEST_CASE("Another cue of a looping ambient sound is heard at once", "[runtime][audio]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-sound-play-test")));
    world::World& World = Engine.GetWorld();
    const world::EntityId Fridge = World.Spawn("Fridge");
    World.AddOrReplace<world::TransformComponent>(Fridge);
    World.AddOrReplace<world::AmbientSoundComponent>(Fridge).Cue = core::SoundCuePath(Hum);
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    const core::Json HumLength = OnlyStream(Engine)["length_frames"];

    World.TryGet<world::AmbientSoundComponent>(Fridge)->Cue = core::SoundCuePath(Blip);
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(OnlyStream(Engine)["length_frames"] != HumLength);
    World.TryGet<world::AmbientSoundComponent>(Fridge)->Cue = {};
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 0u);
    Engine.Shutdown();
}

TEST_CASE("Stop and a rewind end the sounds that play everywhere too", "[runtime][audio][play_stop][rewind]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-sound-play-test")));
    const auto PlayMusic = [&Engine] {
        Engine.SetSimulationPaused(false);
        Engine.GetWorld().SendRequest(world::SoundPlayRequest{.Cue = core::SoundCuePath(Hum), .Spatial = false});
        REQUIRE(Engine.StepFrames(3) == 3ULL);
        REQUIRE(Engine.GetAudioEngine().GetStreamCount() == 1u);
    };
    PlayMusic();
    REQUIRE(Engine.StopPlay());
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 0u);

    PlayMusic();
    Engine.SetSimulationPaused(true);
    REQUIRE(Engine.RewindTo(0.0));
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 0u);
    Engine.Shutdown();
}

TEST_CASE(
    "A scene change stops the sounds of the old scene and its room reverb; a failed load keeps them",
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
    const world::EntityId Hall = World.Spawn("Hall");
    World.AddOrReplace<world::TransformComponent>(Hall);
    World.AddOrReplace<world::ReverbZoneComponent>(Hall) =
        world::ReverbZoneComponent{.HalfExtentsM = {10.0f, 3.0f, 10.0f}, .DecaySec = 2.5f, .WetDb = -6.0f};
    const world::EntityId Fridge = World.Spawn("Fridge");
    World.AddOrReplace<world::TransformComponent>(Fridge);
    World.AddOrReplace<world::AmbientSoundComponent>(Fridge).Cue = core::SoundCuePath(Hum);
    REQUIRE(Engine.StepFrames(30) == 30ULL);
    World.SendRequest(world::SoundPlayRequest{.Cue = core::SoundCuePath(Hum), .Emitter = World.MakeRef(Camera)});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    REQUIRE(Engine.GetAudioEngine().GetStreamCount() == 2u);
    const auto Reverb = [&Engine] {
        return Engine.GetAudioEngine().Inspect()["effects_reverb"];
    };
    REQUIRE(test::ValueOf(Reverb()["wet_gain"].AsF32()) == Catch::Approx(0.501187f));

    REQUIRE_FALSE(Engine.LoadScene("engine://scenes/missing.scene.json"));
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 2u);

    Engine.ClearWorldScene("next");
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 0u);
    CHECK(Reverb()["wet_gain"].AsF32() == 0.0f);
    CHECK(Reverb()["decay_sec"].AsF32() == 1.0f);
    Engine.Shutdown();
}

TEST_CASE("A paused game holds the sounds of its world and plays those of its menu", "[runtime][audio]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-sound-pause-test")));
    world::World& World = Engine.GetWorld();
    REQUIRE(gameplay::SetGameStates(World, {"Playing"_id}, "Playing"_id));
    REQUIRE(gameplay::SetPauseStates(World, {"Menu"_id}));
    const world::EntityId Camera = World.Spawn("Camera");
    World.AddOrReplace<world::TransformComponent>(Camera);
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.AddOrReplace<world::ProjectionComponent>(Camera);
    World.SendRequest(gameplay::GameStateChangeRequest{.Next = "Playing"_id});
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    World.SendRequest(world::SoundPlayRequest{.Cue = core::SoundCuePath(Hum), .Emitter = World.MakeRef(Camera)});
    REQUIRE(Engine.StepFrames(5) == 5ULL);
    REQUIRE(OnlyStream(Engine)["playing"] == true);

    World.SendRequest(gameplay::GamePauseRequest{.Next = "Menu"_id});
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    REQUIRE(Engine.IsGamePaused());
    const core::Json Held = OnlyStream(Engine);
    CHECK(Held["playing"] == false);

    World.SendRequest(world::SoundPlayRequest{.Cue = core::SoundCuePath(Blip), .Spatial = false});
    REQUIRE(Engine.StepFrames(2) == 2ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 2u);
    REQUIRE(Engine.StepFrames(120) == 120ULL);
    CHECK(OnlyStream(Engine)["cursor_frames"] == Held["cursor_frames"]);

    World.SendRequest(gameplay::ResumeGame());
    REQUIRE(Engine.StepFrames(3) == 3ULL);
    CHECK(OnlyStream(Engine)["playing"] == true);
    CHECK(test::ValueOf(OnlyStream(Engine)["cursor_frames"].AsF32()) > test::ValueOf(Held["cursor_frames"].AsF32()));
    Engine.Shutdown();
}
