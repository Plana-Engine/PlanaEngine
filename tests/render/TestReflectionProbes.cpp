#include <array>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <utility>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestRecordedLog.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobPool.h"
#include "plana/core/Log.h"
#include "plana/platform/FileSystem.h"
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

[[nodiscard]] render::RenderScene MakeClosedRoom(bool WithProbe) {
    render::RenderScene Scene{};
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
    const core::WorldPosition64 Camera{0.0, 1.0, 0.0};
    const std::vector<render::RenderReflectionProbe> Probes{
        MakeProbe(1u, {10.0f, 5.0f, 10.0f}),
        MakeProbe(2u, {2.0f, 2.0f, 2.0f}),
        MakeProbe(3u, {4.0f, 2.0f, 4.0f}),
    };
    const std::vector<u32> Order = render::OrderReflectionProbes(Probes, Camera);
    REQUIRE(Order == std::vector<u32>{1u, 2u, 0u});

    std::array<u64, render::MaxReflectionProbes> Slots{};
    const std::vector<u32> FirstSlots = render::AssignReflectionProbeSlots(Probes, Order, Slots);
    REQUIRE(FirstSlots == std::vector<u32>{0u, 1u, 2u});

    const std::vector<render::RenderReflectionProbe> Later{
        MakeProbe(1u, {10.0f, 5.0f, 10.0f}),
        MakeProbe(4u, {1.0f, 1.0f, 1.0f}),
        MakeProbe(3u, {4.0f, 2.0f, 4.0f}),
    };
    const std::vector<u32> LaterOrder = render::OrderReflectionProbes(Later, Camera);
    REQUIRE(LaterOrder == std::vector<u32>{1u, 2u, 0u});
    const std::vector<u32> LaterSlots = render::AssignReflectionProbeSlots(Later, LaterOrder, Slots);
    CHECK(LaterSlots == std::vector<u32>{0u, 1u, 2u});
    CHECK(Slots[0] == 4u);
    CHECK(Slots[1] == 3u);
    CHECK(Slots[2] == 1u);

    std::vector<render::RenderReflectionProbe> Many;
    for (u32 Index = 0; Index < render::MaxReflectionProbes + 2u; ++Index) {
        const f32 Half = 1.0f + static_cast<f32>(Index);
        Many.push_back(MakeProbe(100u + Index, {Half, Half, Half}));
    }
    const std::vector<u32> ManyOrder = render::OrderReflectionProbes(Many, Camera);
    REQUIRE(ManyOrder.size() == render::MaxReflectionProbes);
    CHECK(ManyOrder.back() == render::MaxReflectionProbes - 1u);
}

TEST_CASE("The room the camera stands in keeps its reflection probe among many smaller ones", "[render][probes]") {
    std::vector<render::RenderReflectionProbe> Rooms;
    for (u32 Index = 0; Index < render::MaxReflectionProbes + 4u; ++Index) {
        const f32 Half = Index == 0u ? 6.0f : 1.0f;
        Rooms.push_back(MakeProbe(1u + Index, {Half, Half, Half}, 20.0 * Index));
    }
    const std::vector<u32> Order = render::OrderReflectionProbes(Rooms, core::WorldPosition64{5.0, 1.0, 0.0});
    CHECK(Order == std::vector<u32>{1u, 2u, 3u, 4u, 5u, 6u, 7u, 0u});
}

TEST_CASE("More reflection probes than there is room for are reported once", "[render][probes]") {
    render::Renderer TargetRenderer;
    if (!TargetRenderer.Initialize(
            render::RendererConfig{.Width = 64, .Height = 48, .EnableValidation = true, .EnableSwapchain = false}
        )) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping reflection probe test");
    }
    render::RenderScene Scene = MakeClosedRoom(true);
    for (u32 Index = 0; Index < render::MaxReflectionProbes; ++Index) {
        Scene.ReflectionProbes.push_back(MakeProbe(100u + Index, {1.0f, 1.0f, 1.0f}, 20.0 + Index));
    }
    TargetRenderer.SetRenderScene(std::move(Scene));
    test::RecordedLog Log(core::LogCategory::Render);
    for (u32 Frame = 0; Frame < 3u; ++Frame) {
        REQUIRE(TargetRenderer.RenderFrame(true));
    }
    CHECK(Log.Count("reflection probes", "nearest to the camera") == 1);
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
    ++Bumped.RecaptureSerial;
    CHECK(render::ComputeReflectionProbeCaptureKey(Bumped, 1u) != Key);
    render::RenderReflectionProbe Resized = Probe;
    Resized.HalfExtentsM = core::Vec3{5.0f, 5.0f, 5.0f};
    CHECK(render::ComputeReflectionProbeCaptureKey(Resized, 1u) == Key);
}

TEST_CASE("A reflection probe inside a closed room replaces the sky light", "[render][probes]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping reflection probe test");
    }

    TargetRenderer.SetRenderScene(MakeClosedRoom(false));
    for (u32 Frame = 0; Frame < 3u; ++Frame) {
        REQUIRE(TargetRenderer.RenderFrame(true));
    }
    CHECK(TargetRenderer.GetLastFrameStats().ReflectionProbes == 0u);
    render::ImageRgba8 SkyLit{};
    REQUIRE(TargetRenderer.ReadLastFrameImage(SkyLit));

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
    REQUIRE(TargetRenderer.ReadLastFrameImage(ProbeLit));
    test::SaveTestImage("reflection_probe_before", SkyLit);
    test::SaveTestImage("reflection_probe_after", ProbeLit);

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
}

TEST_CASE("A reflection probe lights a room with a lamp the same under a black sky", "[render][probes]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping reflection probe test");
    }

    const auto RenderRoom = [&TargetRenderer](bool WithProbe, f32 SkyIntensity) {
        render::RenderScene Scene = MakeClosedRoom(WithProbe);
        Scene.Environment.SkyIntensity = SkyIntensity;
        render::RenderLocalLight Lamp{};
        Lamp.Type = render::RenderLocalLightType::Point;
        Lamp.WorldPosition = core::WorldPosition64{0.0, 2.5, 0.0};
        Lamp.Intensity = 2.0f;
        Lamp.RangeM = 10.0f;
        Scene.LocalLights.push_back(Lamp);
        TargetRenderer.SetRenderScene(std::move(Scene));
        for (u32 Frame = 0; Frame < 10u; ++Frame) {
            REQUIRE(TargetRenderer.RenderFrame(true));
        }
        render::ImageRgba8 Image{};
        REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
        return MeanLuminance(Image);
    };
    const f64 LampOnly = RenderRoom(false, 0.0f);
    const f64 BlackSky = RenderRoom(true, 0.0f);
    const f64 FaintSky = RenderRoom(true, 0.01f);
    INFO("lamp only " << LampOnly << ", probe under a black sky " << BlackSky << ", under a faint sky " << FaintSky);
    CHECK(BlackSky > LampOnly * 1.05);
    CHECK(std::abs(BlackSky - FaintSky) < FaintSky * 0.02);

    TargetRenderer.Shutdown();
}

TEST_CASE("A reflection probe captures the same room under an orthographic camera", "[render][probes]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping orthographic probe capture test");
    }

    const auto DrawRoom = [&TargetRenderer](bool Orthographic, u32 RecaptureSerial) {
        render::RenderScene Scene = MakeClosedRoom(true);
        Scene.Environment.SkyIntensity = 0.0f;
        Scene.Camera.Orthographic = Orthographic;
        Scene.Camera.OrthographicHeight = 2.0f;
        Scene.ReflectionProbes.front().RecaptureSerial = RecaptureSerial;
        render::RenderLocalLight Lamp{};
        Lamp.Type = render::RenderLocalLightType::Point;
        Lamp.WorldPosition = core::WorldPosition64{0.0, 2.5, 0.0};
        Lamp.Intensity = 20.0f;
        Lamp.RangeM = 10.0f;
        Scene.LocalLights.push_back(Lamp);
        TargetRenderer.SetRenderScene(std::move(Scene));
        for (u32 Frame = 0; Frame < 10u; ++Frame) {
            REQUIRE(TargetRenderer.RenderFrame(true));
        }
    };
    const auto ReadImage = [&TargetRenderer] {
        render::ImageRgba8 Image{};
        REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
        return Image;
    };
    DrawRoom(false, 0u);
    DrawRoom(true, 0u);
    const render::ImageRgba8 CapturedInPerspective = ReadImage();
    DrawRoom(true, 1u);
    const render::ImageRgba8 CapturedInOrthographic = ReadImage();
    const double Difference = plana::test::MeanAbsoluteDifference(CapturedInPerspective, CapturedInOrthographic);
    INFO("mean difference " << Difference * 255.0 << " of 255");
    CHECK(Difference * 255.0 < 0.05);

    TargetRenderer.Shutdown();
}

TEST_CASE("A reflection probe sees the shadow of a lamp that the camera does not look at", "[render][probes]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping probe lamp shadow test");
    }

    const auto DrawRoom = [&TargetRenderer](const core::Vec3& Forward, u32 RecaptureSerial) {
        render::RenderScene Scene = MakeClosedRoom(true);
        Scene.Environment.SkyIntensity = 0.0f;
        Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 1.5, -1.0};
        Scene.Camera.Forward = Forward;
        Scene.ReflectionProbes.front().RecaptureSerial = RecaptureSerial;
        render::RenderLocalLight InRoom{};
        InRoom.Type = render::RenderLocalLightType::Point;
        InRoom.WorldPosition = core::WorldPosition64{0.0, 2.5, -1.5};
        InRoom.Intensity = 2.0f;
        InRoom.RangeM = 10.0f;
        Scene.LocalLights.push_back(InRoom);
        render::RenderLocalLight BehindTheWall{};
        BehindTheWall.Type = render::RenderLocalLightType::Point;
        BehindTheWall.WorldPosition = core::WorldPosition64{0.0, 1.5, 4.5};
        BehindTheWall.Intensity = 200.0f;
        BehindTheWall.RangeM = 5.0f;
        BehindTheWall.CastShadows = true;
        Scene.LocalLights.push_back(BehindTheWall);
        TargetRenderer.SetRenderScene(std::move(Scene));
        for (u32 Frame = 0; Frame < 10u; ++Frame) {
            REQUIRE(TargetRenderer.RenderFrame(true));
        }
    };
    const auto ReadImage = [&TargetRenderer] {
        render::ImageRgba8 Image{};
        REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
        return Image;
    };
    const core::Vec3 AwayFromLamp = core::Axis::Forward;
    const core::Vec3 TowardLamp = -core::Axis::Forward;
    DrawRoom(TowardLamp, 0u);
    DrawRoom(AwayFromLamp, 0u);
    const render::ImageRgba8 CapturedFacingLamp = ReadImage();
    DrawRoom(AwayFromLamp, 1u);
    const render::ImageRgba8 CapturedFacingAway = ReadImage();
    const double Difference = plana::test::MeanAbsoluteDifference(CapturedFacingLamp, CapturedFacingAway);
    INFO("mean difference " << Difference * 255.0 << " of 255");
    CHECK(MeanLuminance(CapturedFacingLamp) > 1.0);
    CHECK(Difference * 255.0 < 0.05);

    TargetRenderer.Shutdown();
}

TEST_CASE("Probe resolution, texture anisotropy and cascade split change between frames", "[render][probes]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping live quality settings test");
    }
    const auto RenderFrames = [&](const render::RenderScene& Scene) {
        TargetRenderer.SetRenderScene(Scene);
        u32 Captures = 0;
        for (u32 Frame = 0; Frame < 10u; ++Frame) {
            REQUIRE(TargetRenderer.RenderFrame(true));
            Captures += TargetRenderer.GetLastFrameStats().ReflectionProbeCaptured ? 1u : 0u;
        }
        return Captures;
    };
    const auto Capture = [&]() {
        render::ImageRgba8 Image{};
        REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
        return Image.Pixels;
    };

    render::RenderScene Scene = MakeClosedRoom(true);
    Scene.Objects.front().UseBindlessChecker = true;
    RenderFrames(Scene);
    const std::vector<u8> Default = Capture();

    Scene.PostProcess.ReflectionProbeResolution = 256;
    CHECK(RenderFrames(Scene) == 1u);
    CHECK(TargetRenderer.GetLastFrameStats().ReflectionProbes == 1u);

    Scene.PostProcess.ReflectionProbeResolution = 128;
    CHECK(RenderFrames(Scene) == 1u);
    CHECK(Capture() == Default);

    Scene.PostProcess.TextureMaxAnisotropy = 1;
    RenderFrames(Scene);
    CHECK(Capture() != Default);
    Scene.PostProcess.TextureMaxAnisotropy = 8;
    RenderFrames(Scene);
    CHECK(Capture() == Default);

    const auto FirstSplit = [&]() {
        return test::ValueOf(TargetRenderer.Inspect()["csm_split_distances_m"][0].AsF32());
    };
    Scene.Environment.ShadowCascadeSplitBlend = 0.0f;
    RenderFrames(Scene);
    const f32 EvenSplit = FirstSplit();
    Scene.Environment.ShadowCascadeSplitBlend = 1.0f;
    RenderFrames(Scene);
    CHECK(FirstSplit() < EvenSplit * 0.5f);

    const rhi::ValidationStats Validation = TargetRenderer.GetDevice().GetValidationStats();
    CHECK(Validation.ErrorCount == 0u);
    CHECK(Validation.WarningCount == 0u);

    TargetRenderer.Shutdown();
}

TEST_CASE("Every reflection probe is captured while the sun keeps turning", "[render][probes]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 160;
    Config.Height = 120;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping reflection probe test");
    }
    render::RenderScene Scene = MakeClosedRoom(true);
    Scene.ReflectionProbes.push_back(MakeProbe(43u, core::Vec3{4.0f, 2.0f, 4.0f}));
    Scene.Environment.SunIntensity = 1.0f;
    for (u32 Frame = 0; Frame < 70u; ++Frame) {
        Scene.DirectionToSun = glm::normalize(core::Vec3{0.5f, 0.8f, 0.001f * static_cast<f32>(Frame)});
        TargetRenderer.SetRenderScene(Scene);
        REQUIRE(TargetRenderer.RenderFrame(false));
    }
    CHECK(TargetRenderer.GetLastFrameStats().ReflectionProbes == 2u);
    const auto RenderQuietFrame = [&] {
        REQUIRE(TargetRenderer.RenderFrame(false));
        return !TargetRenderer.GetLastFrameStats().ReflectionProbeCaptured;
    };
    bool Quiet = false;
    for (u32 Frame = 0; Frame < 70u && !Quiet; ++Frame) {
        Quiet = RenderQuietFrame();
    }
    REQUIRE(Quiet);
    CHECK(TargetRenderer.GetLastFrameStats().ReflectionProbeCaptures > 0u);
    TargetRenderer.Shutdown();
}

TEST_CASE("A captured reflection probe follows the exposure of the camera at once", "[render][probes]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 160;
    Config.Height = 120;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping reflection probe test");
    }
    // The light a scene holds is already multiplied by the camera's exposure.
    const auto RenderAt = [&](u64 ProbeId, f32 Ev100, u32 Frames) {
        render::RenderScene Scene = MakeClosedRoom(false);
        Scene.ReflectionProbes.push_back(MakeProbe(ProbeId, core::Vec3{4.0f, 2.0f, 4.0f}));
        Scene.Environment.SkyIntensity = 0.0f;
        Scene.PostProcess.CameraExposureEv100 = Ev100;
        render::RenderLocalLight Lamp{};
        Lamp.WorldPosition = core::WorldPosition64{0.0, 2.5, 0.0};
        Lamp.Intensity = 40.0f * std::exp2(-Ev100);
        Lamp.RangeM = 10.0f;
        Scene.LocalLights.push_back(Lamp);
        TargetRenderer.SetRenderScene(std::move(Scene));
        for (u32 Frame = 0; Frame < Frames; ++Frame) {
            REQUIRE(TargetRenderer.RenderFrame(true));
        }
        REQUIRE(TargetRenderer.GetLastFrameStats().ReflectionProbes == 1u);
        render::ImageRgba8 Image{};
        REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
        return MeanLuminance(Image);
    };
    const f64 BeforeChange = RenderAt(42u, 0.0f, 10u);
    const f64 AfterChange = RenderAt(42u, 3.0f, 1u);
    const f64 CapturedAtNewExposure = RenderAt(43u, 3.0f, 10u);
    INFO("captured before the change " << AfterChange << ", captured after it " << CapturedAtNewExposure);
    CHECK(BeforeChange > AfterChange);
    CHECK(CapturedAtNewExposure > 2.0);
    CHECK(std::abs(AfterChange - CapturedAtNewExposure) < CapturedAtNewExposure * 0.02);
    TargetRenderer.Shutdown();
}

TEST_CASE("A reflection probe shows the light that probe GI brings into the room", "[render][probes][gi]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::test::ScopedTemporaryDirectory Temporary{"plana_probe_gi_reflection_test"};
    platform::VirtualFileSystem Files;
    Files.Initialize(platform::VfsConfig{.CustomContentRoot = Temporary.Path.generic_string()});
    core::JobPool Jobs;
    Jobs.Initialize(2);
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Files, Jobs));
    asset::MaterialAssetData Mirror{};
    Mirror.Description.MetallicFactor = 1.0f;
    Mirror.Description.RoughnessFactor = 0.0f;
    const asset::MaterialLease MirrorLease = Assets.RegisterMemoryMaterial("engine://test/mirror", std::move(Mirror));

    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 160;
    Config.Height = 120;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    Config.Files = &Files;
    Config.Assets = &Assets;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping reflection probe test");
    }
    if (!TargetRenderer.GetDevice().GetProperties().SupportsRayQuery) {
        TargetRenderer.Shutdown();
        SKIP("The device has no ray queries, so probe GI is off");
    }

    // The lamp lights only the floor under it, so the upper walls have nothing but the light of the GI.
    render::RenderScene Scene = MakeClosedRoom(true);
    Scene.Environment.SkyIntensity = 0.0f;
    Scene.PostProcess.Gi.Enabled = true;
    for (render::RenderObject& Wall : Scene.Objects) {
        Wall.TintColor = core::Vec4{0.8f, 0.8f, 0.8f, 1.0f};
    }
    render::RenderLocalLight Lamp{};
    Lamp.Type = render::RenderLocalLightType::Spot;
    Lamp.WorldPosition = core::WorldPosition64{0.0, 2.8, 0.0};
    Lamp.Direction = core::Vec3{0.0f, -1.0f, 0.0f};
    Lamp.Right = core::Axis::Right;
    Lamp.Intensity = 40.0f;
    Lamp.RangeM = 10.0f;
    Lamp.InnerConeRadians = 0.4f;
    Lamp.OuterConeRadians = 0.6f;
    Scene.LocalLights.push_back(Lamp);
    render::RenderGiVolume Volume{};
    Volume.EntityId = 1u;
    Volume.WorldPosition = core::WorldPosition64{0.0, 1.5, 0.0};
    Volume.HalfExtentsM = core::Vec3{3.0f, 1.5f, 3.0f};
    Scene.GiVolumes.push_back(Volume);
    render::RenderObject Ball = MakeBox({0.0f, 1.5f, -1.5f}, {1.0f, 1.0f, 1.0f});
    Ball.MeshKind = render::RenderMeshKind::Sphere;
    Ball.MaterialOverridePath = core::StringId::FromText("engine://test/mirror");
    Ball.WaitForAssetLoad = true;
    Ball.TintColor = core::Vec4{1.0f, 1.0f, 1.0f, 1.0f};
    Scene.Objects.push_back(Ball);
    Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 1.5, 2.0};
    const auto CenterLuma = [&](const char* ImageName, core::Vec3 Forward, u32 Frames) {
        Scene.Camera.Forward = Forward;
        TargetRenderer.SetRenderScene(Scene);
        for (u32 Frame = 0; Frame < Frames; ++Frame) {
            REQUIRE(TargetRenderer.RenderFrame(true));
        }
        render::ImageRgba8 Image{};
        REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
        plana::test::SaveTestImage(ImageName, Image);
        return plana::test::MeanLuma(Image, 78, 58, 82, 62);
    };
    // The middle of the ball mirrors the wall behind the camera.
    const double Mirrored = CenterLuma("probe_gi_reflection", core::Axis::Forward, 80u);
    const double Wall = CenterLuma("probe_gi_reflected_wall", -core::Axis::Forward, 1u);
    INFO("wall " << Wall << ", its reflection " << Mirrored);
    CHECK(Wall > 0.1);
    CHECK(Mirrored > Wall * 0.8);
    CHECK(Mirrored < Wall * 1.2);

    CHECK(TargetRenderer.GetDevice().GetValidationStats().ErrorCount == 0u);
    TargetRenderer.Shutdown();
}
