// Per-frame GPU buffers that grow with the scene: growing them never stalls the GPU, because the old buffers and their
// bindless slots are freed only once the frames that read them finish.

#include <catch2/catch_test_macros.hpp>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"

using namespace plana;

namespace {

[[nodiscard]] render::RenderScene MakeBoxField(u32 BoxCount, u32 LineCount) {
    render::RenderScene Scene{};
    Scene.Environment.SunIntensity = 3.2f;
    Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 2.0, 12.0};
    Scene.Camera.AspectRatio = 320.0f / 240.0f;
    Scene.PostProcess.AntiAliasing = render::AntiAliasingMode::None;
    Scene.PostProcess.AutoExposureEnabled = false;
    for (u32 Index = 0; Index < BoxCount; ++Index) {
        const u32 Column = Index % 100u;
        const u32 Row = Index / 100u;
        render::RenderObject Box{};
        Box.MeshKind = render::RenderMeshKind::Box;
        Box.UseBindlessChecker = false;
        Box.WorldPosition = core::WorldPosition64{
            (static_cast<f64>(Column) * 0.02) - 1.0,
            (static_cast<f64>(Row) * 0.02) + 1.5,
            0.0,
        };
        Box.Scale = core::Vec3{0.01f};
        Scene.Objects.push_back(Box);
    }
    for (u32 Index = 0; Index < LineCount; ++Index) {
        const f32 Offset = static_cast<f32>(Index % 200u) * 0.01f;
        Scene.DebugLines.push_back(
            render::DebugLineSegment{
                .CameraRelativeStart = core::Vec3{-1.0f, Offset, -5.0f},
                .CameraRelativeEnd = core::Vec3{1.0f, Offset, -5.0f},
            }
        );
    }
    return Scene;
}

}  // namespace

TEST_CASE("Growing the per-frame instance and debug line buffers does not wait for the GPU", "[render]") {
    const test::ScopedConsoleSilence ConsoleSilence;

    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping buffer growth test");
    }
    rhi::Device& Device = TargetRenderer.GetDevice();

    TargetRenderer.SetRenderScene(MakeBoxField(10u, 10u));
    for (u32 Frame = 0; Frame < 3u; ++Frame) {
        REQUIRE(TargetRenderer.RenderFrame());
    }
    const u64 WaitsBefore = Device.GetWaitIdleCount();

    // More than the first capacity of both buffers (4096 instances, 16384 line vertices).
    TargetRenderer.SetRenderScene(MakeBoxField(5000u, 10000u));
    for (u32 Frame = 0; Frame < 3u; ++Frame) {
        REQUIRE(TargetRenderer.RenderFrame());
    }
    CHECK(TargetRenderer.GetLastFrameStats().InstancesSubmitted >= 5000u);
    CHECK(Device.GetWaitIdleCount() == WaitsBefore);
    CHECK(Device.GetValidationStats().ErrorCount == 0u);
}
