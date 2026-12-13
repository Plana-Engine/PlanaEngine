#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <numbers>
#include <string>
#include <vector>

#include "TestAnimationGraphs.h"
#include "TestAnimationTick.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "TestWorldQuery.h"
#include "plana/agent/AgentDispatcher.h"
#include "plana/anim/AnimationComponents.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/anim/ClipChannels.h"
#include "plana/asset/AssetFormat.h"
#include "plana/asset/AssetManager.h"
#include "plana/audio/AudioEngine.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/AudioClock.h"
#include "plana/world/Components.h"
#include "plana/world/TimelineComponent.h"
#include "plana/world/World.h"

#if defined(PLANA_HAS_COOKER)
#include "TestConsoleSilence.h"
#include "TestTemporaryPath.h"
#include "plana/cooker/AudioCooker.h"
#endif

// Timeline playback on the audio clock (camera orbit, cuts, sun fields, pause, seek). Headless, no GPU.

namespace {

using namespace plana;

[[nodiscard]] runtime::RuntimeConfig MakeConfig() {
    return plana::test::MakeHeadlessConfig("plana-timeline-test");
}

constexpr const char* ClipPath = "engine://test_timeline/stage_clip";
constexpr f32 CutTime = 2.0f;

void AddChannel(
    asset::AnimationAssetData& Clip,
    asset::AnimationTargetProperty Property,
    const char* TargetName,
    const std::vector<f32>& Times,
    const std::vector<f32>& Values
) {
    asset::AnimationChannelBinaryDescription Channel{};
    Channel.TargetProperty = Property;
    Channel.Interpolation = asset::AnimationInterpolation::Linear;
    Channel.SampleCount = static_cast<u32>(Times.size());
    Channel.ValueArity = static_cast<u16>(Values.size() / Times.size());
    Channel.FirstTimeIndex = static_cast<u32>(Clip.KeyframeTimes.size());
    Channel.FirstValueIndex = static_cast<u32>(Clip.KeyframeValues.size());
    Channel.ChannelFlags = asset::AnimationChannelFlags::HasTargetName;
    Channel.TargetNameIndex = static_cast<u16>(Clip.ChannelTargetNames.size());
    Clip.ChannelTargetNames.emplace_back(TargetName);
    Clip.KeyframeTimes.insert(Clip.KeyframeTimes.end(), Times.begin(), Times.end());
    Clip.KeyframeValues.insert(Clip.KeyframeValues.end(), Values.begin(), Values.end());
    Clip.Channels.push_back(Channel);
}

// Camera orbiting a target at 1 m height: yaw 0 -> 0.5 rad over 0..2 s, a cut at 2 s to yaw 1.5, then still.
// FOV 30 -> 40 degrees over 0..2 s. Sun color red -> blue over 0..4 s; the sun shines straight down throughout.
[[nodiscard]] asset::AnimationAssetData MakeStageClip() {
    asset::AnimationAssetData Clip{};
    Clip.LogicalPath = ClipPath;
    Clip.ClipName = "stage_clip";
    Clip.DurationSec = 4.0f;
    const auto Orbit = [](f32 Yaw, f32 Fov) {
        return std::array<f32, 8>{0.0f, 1.0f, 0.0f, 0.0f, Yaw, 0.0f, 3.0f, Fov};
    };
    std::vector<f32> Values;
    for (const auto& Key : {Orbit(0.0f, 30.0f), Orbit(0.5f, 40.0f), Orbit(1.5f, 40.0f), Orbit(1.5f, 40.0f)}) {
        Values.insert(Values.end(), Key.begin(), Key.end());
    }
    AddChannel(Clip, asset::AnimationTargetProperty::CameraOrbit, "camera", {0.0f, CutTime, CutTime, 4.0f}, Values);
    AddChannel(
        Clip,
        asset::AnimationTargetProperty::EntityField,
        "DirectionalLight.color",
        {0.0f, 4.0f},
        {1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f}
    );
    const core::Quat Down = core::RotationFacing(-core::Axis::Up);
    AddChannel(
        Clip,
        asset::AnimationTargetProperty::EntityField,
        "Transform.rotation",
        {0.0f, 4.0f},
        {Down.w, Down.x, Down.y, Down.z, Down.w, Down.x, Down.y, Down.z}
    );
    Clip.CutTimes = {CutTime};
    return Clip;
}

struct Stage {
    world::EntityId Timeline{};
    world::EntityId Camera{};
    world::EntityId Sun{};
};

[[nodiscard]] Stage BuildStage(runtime::Runtime& Engine) {
    (void)Engine.GetAssetManager().RegisterMemoryAnimation(ClipPath, MakeStageClip());
    world::World& World = Engine.GetWorld();
    Stage Out{};
    Out.Camera = World.Spawn("TimelineCamera");
    World.AddOrReplace<world::TransformComponent>(Out.Camera);
    World.AddOrReplace<world::CameraComponent>(Out.Camera);
    World.AddOrReplace<world::ProjectionComponent>(Out.Camera);
    Out.Sun = World.Spawn("TimelineSun");
    World.AddOrReplace<world::TransformComponent>(Out.Sun);
    World.AddOrReplace<world::DirectionalLightComponent>(Out.Sun);
    Out.Timeline = World.Spawn("Timeline");
    auto& Timeline = World.AddOrReplace<world::TimelineComponent>(Out.Timeline);
    Timeline.ClipPath = core::AnimationClipPath(ClipPath);
    Timeline.Camera = World.MakeRef(Out.Camera);
    Timeline.Light = World.MakeRef(Out.Sun);
    return Out;
}

[[nodiscard]] world::TimelineComponent& GetTimeline(runtime::Runtime& Engine, const Stage& S) {
    auto* Timeline = Engine.GetWorld().TryGet<world::TimelineComponent>(S.Timeline);
    REQUIRE(Timeline != nullptr);
    return *Timeline;
}

// What runtime.timeline computed (time, length, load state), after the timeline's first tick.
[[nodiscard]] const world::TimelineRuntimeComponent& GetTimelineRun(runtime::Runtime& Engine, const Stage& S) {
    const auto* TimelineRun = Engine.GetWorld().TryGet<world::TimelineRuntimeComponent>(S.Timeline);
    REQUIRE(TimelineRun != nullptr);
    return *TimelineRun;
}

// What the timeline keyed on its light this tick.
[[nodiscard]] const world::DirectionalLightRuntimeComponent& GetKeyedSun(runtime::Runtime& Engine, const Stage& S) {
    const auto* Light = Engine.GetWorld().TryGet<world::DirectionalLightRuntimeComponent>(S.Sun);
    REQUIRE(Light != nullptr);
    return *Light;
}

void SeekTimeline(runtime::Runtime& Engine, const Stage& S, f32 TimeSec) {
    world::World& World = Engine.GetWorld();
    World.SendRequest(world::TimelineSeekRequest{.Target = World.MakeRef(S.Timeline), .TimeSec = TimeSec});
}

[[nodiscard]] core::Vec3 CameraPosition(runtime::Runtime& Engine, const Stage& S) {
    const auto* Transform = Engine.GetWorld().TryGet<world::TransformComponent>(S.Camera);
    REQUIRE(Transform != nullptr);
    return core::Vec3{
        static_cast<f32>(Transform->Position.X),
        static_cast<f32>(Transform->Position.Y),
        static_cast<f32>(Transform->Position.Z),
    };
}

[[nodiscard]] core::Vec3 ExpectedOrbitPosition(f32 Yaw) {
    return core::Vec3{0.0f, 1.0f, 0.0f} + (glm::angleAxis(Yaw, core::Axis::Up) * (core::Axis::Forward * 3.0f));
}

}  // namespace

TEST_CASE("Clip channel sampler reads the later sample at a cut", "[runtime][anim][timeline]") {
    const asset::AnimationAssetData Clip = MakeStageClip();
    const usize Orbit = anim::FindClipChannel(Clip, asset::AnimationTargetProperty::CameraOrbit).value_or(99u);
    REQUIRE(Orbit == 0u);
    CHECK_FALSE(anim::FindClipChannel(Clip, asset::AnimationTargetProperty::EntityField, "Missing.field"));
    std::array<f32, 8> Values{};
    REQUIRE(anim::SampleClipChannel(Clip, Orbit, 1.0f, Values));
    CHECK(Values[4] == Catch::Approx(0.25f));
    CHECK(Values[7] == Catch::Approx(35.0f));
    REQUIRE(anim::SampleClipChannel(Clip, Orbit, CutTime - 1e-3f, Values));
    CHECK(Values[4] == Catch::Approx(0.5f).margin(1e-3f));
    REQUIRE(anim::SampleClipChannel(Clip, Orbit, CutTime, Values));
    CHECK(Values[4] == 1.5f);
    REQUIRE(anim::SampleClipChannel(Clip, Orbit, 10.0f, Values));
    CHECK(Values[4] == 1.5f);
    CHECK(anim::CountClipCutsCrossed(Clip, 1.9f, 2.0f) == 1u);
    CHECK(anim::CountClipCutsCrossed(Clip, 2.0f, 2.1f) == 0u);
    CHECK_FALSE(anim::SampleClipChannel(Clip, 99u, 1.0f, Values));
}

TEST_CASE("Timeline time, camera and sun follow the audio clock", "[runtime][timeline]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeConfig()));
    const Stage S = BuildStage(Engine);
    GetTimeline(Engine, S).Playing = true;

    // The first tick anchors at time 0; each further tick adds exactly 800 frames (1/60 s at 48 kHz).
    REQUIRE(Engine.StepFrames(61) == 61ULL);
    const world::TimelineRuntimeComponent& Timeline = GetTimelineRun(Engine, S);
    CHECK(Timeline.ClipReady);
    CHECK(Timeline.DurationSec == Catch::Approx(4.0f));
    CHECK(Timeline.TimeSec == 1.0f);
    const auto* Clock = Engine.GetWorld().TryGetResource<world::AudioClock>();
    REQUIRE(Clock != nullptr);
    CHECK(Timeline.AnchorClockFrames + 48000u == Clock->Frames);

    const core::Vec3 Expected = ExpectedOrbitPosition(0.25f);
    const core::Vec3 Actual = CameraPosition(Engine, S);
    CHECK(Actual.x == Catch::Approx(Expected.x).margin(1e-5f));
    CHECK(Actual.y == Catch::Approx(Expected.y).margin(1e-5f));
    CHECK(Actual.z == Catch::Approx(Expected.z).margin(1e-5f));
    // The camera looks at the orbit target.
    const auto* Transform = Engine.GetWorld().TryGet<world::TransformComponent>(S.Camera);
    const core::Vec3 ToTarget = glm::normalize(core::Vec3{0.0f, 1.0f, 0.0f} - Actual);
    CHECK(glm::dot(Transform->GetForward(), ToTarget) == Catch::Approx(1.0f).margin(1e-5f));
    CHECK(Transform->GetUp().y == Catch::Approx(1.0f).margin(1e-5f));
    const auto* Projection = Engine.GetWorld().TryGet<world::ProjectionComponent>(S.Camera);
    CHECK(Projection->FovYDeg.Value == Catch::Approx(35.0f));
    // The sun's color keys go to the light's DirectionalLightRuntime; the DirectionalLight keeps its authored values.
    CHECK(GetKeyedSun(Engine, S).ColorKeyed);
    CHECK(GetKeyedSun(Engine, S).Color.x == Catch::Approx(0.75f));
    CHECK(GetKeyedSun(Engine, S).Color.z == Catch::Approx(0.25f));
    CHECK(
        Engine.GetWorld().TryGet<world::DirectionalLightComponent>(S.Sun)->Color ==
        world::DirectionalLightComponent{}.Color
    );
    // The rotation keys turn the light, not its entity: its Transform keeps the authored rotation.
    REQUIRE(GetKeyedSun(Engine, S).RotationKeyed);
    CHECK((GetKeyedSun(Engine, S).Rotation * core::Axis::Forward).y == Catch::Approx(-1.0f).margin(1e-5f));
    CHECK(Engine.GetWorld().TryGet<world::TransformComponent>(S.Sun)->Rotation == core::Quat{1.0f, 0.0f, 0.0f, 0.0f});

    // Crossing the cut marks exactly one camera cut on the tick that passes 2 s.
    const u32 CutSerialBefore = Engine.GetWorld().TryGet<world::CameraComponent>(S.Camera)->CutSerial;
    REQUIRE(Engine.StepFrames(59) == 59ULL);
    CHECK(GetTimelineRun(Engine, S).CutCount == 0u);
    CHECK(Engine.GetWorld().TryGet<world::CameraComponent>(S.Camera)->CutSerial == CutSerialBefore);
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(GetTimelineRun(Engine, S).TimeSec == 2.0f);
    CHECK(GetTimelineRun(Engine, S).CutCount == 1u);
    CHECK(Engine.GetWorld().TryGet<world::CameraComponent>(S.Camera)->CutSerial == CutSerialBefore + 1u);
    const core::Vec3 AfterCut = CameraPosition(Engine, S);
    const core::Vec3 ExpectedAfterCut = ExpectedOrbitPosition(1.5f);
    CHECK(AfterCut.x == Catch::Approx(ExpectedAfterCut.x).margin(1e-5f));
    CHECK(AfterCut.z == Catch::Approx(ExpectedAfterCut.z).margin(1e-5f));
    REQUIRE(Engine.StepFrames(10) == 10ULL);
    CHECK(GetTimelineRun(Engine, S).CutCount == 1u);

    // Pause holds the time while the audio clock keeps running.
    GetTimeline(Engine, S).Playing = false;
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    const f32 Held = GetTimelineRun(Engine, S).TimeSec;
    REQUIRE(Engine.StepFrames(30) == 30ULL);
    CHECK(GetTimelineRun(Engine, S).TimeSec == Held);
    GetTimeline(Engine, S).Playing = true;
    REQUIRE(Engine.StepFrames(6) == 6ULL);
    CHECK(GetTimelineRun(Engine, S).TimeSec == Catch::Approx(Held + 0.1f).margin(1e-5f));

    Engine.Shutdown();
}

TEST_CASE("Timeline seek lands on the same state from anywhere", "[runtime][timeline]") {
    const test::ScopedConsoleSilence Quiet;
    struct Result {
        f32 Time = 0.0f;
        core::Vec3 CameraPosition{0.0f};
        core::Quat CameraRotation{1.0f, 0.0f, 0.0f, 0.0f};
        core::Vec3 SunColor{0.0f};
        u32 Seeks = 0;
        u32 CutSerialDelta = 0;
    };
    const auto Run = [](u32 TicksBeforeSeek) {
        runtime::Runtime Engine;
        REQUIRE(Engine.Initialize(MakeConfig()));
        const Stage S = BuildStage(Engine);
        GetTimeline(Engine, S).Playing = true;
        REQUIRE(Engine.StepFrames(TicksBeforeSeek) == TicksBeforeSeek);
        const u32 SerialBefore = Engine.GetWorld().TryGet<world::CameraComponent>(S.Camera)->CutSerial;
        SeekTimeline(Engine, S, 1.5f);
        REQUIRE(Engine.StepFrames(1) == 1ULL);
        CHECK(GetTimelineRun(Engine, S).TimeSec == 1.5f);
        REQUIRE(Engine.StepFrames(12) == 12ULL);
        Result Out{};
        Out.Time = GetTimelineRun(Engine, S).TimeSec;
        Out.CameraPosition = CameraPosition(Engine, S);
        Out.CameraRotation = Engine.GetWorld().TryGet<world::TransformComponent>(S.Camera)->Rotation;
        Out.SunColor = GetKeyedSun(Engine, S).Color;
        Out.Seeks = GetTimelineRun(Engine, S).SeekCount;
        Out.CutSerialDelta = Engine.GetWorld().TryGet<world::CameraComponent>(S.Camera)->CutSerial - SerialBefore;
        Engine.Shutdown();
        return Out;
    };
    // Back from 3 s (after the cut) and forward from the start: same time, camera and sun afterwards.
    const Result FromLater = Run(181u);
    const Result FromStart = Run(2u);
    CHECK(FromLater.Time == Catch::Approx(1.7f).margin(1e-5f));
    CHECK(FromLater.Time == FromStart.Time);
    CHECK(FromLater.CameraPosition == FromStart.CameraPosition);
    CHECK(FromLater.CameraRotation == FromStart.CameraRotation);
    CHECK(FromLater.SunColor == FromStart.SunColor);
    CHECK(FromLater.Seeks == 1u);
    // A seek is a discontinuity: one camera cut, no extra cut for the 2 s key it jumped over.
    CHECK(FromLater.CutSerialDelta == 1u);
    CHECK(FromStart.CutSerialDelta == 1u);
}

TEST_CASE("Timeline seek that pauses also pauses the music", "[runtime][timeline][audio]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeConfig()));
    const Stage S = BuildStage(Engine);
    GetTimeline(Engine, S).AudioPath = core::SoundPath("engine://audio/stage_timeline_tone.wav");
    GetTimeline(Engine, S).Playing = true;
    REQUIRE(Engine.StepFrames(30) == 30ULL);
    REQUIRE(GetTimelineRun(Engine, S).AudioReady);
    const auto MusicState = [&Engine]() {
        const core::Json Streams = Engine.GetAudioEngine().Inspect()["streams"];
        REQUIRE(Streams.Size() == 1u);
        return Streams[0];
    };
    CHECK(MusicState()["playing"] == true);

    // A seek while paused (TimelineSeekRequest with Timeline playing off) must silence the music, not only hold the
    // time.
    SeekTimeline(Engine, S, 0.0f);
    GetTimeline(Engine, S).Playing = false;
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(MusicState()["playing"] == false);
    const u64 HeldCursor = MusicState()["cursor_frames"].AsU64().value_or(0);
    REQUIRE(Engine.StepFrames(30) == 30ULL);
    CHECK(MusicState()["playing"] == false);
    CHECK(MusicState()["cursor_frames"].AsU64().value_or(0) == HeldCursor);
    CHECK(GetTimelineRun(Engine, S).TimeSec == 0.0f);

    // Playing again starts the music from the held time.
    GetTimeline(Engine, S).Playing = true;
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(MusicState()["playing"] == true);
    Engine.Shutdown();
}

#if defined(PLANA_HAS_COOKER)
TEST_CASE("Timeline music given as a manifest key plays the cooked stream", "[runtime][timeline][audio][cooker]") {
    // The cooker files music under "engine://music/<stem>"; the timeline must find it through the manifest, not as a
    // path.
    const std::filesystem::path TemporaryContent = test::MakeUniqueTemporaryPath("plana_timeline_music");
    std::error_code Ec;
    std::filesystem::remove_all(TemporaryContent, Ec);
    std::filesystem::create_directories(TemporaryContent / "cooked");
    const core::Result<cooker::AudioCookSummary> Cooked = cooker::CookAudioFile(
        (test::GetContentDirectory() / "audio" / "stage_timeline_tone.wav").string(),
        (TemporaryContent / "cooked").string()
    );
    if (!Cooked) {
        FAIL(Cooked.error().Message);
    }
    REQUIRE(Cooked->LogicalKey == "engine://music/stage_timeline_tone");

    {
        const test::ScopedConsoleSilence Quiet;
        runtime::Runtime Engine;
        runtime::RuntimeConfig Config = MakeConfig();
        Config.ContentRootDirectory = TemporaryContent.generic_string();
        REQUIRE(Engine.Initialize(Config));
        const Stage S = BuildStage(Engine);
        GetTimeline(Engine, S).AudioPath = core::SoundPath(Cooked->LogicalKey);
        GetTimeline(Engine, S).Playing = true;
        REQUIRE(Engine.StepFrames(30) == 30ULL);
        CHECK(GetTimelineRun(Engine, S).AudioReady);
        const core::Json Streams = Engine.GetAudioEngine().Inspect()["streams"];
        REQUIRE(Streams.Size() == 1u);
        CHECK(Streams[0]["source"] == "paudio");
        CHECK(Streams[0]["playing"] == true);
        Engine.Shutdown();
    }
    std::filesystem::remove_all(TemporaryContent, Ec);
}
#endif

TEST_CASE("Timeline pauses by itself at its end", "[runtime][timeline]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeConfig()));
    const Stage S = BuildStage(Engine);
    GetTimeline(Engine, S).Playing = true;

    // The first tick anchors at 0; 240 more reach the 4 s end exactly, which still plays.
    REQUIRE(Engine.StepFrames(241) == 241ULL);
    CHECK(GetTimelineRun(Engine, S).TimeSec == 4.0f);
    CHECK_FALSE(GetTimelineRun(Engine, S).AtEnd);
    // The first tick past the end holds on the end (the game's Playing stays as it was).
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(GetTimelineRun(Engine, S).AtEnd);
    CHECK(GetTimeline(Engine, S).Playing);
    CHECK(GetTimelineRun(Engine, S).TimeSec == 4.0f);
    REQUIRE(Engine.StepFrames(30) == 30ULL);
    CHECK(GetTimelineRun(Engine, S).TimeSec == 4.0f);

    // A seek with play starts it again.
    SeekTimeline(Engine, S, 1.0f);
    GetTimeline(Engine, S).Playing = true;
    REQUIRE(Engine.StepFrames(31) == 31ULL);
    CHECK_FALSE(GetTimelineRun(Engine, S).AtEnd);
    CHECK(GetTimelineRun(Engine, S).TimeSec == Catch::Approx(1.5f).margin(1e-5f));
    Engine.Shutdown();
}

TEST_CASE("Timeline music with a negative offset starts that much later", "[runtime][timeline][audio]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeConfig()));
    const Stage S = BuildStage(Engine);
    GetTimeline(Engine, S).AudioPath = core::SoundPath("engine://audio/stage_timeline_tone.wav");
    GetTimeline(Engine, S).AudioOffsetSec = -0.5f;
    GetTimeline(Engine, S).Playing = true;
    const auto Cursor = [&Engine]() {
        const core::Json Streams = Engine.GetAudioEngine().Inspect()["streams"];
        REQUIRE(Streams.Size() == 1u);
        return Streams[0]["cursor_frames"].AsU64().value_or(0);
    };

    // The first tick anchors timeline time 0 and opens the music; it must wait 0.5 s (30 ticks) of clock.
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    REQUIRE(GetTimelineRun(Engine, S).AudioReady);
    // The music ends 0.5 s later on the timeline than in the file: 40.5 s.
    CHECK(GetTimelineRun(Engine, S).DurationSec == Catch::Approx(40.5f));
    REQUIRE(Engine.StepFrames(30) == 30ULL);
    CHECK(GetTimelineRun(Engine, S).TimeSec == 0.5f);
    CHECK(Cursor() == 0u);
    // Timeline 0.5 s + one tick = music 1/60 s.
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Cursor() == 800u);

    // A seek back into the waiting stretch waits again, from the music's first frame.
    // The seek tick plus 15 more (12,000 frames) reach the music's start.
    SeekTimeline(Engine, S, 0.25f);
    REQUIRE(Engine.StepFrames(16) == 16ULL);
    CHECK(Cursor() == 0u);
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(Cursor() == 800u);
    Engine.Shutdown();
}

TEST_CASE("Timeline drives its performer without overwriting the authored settings", "[runtime][timeline]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeConfig()));
    const Stage S = BuildStage(Engine);
    world::World& World = Engine.GetWorld();
    const world::EntityId Dancer = World.Spawn("Dancer");
    World.AddOrReplace<world::TransformComponent>(Dancer);
    World.AddOrReplace<world::MeshComponent>(Dancer);
    World.AddOrReplace<anim::SkinnedMeshComponent>(Dancer);
    World.AddOrReplace<anim::AnimatorComponent>(Dancer).StartTimeSec = 0.25f;
    World.AddOrReplace<anim::AnimationGraphPlayerComponent>(Dancer).Graph =
        core::AnimationGraphPath(test::BlendSpaceGraph);
    World.AddOrReplace<anim::ExpressionComponent>(Dancer).AutoBlinkEnabled = true;
    GetTimeline(Engine, S).Performer = World.MakeRef(Dancer);
    GetTimeline(Engine, S).Playing = true;

    REQUIRE(Engine.StepFrames(61) == 61ULL);
    const auto* Animator = World.TryGet<anim::AnimatorComponent>(Dancer);
    const auto* Run = World.TryGet<anim::AnimatorRuntimeComponent>(Dancer);
    REQUIRE(Animator != nullptr);
    REQUIRE(Run != nullptr);
    // The drive carries the timeline clip and time, and anim.prepare took it this tick.
    CHECK(Run->ExternalDriveApplied);
    CHECK(Run->ExternalClipPath.GetPath() == ClipPath);
    CHECK(Run->ExternalTimeSec == GetTimelineRun(Engine, S).TimeSec);
    CHECK(World.TakeRequests<anim::AnimationExternalDriveRequest>().empty());
    // What the scene authored is untouched, so removing the timeline hands the dancer back as it was.
    CHECK(Animator->Playing);
    CHECK(Animator->StartTimeSec == 0.25f);
    CHECK_FALSE(World.Has<anim::AnimationClipPlayerComponent>(Dancer));
    REQUIRE(World.TryGet<anim::AnimationGraphPlayerComponent>(Dancer) != nullptr);
    CHECK(World.TryGet<anim::AnimationGraphPlayerComponent>(Dancer)->Graph.GetPath() == test::BlendSpaceGraph);
    CHECK(World.TryGet<anim::ExpressionComponent>(Dancer)->AutoBlinkEnabled);

    REQUIRE(World.Remove<world::TimelineComponent>(S.Timeline));
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK_FALSE(World.TryGet<anim::AnimatorRuntimeComponent>(Dancer)->ExternalDriveApplied);
    CHECK(World.Has<anim::AnimationGraphPlayerComponent>(Dancer));

    Engine.Shutdown();
}

TEST_CASE("Timeline pose holds through zero-dt refreshes between ticks", "[runtime][timeline][anim]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeConfig()));
    const Stage S = BuildStage(Engine);
    asset::AssetManager& Assets = Engine.GetAssetManager();

    // Two joints; the clip slides the child 0 -> 4 m along +X over 4 s. The authored Animator plays no clip.
    asset::SkeletonAssetData Skeleton{};
    Skeleton.RootJointIndex = 0u;
    Skeleton.Joints.push_back(asset::SkeletonJointDescription{.Name = "Root", .ParentIndex = -1});
    Skeleton.Joints.push_back(
        asset::SkeletonJointDescription{
            .Name = "Hips",
            .ParentIndex = 0,
            .BindTranslation = core::Vec3{0.0f, 1.0f, 0.0f}
        }
    );
    (void)Assets.RegisterMemorySkeleton("engine://test_timeline/skeleton", Skeleton);
    asset::AnimationAssetData Dance{};
    Dance.LogicalPath = "engine://test_timeline/dance";
    Dance.ClipName = "dance";
    Dance.DurationSec = 4.0f;
    Dance.KeyframeTimes = {0.0f, 4.0f};
    Dance.KeyframeValues = {0.0f, 1.0f, 0.0f, 4.0f, 1.0f, 0.0f};
    asset::AnimationChannelBinaryDescription Slide{};
    Slide.TargetJointIndex = 1u;
    Slide.TargetProperty = asset::AnimationTargetProperty::Translation;
    Slide.Interpolation = asset::AnimationInterpolation::Linear;
    Slide.SampleCount = 2u;
    Dance.Channels.push_back(Slide);
    (void)Assets.RegisterMemoryAnimation("engine://test_timeline/dance", Dance);

    world::World& World = Engine.GetWorld();
    const world::EntityId Dancer = World.Spawn("Dancer");
    World.AddOrReplace<world::TransformComponent>(Dancer);
    World.AddOrReplace<world::MeshComponent>(Dancer);
    World.AddOrReplace<anim::SkinnedMeshComponent>(Dancer).SkeletonAssetPath =
        core::SkeletonPath("engine://test_timeline/skeleton");
    World.AddOrReplace<anim::AnimatorComponent>(Dancer);
    World.AddOrReplace<anim::AnimationClipPlayerComponent>(Dancer);
    world::TimelineComponent& Timeline = GetTimeline(Engine, S);
    Timeline.ClipPath = core::AnimationClipPath("engine://test_timeline/dance");
    Timeline.Performer = World.MakeRef(Dancer);
    Timeline.Playing = true;

    REQUIRE(Engine.StepFrames(61) == 61ULL);
    const auto HipsX = [&Engine, Dancer]() {
        const auto Matrices = plana::anim::FindModelSpaceMatrices(Engine.GetWorld(), Dancer);
        REQUIRE(Matrices.size() == 2u);
        return Matrices[1][3].x;
    };
    const f32 TickX = HipsX();
    CHECK(TickX == Catch::Approx(GetTimelineRun(Engine, S).TimeSec).margin(0.02f));
    CHECK(TickX > 0.5f);
    CHECK(World.TryGet<anim::AnimatorRuntimeComponent>(Dancer)->ExternalDriveApplied);

    // A frame without a tick (or an offscreen capture) refreshes the pose with zero dt: it keeps the drive.
    test::RunAnimationTick(Engine.GetAnimationEngine(), World, Assets, Engine.GetJobSystem(), 0.0f);
    CHECK(HipsX() == Catch::Approx(TickX).margin(1e-4f));

    // Without the timeline the next tick hands the dancer back to its (empty) authored clip: bind pose.
    REQUIRE(World.Remove<world::TimelineComponent>(S.Timeline));
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK_FALSE(World.TryGet<anim::AnimatorRuntimeComponent>(Dancer)->ExternalDriveApplied);
    CHECK(HipsX() == Catch::Approx(0.0f).margin(1e-4f));
    test::RunAnimationTick(Engine.GetAnimationEngine(), World, Assets, Engine.GetJobSystem(), 0.0f);
    CHECK(HipsX() == Catch::Approx(0.0f).margin(1e-4f));

    Engine.Shutdown();
}

TEST_CASE("Agents play, pause and seek a timeline with the shared edit tools", "[runtime][agent][timeline]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeConfig()));
    const Stage S = BuildStage(Engine);
    agent::AgentDispatcher Dispatcher(Engine);
    i32 NextId = 1;
    const auto Call = [&Dispatcher, &NextId](const char* Method, const core::Json& Params) {
        return Dispatcher.ExecuteRequest({
            {"jsonrpc", "2.0"},
            {"id", NextId++},
            {"method", Method},
            {"params", Params},
        });
    };
    const std::string TimelineUuid =
        Engine.GetWorld().GetUuid(Engine.GetWorld().FindEntityByName("Timeline")).ToString();
    const auto SetPlaying = [&Call, &TimelineUuid](bool Playing) {
        return Call("entity_patch", {{"uuid", TimelineUuid}, {"components", {{"Timeline", {{"playing", Playing}}}}}});
    };
    // Every Timeline with its TimelineRuntime (world_query) and the audio clock (engine_state audio), as an agent
    // reads them; this scene has one. Before its first tick there is no TimelineRuntime yet: zero time.
    const auto InspectTimelines = [&Call] {
        const core::Json Query = Call("world_query", core::Json::MakeObject());
        REQUIRE(Query.Contains("result"));
        const test::WorldQueryNames Names(Query["result"]["entities"]);
        const auto Binding = [&Names](const core::Json& Ref) {
            return core::Json{{"resolved", Names.Resolves(Ref)}, {"name", Names.NameOf(Ref)}};
        };
        core::Json Timelines = core::Json::MakeArray();
        for (const core::Json& Entity : Query["result"]["entities"].Elements()) {
            const core::Json& Timeline = Entity["components"]["Timeline"];
            if (!Timeline.IsObject()) {
                continue;
            }
            const core::Json& Run = Entity["components"]["TimelineRuntime"];
            Timelines.PushBack({
                {"uuid", Entity["uuid"]},
                {"playing", Timeline["playing"].AsBool().value_or(false) && !Run["at_end"].AsBool().value_or(false)},
                {"time_sec", Run["time_sec"].AsF64().value_or(0.0)},
                {"clip_ready", Run["clip_ready"].AsBool().value_or(false)},
                {"bindings",
                 {
                     {"performer", Binding(Timeline["performer"])},
                     {"camera", Binding(Timeline["camera"])},
                     {"light", Binding(Timeline["light"])},
                 }},
            });
        }
        REQUIRE(Timelines.Size() == 1u);
        const core::Json Audio = Call("engine_state", {{"subsystem", "audio"}});
        REQUIRE(Audio.Contains("result"));
        return core::Json{{"timelines", std::move(Timelines)}, {"audio_clock", Audio["result"]["clock"]}};
    };

    // Before its first tick too.
    const core::Json First = InspectTimelines()["timelines"][usize{0}];
    CHECK(First["uuid"] == TimelineUuid);
    CHECK(First["time_sec"].AsF32().value_or(-1.0f) == 0.0f);
    CHECK(First["bindings"]["camera"]["name"] == "TimelineCamera");
    CHECK(First["bindings"]["light"]["resolved"].AsBool().value_or(false));
    CHECK_FALSE(First["bindings"]["performer"]["resolved"].AsBool().value_or(false));

    REQUIRE(SetPlaying(true).Contains("result"));
    REQUIRE(Engine.StepFrames(61) == 61ULL);
    const core::Json Inspect = InspectTimelines();
    CHECK(Inspect["timelines"][usize{0}]["playing"].AsBool().value_or(false));
    CHECK(Inspect["timelines"][usize{0}]["time_sec"].AsF32().value_or(0.0f) == 1.0f);
    CHECK(Inspect["timelines"][usize{0}]["clip_ready"].AsBool().value_or(false));
    CHECK(Inspect["audio_clock"]["sample_rate"].AsU32().value_or(0) == 48000u);
    CHECK(Inspect["audio_clock"]["frames"].AsU64().value_or(0) > 0u);

    // Seek and pause; the seek lands on the next tick and the time then holds.
    const core::Json Seek = Call(
        "world_send_request",
        {{"type", "TimelineSeekRequest"}, {"fields", {{"target", TimelineUuid}, {"time_sec", 3.0}}}}
    );
    REQUIRE(Seek.Contains("result"));
    REQUIRE(SetPlaying(false).Contains("result"));
    REQUIRE(Engine.StepFrames(5) == 5ULL);
    CHECK(GetTimelineRun(Engine, S).TimeSec == 3.0f);
    CHECK(GetTimelineRun(Engine, S).SeekCount == 1u);
    CHECK_FALSE(InspectTimelines()["timelines"][usize{0}]["playing"].AsBool().value_or(true));

    REQUIRE(SetPlaying(true).Contains("result"));
    REQUIRE(Engine.StepFrames(6) == 6ULL);
    CHECK(GetTimelineRun(Engine, S).TimeSec == Catch::Approx(3.1f).margin(1e-5f));

    Engine.Shutdown();
}
