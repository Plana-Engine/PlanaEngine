#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <filesystem>
#include <span>
#include <string>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPaths.h"
#include "TestRuntimeConfig.h"
#include "plana/anim/AnimationEngine.h"
#include "plana/asset/AssetFormat.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/AudioClock.h"
#include "plana/world/Components.h"
#include "plana/world/TimelineComponent.h"
#include "plana/world/World.h"

// The stage timeline showcase (scripts/generate_stage_timeline_scene.py): the night stage of TestStageLighting.cpp
// driven by a cooked procedural VMD (camera shots with cuts, moon light keys) and a procedural test tone on the
// audio clock.

namespace {

using namespace plana;

constexpr const char* StageScene = PLANA_TEST_SCENE_DIR "/stage_timeline.scene.json";

[[nodiscard]] runtime::RuntimeConfig MakeConfig(bool Graphics) {
    runtime::RuntimeConfig Config = plana::test::MakeHeadlessConfig("plana-stage-timeline");
    Config.Graphics = Graphics ? runtime::GraphicsMode::Enabled : runtime::GraphicsMode::Disabled;
    Config.EnableGpuValidation = Graphics;
    Config.InitialScenePath = StageScene;
    Config.Window.Width = 320;
    Config.Window.Height = 240;
    return Config;
}

[[nodiscard]] world::EntityId FindNamed(runtime::Runtime& Engine, const char* Name) {
    const world::EntityId Entity = Engine.GetWorld().FindEntityByName(Name);
    REQUIRE(Entity.IsValid());
    return Entity;
}

[[nodiscard]] world::TimelineComponent& GetTimeline(runtime::Runtime& Engine) {
    auto* Timeline = Engine.GetWorld().TryGet<world::TimelineComponent>(FindNamed(Engine, "StageTimeline"));
    REQUIRE(Timeline != nullptr);
    return *Timeline;
}

// What runtime.timeline computed (time, length, load state), after the timeline's first tick.
[[nodiscard]] const world::TimelineRuntimeComponent& GetTimelineRun(runtime::Runtime& Engine) {
    const auto* TimelineRun =
        Engine.GetWorld().TryGet<world::TimelineRuntimeComponent>(FindNamed(Engine, "StageTimeline"));
    REQUIRE(TimelineRun != nullptr);
    return *TimelineRun;
}

[[nodiscard]] core::Vec3 OrbitPosition(core::Vec3 Target, core::Vec3 PitchYawRoll, f32 Distance) {
    // The orbit angles turn about +Y, then +X, then +Z, as the cooked VMD channel stores them.
    const core::Quat Rotation = glm::angleAxis(PitchYawRoll.y, core::Vec3{0.0f, 1.0f, 0.0f}) *
        glm::angleAxis(PitchYawRoll.x, core::Vec3{1.0f, 0.0f, 0.0f}) *
        glm::angleAxis(PitchYawRoll.z, core::Vec3{0.0f, 0.0f, 1.0f});
    return Target + (Rotation * (core::Axis::Forward * Distance));
}

[[nodiscard]] core::Vec3 CameraPosition(runtime::Runtime& Engine) {
    const auto* Transform = Engine.GetWorld().TryGet<world::TransformComponent>(FindNamed(Engine, "TimelineCamera"));
    REQUIRE(Transform != nullptr);
    return core::Vec3{
        static_cast<f32>(Transform->Position.X),
        static_cast<f32>(Transform->Position.Y),
        static_cast<f32>(Transform->Position.Z),
    };
}

// A 4-minute camera clip: 24 ten-second orbit shots with a hard cut between each.
[[nodiscard]] asset::AnimationAssetData MakeLongClip() {
    asset::AnimationAssetData Clip{};
    Clip.LogicalPath = "engine://test/long_stage_timeline";
    Clip.ClipName = "long_stage";
    Clip.DurationSec = 240.0f;
    std::vector<f32> Times;
    std::vector<f32> Values;
    for (u32 Shot = 0; Shot < 24u; ++Shot) {
        const auto Start = static_cast<f32>(Shot * 10u);
        const f32 Yaw = (Shot % 2u == 0u) ? -0.4f : 0.4f;
        for (const f32 Key : {0.0f, 1.0f}) {
            Times.push_back(Start + (Key * 10.0f));
            const std::array<f32, 8> Orbit{0.0f, 1.3f, 0.0f, -0.1f, Yaw * (1.0f - (2.0f * Key)), 0.0f, 6.0f, 36.0f};
            Values.insert(Values.end(), Orbit.begin(), Orbit.end());
        }
        if (Shot > 0u) {
            Clip.CutTimes.push_back(Start);
        }
    }
    asset::AnimationChannelBinaryDescription Channel{};
    Channel.TargetProperty = asset::AnimationTargetProperty::CameraOrbit;
    Channel.Interpolation = asset::AnimationInterpolation::Linear;
    Channel.SampleCount = static_cast<u32>(Times.size());
    Channel.ValueArity = 8;
    Channel.ChannelFlags = asset::AnimationChannelFlags::HasTargetName;
    Clip.ChannelTargetNames.emplace_back("camera");
    Clip.KeyframeTimes = std::move(Times);
    Clip.KeyframeValues = std::move(Values);
    Clip.Channels.push_back(Channel);
    return Clip;
}

[[nodiscard]] bool AllFinite(std::span<const core::Mat4> Palette) {
    for (const core::Mat4& Matrix : Palette) {
        for (glm::length_t Column = 0; Column < 4; ++Column) {
            for (glm::length_t Row = 0; Row < 4; ++Row) {
                if (!std::isfinite(Matrix[Column][Row])) {
                    return false;
                }
            }
        }
    }
    return true;
}

}  // namespace

TEST_CASE("Stage scene plays the cooked camera / light clip and the test tone", "[render][runtime][timeline][stage]") {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeConfig(false)));
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    {
        const world::TimelineRuntimeComponent& TimelineRun = GetTimelineRun(Engine);
        CHECK(TimelineRun.ClipReady);
        CHECK(TimelineRun.AudioReady);
        CHECK(TimelineRun.DurationSec == Catch::Approx(40.0f));
        CHECK(GetTimeline(Engine).Playing);
    }

    // First shot: wide orbit at yaw -0.25, 7.5 m.
    const core::Vec3 Start = CameraPosition(Engine);
    const core::Vec3 ExpectedStart = OrbitPosition({0.0f, 1.3f, 0.0f}, {0.1f, -0.25f, 0.0f}, 7.5f);
    CHECK(glm::distance(Start, ExpectedStart) < 2e-3f);

    // The tick that reaches 10 s crosses the first cut and lands on the close shot.
    REQUIRE(Engine.StepFrames(599) == 599ULL);
    CHECK(GetTimelineRun(Engine).CutCount == 0u);
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    CHECK(GetTimelineRun(Engine).TimeSec == 10.0f);
    CHECK(GetTimelineRun(Engine).CutCount == 1u);
    const core::Vec3 Close = CameraPosition(Engine);
    const core::Vec3 ExpectedClose = OrbitPosition({0.0f, 1.45f, 0.0f}, {0.03f, 0.35f, 0.0f}, 2.8f);
    INFO("close shot camera " << Close.x << ", " << Close.y << ", " << Close.z);
    CHECK(glm::distance(Close, ExpectedClose) < 2e-3f);
    const auto* Projection = Engine.GetWorld().TryGet<world::ProjectionComponent>(FindNamed(Engine, "TimelineCamera"));
    REQUIRE(Projection != nullptr);
    CHECK(Projection->FovYDeg.Value == Catch::Approx(30.0f).margin(1e-3f));

    // Moon light keys: pink at 20 s.
    REQUIRE(Engine.StepFrames(600) == 600ULL);
    CHECK(GetTimelineRun(Engine).TimeSec == 20.0f);
    CHECK(GetTimelineRun(Engine).CutCount == 2u);
    REQUIRE(GetTimelineRun(Engine).SunColorKeyed);
    const core::Vec3 Moon = GetTimelineRun(Engine).SunColor;
    CHECK(Moon.x == Catch::Approx(0.85f).margin(1e-3f));
    CHECK(Moon.y == Catch::Approx(0.5f).margin(1e-3f));
    CHECK(Moon.z == Catch::Approx(0.75f).margin(1e-3f));

    Engine.Shutdown();
}

TEST_CASE(
    "Stage timeline runs 4 minutes on the audio clock without drift (no render)",
    "[render][runtime][timeline][stage]"
) {
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    REQUIRE(Engine.Initialize(MakeConfig(false)));
    (void)Engine.GetAssetManager().RegisterMemoryAnimation("engine://test/long_stage_timeline", MakeLongClip());
    GetTimeline(Engine).ClipPath = "engine://test/long_stage_timeline";
    const world::EntityId Heroine = FindNamed(Engine, "VrmHeroine");

    // 14,401 ticks: the first anchors at time 0, then 14,400 ticks are exactly 240 s of audio clock.
    REQUIRE(Engine.StepFrames(1) == 1ULL);
    u64 Ticks = 1;
    while (Ticks < 14401u) {
        REQUIRE(Engine.StepFrames(600) == 600ULL);
        Ticks += 600u;
        const world::TimelineRuntimeComponent& Timeline = GetTimelineRun(Engine);
        const f64 Expected = static_cast<f64>(Ticks - 1u) / 60.0;
        INFO("tick " << Ticks);
        REQUIRE(Timeline.TimeSec == Catch::Approx(Expected).margin(1e-4));
        const core::Vec3 Camera = CameraPosition(Engine);
        REQUIRE((std::isfinite(Camera.x) && std::isfinite(Camera.y) && std::isfinite(Camera.z)));
        REQUIRE(AllFinite(plana::anim::FindSkinningPalette(Engine.GetWorld(), Heroine)));
    }
    const world::TimelineRuntimeComponent& Timeline = GetTimelineRun(Engine);
    CHECK(Timeline.TimeSec == 240.0f);
    CHECK(Timeline.CutCount == 23u);
    CHECK(Timeline.SeekCount == 0u);
    const auto* Clock = Engine.GetWorld().TryGetResource<world::AudioClock>();
    REQUIRE(Clock != nullptr);
    CHECK(Timeline.AnchorClockFrames + (240ULL * 48000ULL) == Clock->Frames);
    CHECK_FALSE(plana::anim::FindSkinningPalette(Engine.GetWorld(), Heroine).empty());

    Engine.Shutdown();
}

TEST_CASE("Stage timeline golden images at fixed audio clock times", "[render][stage][golden]") {
    // Times on the timeline; 10 s + 2 frames is just after the first cut (the camera history reset on the cut).
    struct Shot {
        const char* Golden;
        f64 TimeSec;
    };
    constexpr std::array<Shot, 2> Shots{{
        {.Golden = "stage_timeline_t10_cut_320x240.png", .TimeSec = 10.0 + (2.0 / 60.0)},
        {.Golden = "stage_timeline_t35_320x240.png", .TimeSec = 35.0},
    }};
    const test::ScopedConsoleSilence Quiet;
    runtime::Runtime Engine;
    if (!Engine.Initialize(MakeConfig(true))) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping stage goldens");
    }
    const bool Software = Engine.GetRenderer()->GetDevice().GetProperties().IsSoftwareRasterizer;
    for (const Shot& Item : Shots) {
        INFO("golden " << Item.Golden);
        const std::filesystem::path GoldenPath = test::GetGoldenDirectory() / Item.Golden;
        // Seek 7 ticks early and play into the time, so TAA / fog history has 7 frames after the seek's cut.
        world::TimelineComponent& Timeline = GetTimeline(Engine);
        Engine.GetWorld().SendRequest(
            world::TimelineSeekRequest{
                .Target = Engine.GetWorld().MakeRef(FindNamed(Engine, "StageTimeline")),
                .TimeSec = static_cast<f32>(Item.TimeSec - (7.0 / 60.0)),
            }
        );
        Timeline.Playing = true;
        REQUIRE(Engine.StepFrames(8) == 8ULL);
        CHECK(GetTimelineRun(Engine).TimeSec == Catch::Approx(Item.TimeSec).margin(1e-4));
        render::ImageRgba8 Captured{};
        REQUIRE(Engine.RenderAndCaptureOffscreen(Captured, true));
        if (test::CaptureGoldenIfMissing(GoldenPath, Captured)) {
            continue;
        }
        render::ImageRgba8 Expected{};
        REQUIRE(render::LoadPng(GoldenPath.string(), Expected));
        render::GoldenDiffThresholds Thresholds{};
        Thresholds.MaxRmse = 0.03;
        Thresholds.MinSsim = Software ? 0.94 : 0.96;
        const render::ImageDiffResult Diff = render::CompareGoldenImage(Captured, Expected, Thresholds);
        INFO("Golden RMSE=" << Diff.Rmse << " SSIM=" << Diff.Ssim);
        CHECK(Diff.Passed);
    }
    CHECK(GetTimelineRun(Engine).CutCount >= 1u);
    const rhi::ValidationStats Value = Engine.GetRenderer()->GetDevice().GetValidationStats();
    CHECK(Value.ErrorCount == 0u);
    CHECK(Value.WarningCount == 0u);

    Engine.Shutdown();
}
