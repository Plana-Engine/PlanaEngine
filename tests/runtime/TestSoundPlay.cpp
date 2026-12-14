// One-shot sounds (plana/world/Sound.h): a SoundPlayRequest plays its cue at its emitter, placed around the active
// camera every tick (or in 2D without one), and the stream closes when the sound ends; a FootstepSoundComponent plays
// its cue on footstep notifies.

#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>

#include "TestConsoleSilence.h"
#include "TestRuntimeConfig.h"
#include "plana/anim/AnimationTypes.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/Json.h"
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
// A two-second tone: long enough to watch it go behind a wall and come out.
constexpr const char* Hum = "engine://audio/hum.soundcue.json";

// The one playing sound's stream as the audio engine reports it.
[[nodiscard]] core::Json OnlyStream(runtime::Runtime& Engine) {
    const core::Json Streams = Engine.GetAudioEngine().Inspect()["streams"];
    REQUIRE(Streams.Size() == 1u);
    return Streams[usize{0}];
}

// The walker WriteWalkerFootsteps writes notifies for (a system takes no captures).
world::EntityRef WalkerRef{};

// Stands in for anim.finish: a left footstep and a landing of the walker on every tick.
void WriteWalkerFootsteps(world::SystemWorld<world::Reads<>, world::Writes<anim::AnimationNotifyMessage>>& View) {
    View.WriteMessage(anim::AnimationNotifyMessage{.Source = WalkerRef, .EventName = "FootstepLeft"});
    View.WriteMessage(anim::AnimationNotifyMessage{.Source = WalkerRef, .EventName = "Land"});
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

    World.SendRequest(world::SoundPlayRequest{.Cue = core::SoundCuePath(Blip), .Emitter = World.MakeRef(Emitter)});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    const core::Json Started = OnlyStream(Engine);
    CHECK(Started["playing"] == true);
    CHECK(Started["pan"].AsF32() == 1.0f);
    // 1/3 by distance and 27/29 by the fade to the cue's default 30 m.
    CHECK(Started["gain"].AsF32().value_or(0.0f) == Catch::Approx((1.0f / 3.0f) * (27.0f / 29.0f)));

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
    World.AddOrReplace<world::TransformComponent>(Emitter).Position = {-2.0, 0.0, 0.0};
    REQUIRE(Engine.StepFrames(1) == 1ULL);

    World.SendRequest(world::SoundPlayRequest{.Cue = core::SoundCuePath(Blip), .Emitter = World.MakeRef(Emitter)});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    REQUIRE(World.Despawn(Emitter));
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    const core::Json Kept = OnlyStream(Engine);
    CHECK(Kept["pan"].AsF32() == -1.0f);
    CHECK(Kept["gain"].AsF32().value_or(0.0f) == Catch::Approx(0.5f * (28.0f / 29.0f)));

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

TEST_CASE("A sound without an emitter plays in 2D and plays on through a scene change", "[runtime][audio]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(test::MakeHeadlessConfig("plana-sound-play-test")));
    world::World& World = Engine.GetWorld();
    // The camera looks away from where nothing plays: a 2D sound is not placed, muffled or reverberated.
    const world::EntityId Camera = World.Spawn("Camera");
    World.AddOrReplace<world::TransformComponent>(Camera).Position = {50.0, 0.0, 0.0};
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.AddOrReplace<world::ProjectionComponent>(Camera);
    const world::EntityId Emitter = World.Spawn("Emitter");
    World.AddOrReplace<world::TransformComponent>(Emitter).Position = {52.0, 0.0, 0.0};
    REQUIRE(Engine.StepFrames(1) == 1ULL);

    World.SendRequest(world::SoundPlayRequest{.Cue = core::SoundCuePath(Hum)});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    const core::Json Flat = OnlyStream(Engine);
    CHECK(Flat["playing"] == true);
    CHECK(Flat["pan"].AsF32() == 0.0f);
    CHECK(Flat["gain"].AsF32() == 1.0f);
    CHECK(Flat["through_effects"] == false);

    // A scene change ends the scene's sounds; the 2D one plays on.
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
            {.Name = "test.walker_footsteps", .Stage = world::SystemStage::Animation},
            &WriteWalkerFootsteps
        )
    ));

    // One sound for the footstep, none for the landing.
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 1u);
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 2u);
    REQUIRE(World.Remove<world::FootstepSoundComponent>(Walker));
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
    World.AddOrReplace<world::TransformComponent>(Camera).Position = {0.0, 1.0, 0.0};
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.AddOrReplace<world::ProjectionComponent>(Camera);
    // A long sound 4 m ahead, behind a wall 2 m ahead.
    const world::EntityId Emitter = World.Spawn("Emitter");
    World.AddOrReplace<world::TransformComponent>(Emitter).Position = {0.0, 1.0, -4.0};
    const world::EntityId Wall = World.Spawn("Wall");
    World.AddOrReplace<world::TransformComponent>(Wall).Position = {0.0, 1.0, -2.0};
    auto& WallCollider = World.AddOrReplace<physics::ColliderComponent>(Wall);
    WallCollider.Shape = physics::ColliderShapeKind::Box;
    WallCollider.HalfExtents = core::Vec3{3.0f, 3.0f, 0.1f};
    REQUIRE(Engine.StepFrames(1) == 1ULL);

    World.SendRequest(world::SoundPlayRequest{.Cue = core::SoundCuePath(Hum), .Emitter = World.MakeRef(Emitter)});
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    const core::Json Starting = OnlyStream(Engine);
    // Fully behind the wall within OcclusionChangeSec (0.15 s): the cue's -12 dB and its 1000 Hz cutoff.
    REQUIRE(Engine.StepFrames(10) == 10ULL);
    const core::Json Behind = OnlyStream(Engine);
    const f32 OpenGain = 0.25f * (26.0f / 29.0f);
    CHECK(Behind["gain"].AsF32().value_or(0.0f) == Catch::Approx(OpenGain * 0.251189f));
    CHECK(Behind["low_pass_hz"].AsF32().value_or(0.0f) == Catch::Approx(1000.0f));
    // On its way in, it was between the two.
    CHECK(Starting["gain"].AsF32().value_or(0.0f) < OpenGain);
    CHECK(Starting["gain"].AsF32().value_or(0.0f) > OpenGain * 0.251189f);

    REQUIRE(World.Despawn(Wall));
    REQUIRE(Engine.StepFrames(12) == 12ULL);
    const core::Json Open = OnlyStream(Engine);
    CHECK(Open["gain"].AsF32().value_or(0.0f) == Catch::Approx(OpenGain));
    CHECK(Open["low_pass_hz"].AsF32().value_or(0.0f) > 15000.0f);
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
    // A hall around the camera, and a small closet inside it that wins where they overlap.
    const world::EntityId Hall = World.Spawn("Hall");
    World.AddOrReplace<world::TransformComponent>(Hall);
    World.AddOrReplace<world::ReverbZoneComponent>(Hall) =
        world::ReverbZoneComponent{.HalfExtentsM = {10.0f, 3.0f, 10.0f}, .DecaySec = 2.5f, .WetDb = -6.0f};
    // The closet's box is 0.5 m scaled by 2: 1 m around its center.
    const world::EntityId Closet = World.Spawn("Closet");
    auto& ClosetPlace = World.AddOrReplace<world::TransformComponent>(Closet);
    ClosetPlace.Position = {5.0, 0.0, 0.0};
    ClosetPlace.Scale = {2.0f, 2.0f, 2.0f};
    World.AddOrReplace<world::ReverbZoneComponent>(Closet) =
        world::ReverbZoneComponent{.HalfExtentsM = {0.5f, 1.5f, 0.5f}, .DecaySec = 0.4f, .WetDb = -12.0f};
    const auto Reverb = [&Engine] {
        return Engine.GetAudioEngine().Inspect()["effects_reverb"];
    };

    // In the hall, the tail fades in over ReverbChangeSec (0.3 s).
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Reverb()["decay_sec"].AsF32() == 2.5f);
    CHECK(Reverb()["wet_gain"].AsF32().value_or(1.0f) < 0.501187f);
    REQUIRE(Engine.StepFrames(30) == 30ULL);
    CHECK(Reverb()["wet_gain"].AsF32().value_or(0.0f) == Catch::Approx(0.501187f));

    // Into the closet: its shorter, quieter tail.
    World.TryGet<world::TransformComponent>(Camera)->Position = {5.0, 0.0, 0.0};
    REQUIRE(Engine.StepFrames(30) == 30ULL);
    CHECK(Reverb()["decay_sec"].AsF32() == 0.4f);
    CHECK(Reverb()["wet_gain"].AsF32().value_or(0.0f) == Catch::Approx(0.251189f));

    // Just outside the closet's scaled box, the hall again.
    World.TryGet<world::TransformComponent>(Camera)->Position = {6.2, 0.0, 0.0};
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Reverb()["decay_sec"].AsF32() == 2.5f);

    // Outside both: dry, and a new sound still goes through the effects bus.
    World.TryGet<world::TransformComponent>(Camera)->Position = {30.0, 0.0, 0.0};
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
    // A one-second hum, looping.
    const world::EntityId Fridge = World.Spawn("Fridge");
    World.AddOrReplace<world::TransformComponent>(Fridge);
    World.AddOrReplace<world::AmbientSoundComponent>(Fridge).Cue = core::SoundCuePath(Hum);
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    REQUIRE(Engine.GetAudioEngine().GetStreamCount() == 1u);
    CHECK(OnlyStream(Engine)["looping"] == true);
    // Past the end of the hum it still plays.
    REQUIRE(Engine.StepFrames(90) == 90ULL);
    CHECK(OnlyStream(Engine)["playing"] == true);
    // A camera beyond the cue's 30 m stops the loop, and coming back starts it again.
    const world::EntityId Camera = World.Spawn("Camera");
    World.AddOrReplace<world::TransformComponent>(Camera).Position = {0.0, 0.0, 40.0};
    World.AddOrReplace<world::CameraComponent>(Camera);
    World.AddOrReplace<world::ProjectionComponent>(Camera);
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 0u);
    World.TryGet<world::TransformComponent>(Camera)->Position = {0.0, 0.0, 10.0};
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 1u);
    REQUIRE(World.Despawn(Camera));
    REQUIRE(World.Remove<world::AmbientSoundComponent>(Fridge));
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 0u);

    // A blip every half second: none before the first wait is over, one right after.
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
    // The blip ends, and the next one comes half a second after the first.
    REQUIRE(Engine.StepFrames(20) == 20ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 0u);
    REQUIRE(Engine.StepFrames(10) == 10ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 1u);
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
    // The camera in a hall, a looping fridge hum and a two-second hum just started.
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
    REQUIRE(Reverb()["wet_gain"].AsF32().value_or(0.0f) == Catch::Approx(0.501187f));

    // A scene that cannot be read leaves the world, and what it sounds like, as it was.
    REQUIRE_FALSE(Engine.LoadScene("engine://scenes/missing.scene.json"));
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 2u);

    // The new, empty scene is silent and dry at once: no tail of the old hall fading out.
    Engine.ClearWorldScene("next");
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Engine.GetAudioEngine().GetStreamCount() == 0u);
    CHECK(Reverb()["wet_gain"].AsF32() == 0.0f);
    CHECK(Reverb()["decay_sec"].AsF32() == 1.0f);
    Engine.Shutdown();
}
