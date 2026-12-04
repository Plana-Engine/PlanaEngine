#include <array>
#include <catch2/catch_test_macros.hpp>
#include <vector>

#include "TestGpu.h"
#include "plana/core/Log.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/ReflectionProbePlan.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"

using namespace plana;

namespace {

[[nodiscard]] render::RenderReflectionProbe MakeProbe(u64 EntityId, core::Vec3 HalfExtents, f64 X = 0.0) {
    render::RenderReflectionProbe Probe{};
    Probe.EntityId = EntityId;
    Probe.WorldPosition = core::WorldPosition64{X, 1.0, 0.0};
    Probe.HalfExtentsM = HalfExtents;
    return Probe;
}

[[nodiscard]] render::RenderObject MakeBox(core::Vec3 Center, core::Vec3 Size) {
    render::RenderObject Box{};
    Box.MeshKind = render::RenderMeshKind::Box;
    Box.UseBindlessChecker = false;
    Box.WorldPosition = core::WorldPosition64{Center.x, Center.y, Center.z};
    Box.Scale = Size;
    Box.TintColor = core::Vec4{0.3f, 0.3f, 0.3f, 1.0f};
    return Box;
}

// A closed 6 x 3 x 6 m grey room lit only by the sky IBL, seen from inside looking at the floor. Without a probe the
// sky light reaches the floor straight through the walls; a probe captured inside sees only the dim walls.
[[nodiscard]] render::RenderScene MakeClosedRoom(bool WithProbe) {
    render::RenderScene Scene{};
    Scene.UsePbrPipeline = true;
    Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 1.5, 1.5};
    Scene.Camera.Forward = glm::normalize(core::Vec3{0.0f, -1.5f, -2.0f});
    Scene.Camera.AspectRatio = 320.0f / 240.0f;
    Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
    Scene.PostProcess.AutoExposureEnabled = false;
    Scene.Environment.SunIntensity = 0.0f;
    Scene.Objects.push_back(MakeBox({0.0f, -0.1f, 0.0f}, {6.4f, 0.2f, 6.4f}));
    Scene.Objects.push_back(MakeBox({0.0f, 3.1f, 0.0f}, {6.4f, 0.2f, 6.4f}));
    Scene.Objects.push_back(MakeBox({3.1f, 1.5f, 0.0f}, {0.2f, 3.4f, 6.4f}));
    Scene.Objects.push_back(MakeBox({-3.1f, 1.5f, 0.0f}, {0.2f, 3.4f, 6.4f}));
    Scene.Objects.push_back(MakeBox({0.0f, 1.5f, 3.1f}, {6.4f, 3.4f, 0.2f}));
    Scene.Objects.push_back(MakeBox({0.0f, 1.5f, -3.1f}, {6.4f, 3.4f, 0.2f}));
    if (WithProbe) {
        // The box reaches past the walls by the blend distance, so the floor and walls get the probe at full weight
        // (a surface on the box face itself would get no probe at all).
        render::RenderReflectionProbe Probe = MakeProbe(42u, core::Vec3{3.5f, 2.0f, 3.5f});
        Probe.WorldPosition = core::WorldPosition64{0.0, 1.5, 0.0};
        Probe.BlendDistanceM = 0.5f;
        Scene.ReflectionProbes.push_back(Probe);
    }
    return Scene;
}

[[nodiscard]] f64 MeanLuminance(const render::ImageRgba8& Image) {
    f64 Sum = 0.0;
    usize Count = 0;
    for (u32 Y = Image.Height / 4u; Y < Image.Height * 3u / 4u; ++Y) {
        for (u32 X = Image.Width / 4u; X < Image.Width * 3u / 4u; ++X) {
            const usize Offset = (static_cast<usize>(Y) * Image.Width + X) * 4u;
            Sum +=
                0.2126 * Image.Pixels[Offset] + 0.7152 * Image.Pixels[Offset + 1] + 0.0722 * Image.Pixels[Offset + 2];
            ++Count;
        }
    }
    return Count > 0 ? Sum / static_cast<f64>(Count) : 0.0;
}

}  // namespace

TEST_CASE("Reflection probes order smallest first and keep their slots", "[render][probes]") {
    const std::vector<render::RenderReflectionProbe> Probes{
        MakeProbe(1u, {10.0f, 5.0f, 10.0f}),
        MakeProbe(2u, {2.0f, 2.0f, 2.0f}),
        MakeProbe(3u, {4.0f, 2.0f, 4.0f}),
    };
    const std::vector<u32> Order = render::OrderReflectionProbes(Probes);
    REQUIRE(Order == std::vector<u32>{1u, 2u, 0u});

    std::array<u64, render::MaxReflectionProbes> Slots{};
    const std::vector<u32> FirstSlots = render::AssignReflectionProbeSlots(Probes, Order, Slots);
    REQUIRE(FirstSlots == std::vector<u32>{0u, 1u, 2u});

    // Probe 2 goes away and probe 4 arrives: 3 and 1 keep their slots, 4 takes the freed one.
    const std::vector<render::RenderReflectionProbe> Later{
        MakeProbe(1u, {10.0f, 5.0f, 10.0f}),
        MakeProbe(4u, {1.0f, 1.0f, 1.0f}),
        MakeProbe(3u, {4.0f, 2.0f, 4.0f}),
    };
    const std::vector<u32> LaterOrder = render::OrderReflectionProbes(Later);
    REQUIRE(LaterOrder == std::vector<u32>{1u, 2u, 0u});
    const std::vector<u32> LaterSlots = render::AssignReflectionProbeSlots(Later, LaterOrder, Slots);
    CHECK(LaterSlots == std::vector<u32>{0u, 1u, 2u});
    CHECK(Slots[0] == 4u);
    CHECK(Slots[1] == 3u);
    CHECK(Slots[2] == 1u);

    // More probes than MaxReflectionProbes: the largest are dropped.
    std::vector<render::RenderReflectionProbe> Many;
    for (u32 Index = 0; Index < render::MaxReflectionProbes + 2u; ++Index) {
        const f32 Half = 1.0f + static_cast<f32>(Index);
        Many.push_back(MakeProbe(100u + Index, {Half, Half, Half}));
    }
    const std::vector<u32> ManyOrder = render::OrderReflectionProbes(Many);
    REQUIRE(ManyOrder.size() == render::MaxReflectionProbes);
    CHECK(ManyOrder.back() == render::MaxReflectionProbes - 1u);
}

TEST_CASE("Reflection probe capture keys change with position, recapture counter and content", "[render][probes]") {
    const render::RenderReflectionProbe Probe = MakeProbe(7u, {2.0f, 2.0f, 2.0f});
    const u64 Key = render::ComputeReflectionProbeCaptureKey(Probe, 1u);
    CHECK(Key != 0u);
    CHECK(render::ComputeReflectionProbeCaptureKey(Probe, 1u) == Key);
    CHECK(render::ComputeReflectionProbeCaptureKey(Probe, 2u) != Key);
    render::RenderReflectionProbe Moved = Probe;
    Moved.WorldPosition.X += 0.25;
    CHECK(render::ComputeReflectionProbeCaptureKey(Moved, 1u) != Key);
    render::RenderReflectionProbe Bumped = Probe;
    ++Bumped.RecaptureCounter;
    CHECK(render::ComputeReflectionProbeCaptureKey(Bumped, 1u) != Key);
    // Box size and brightness are applied while shading and need no new capture.
    render::RenderReflectionProbe Resized = Probe;
    Resized.HalfExtentsM = core::Vec3{5.0f, 5.0f, 5.0f};
    Resized.IntensityScale = 2.0f;
    CHECK(render::ComputeReflectionProbeCaptureKey(Resized, 1u) == Key);
}

TEST_CASE("A reflection probe inside a closed room replaces the sky light", "[render][probes]") {
    const bool PreviousConsole = core::Logger::IsConsoleEnabled();
    core::Logger::SetConsoleEnabled(false);

    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    Config.DemoScene = render::DemoSceneKind::WorldScene;
    if (!TargetRenderer.Initialize(Config)) {
        core::Logger::SetConsoleEnabled(PreviousConsole);
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping reflection probe test");
    }

    TargetRenderer.SetRenderScene(MakeClosedRoom(false));
    for (u32 Frame = 0; Frame < 3u; ++Frame) {
        REQUIRE(TargetRenderer.RenderFrame(true));
    }
    CHECK(TargetRenderer.GetLastFrameStats().ReflectionProbes == 0u);
    render::ImageRgba8 SkyLit{};
    REQUIRE(TargetRenderer.CaptureOffscreenImage(SkyLit));

    // The probe waits for the content to settle, captures once, then keeps its cubemaps.
    TargetRenderer.SetRenderScene(MakeClosedRoom(true));
    u32 CaptureFrames = 0;
    for (u32 Frame = 0; Frame < 10u; ++Frame) {
        REQUIRE(TargetRenderer.RenderFrame(true));
        CaptureFrames += TargetRenderer.GetLastFrameStats().ReflectionProbeCaptured ? 1u : 0u;
    }
    CHECK(CaptureFrames == 1u);
    CHECK(TargetRenderer.GetLastFrameStats().ReflectionProbes == 1u);
    CHECK_FALSE(TargetRenderer.GetLastFrameStats().ReflectionProbeCaptured);
    render::ImageRgba8 ProbeLit{};
    REQUIRE(TargetRenderer.CaptureOffscreenImage(ProbeLit));
    (void)test::SaveTestImage("reflection_probe_before", SkyLit);
    (void)test::SaveTestImage("reflection_probe_after", ProbeLit);

    const f64 SkyLuminance = MeanLuminance(SkyLit);
    const f64 ProbeLuminance = MeanLuminance(ProbeLit);
    INFO("sky-lit floor luminance " << SkyLuminance << ", probe-lit " << ProbeLuminance);
    CHECK(SkyLuminance > 10.0);
    CHECK(ProbeLuminance < SkyLuminance * 0.7);
    CHECK(ProbeLuminance > 0.5);

    const rhi::ValidationStats Validation = TargetRenderer.GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    CHECK(Validation.WarningCount == 0u);

    TargetRenderer.Shutdown();
    core::Logger::SetConsoleEnabled(PreviousConsole);
}
