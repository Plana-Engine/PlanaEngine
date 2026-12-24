#include <catch2/catch_test_macros.hpp>
#include <string>
#include <utility>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestTemporaryPath.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/JobSystem.h"
#include "plana/platform/FileSystem.h"
#include "plana/render/GoldenImage.h"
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

// A flat square of Side x Side vertices, 1 m wide, facing +Z.
[[nodiscard]] asset::MeshAssetData MakeSquare(u32 Side) {
    asset::MeshAssetData Mesh;
    const f32 Step = 1.0f / static_cast<f32>(Side - 1u);
    for (u32 Vertex = 0; Vertex < Side * Side; ++Vertex) {
        const u32 Column = Vertex % Side;
        const u32 Row = Vertex / Side;
        const f32 U = static_cast<f32>(Column) * Step;
        const f32 V = static_cast<f32>(Row) * Step;
        Mesh.Vertices.push_back(
            asset::PbrStaticVertex{.Position = {U - 0.5f, V - 0.5f, 0.0f}, .Normal = {0.0f, 0.0f, 1.0f}, .Uv0 = {U, V}}
        );
        if (Column + 1u < Side && Row + 1u < Side) {
            for (const u32 Offset : {0u, 1u, Side, 1u, Side + 1u, Side}) {
                Mesh.Indices.push_back(Vertex + Offset);
            }
        }
    }
    Mesh.MaterialSlotPaths = {""};
    Mesh.Header.TotalVertexCount = static_cast<u32>(Mesh.Vertices.size());
    Mesh.Header.TotalIndexCount = static_cast<u32>(Mesh.Indices.size());
    Mesh.Header.SubmeshCount = 1;
    Mesh.Header.MaterialSlotCount = 1;
    Mesh.Header.BoundingSphere = {0.0f, 0.0f, 0.0f, 0.8f};
    asset::SubmeshBinaryDescription Submesh{};
    Submesh.VertexCount = Mesh.Header.TotalVertexCount;
    Submesh.BoundingSphere = Mesh.Header.BoundingSphere;
    Submesh.Lods[0].IndexCount = Mesh.Header.TotalIndexCount;
    Mesh.Submeshes.push_back(Submesh);
    return Mesh;
}

[[nodiscard]] render::RenderObject MakeSquareObject(std::string MeshPath, core::WorldPosition64 Position) {
    render::RenderObject Object{};
    Object.CookedMeshPath = std::move(MeshPath);
    Object.WorldPosition = Position;
    return Object;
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

TEST_CASE("A mesh that outgrows the geometry buffers during play loads without a wait for the GPU", "[render]") {
    const test::ScopedConsoleSilence ConsoleSilence;
    const test::ScopedTemporaryDirectory Temporary{"plana_mesh_upload_test"};
    platform::VirtualFileSystem Files;
    Files.Initialize(platform::VfsConfig{.CustomContentRoot = Temporary.Path.generic_string()});
    core::JobSystem Jobs;
    Jobs.Initialize(2);
    asset::AssetManager Assets;
    REQUIRE(Assets.Initialize(Files, Jobs));
    const asset::MeshLease Small = Assets.RegisterMemoryMesh("engine://test/small", MakeSquare(2u));
    // More vertices than the first capacity of the vertex buffer (262144) and more indices than the index buffer's.
    const asset::MeshLease Large = Assets.RegisterMemoryMesh("engine://test/large", MakeSquare(520u));

    render::Renderer TargetRenderer;
    render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.Files = &Files;
    Config.Assets = &Assets;
    if (!TargetRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 GPU/ICD available; skipping mesh upload test");
    }
    rhi::Device& Device = TargetRenderer.GetDevice();
    const auto Capture = [&TargetRenderer]() {
        render::ImageRgba8 Image{};
        REQUIRE(TargetRenderer.RenderFrame(true));
        REQUIRE(TargetRenderer.ReadLastFrameImage(Image));
        return Image;
    };

    render::RenderScene Scene = MakeBoxField(0u, 0u);
    const render::ImageRgba8 Empty = [&] {
        TargetRenderer.SetRenderScene(Scene);
        REQUIRE(TargetRenderer.RenderFrame());
        return Capture();
    }();
    Scene.Objects = {MakeSquareObject("engine://test/small", core::WorldPosition64{0.0, 2.0, 9.0})};
    TargetRenderer.SetRenderScene(Scene);
    REQUIRE(TargetRenderer.RenderFrame());
    const render::ImageRgba8 SmallOnly = Capture();
    CHECK(test::MeanAbsoluteDifference(Empty, SmallOnly) > 0.001);

    // Behind the camera, so that the picture must stay the same.
    Scene.Objects.push_back(MakeSquareObject("engine://test/large", core::WorldPosition64{0.0, 2.0, 40.0}));
    const u64 WaitsBefore = Device.GetWaitIdleCount();
    const u32 InstancesBefore = TargetRenderer.GetLastFrameStats().InstancesSubmitted;
    TargetRenderer.SetRenderScene(Scene);
    for (u32 Frame = 0; Frame < 3u; ++Frame) {
        REQUIRE(TargetRenderer.RenderFrame());
    }
    CHECK(TargetRenderer.GetLastFrameStats().InstancesSubmitted == InstancesBefore + 1u);
    CHECK(Device.GetWaitIdleCount() == WaitsBefore);
    CHECK(test::MeanAbsoluteDifference(Capture(), SmallOnly) < 0.0001);

    // The same mesh drawn in place of the small one covers the same pixels: its upload arrived whole.
    Scene.Objects = {MakeSquareObject("engine://test/large", core::WorldPosition64{0.0, 2.0, 9.0})};
    TargetRenderer.SetRenderScene(Scene);
    REQUIRE(TargetRenderer.RenderFrame());
    CHECK(test::MeanAbsoluteDifference(Capture(), SmallOnly) < 0.002);
    CHECK(Device.GetValidationStats().ErrorCount == 0u);
}
