#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestTemporaryPath.h"
#include "plana/cli/CliApp.h"
#include "plana/core/Log.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/MeshLod.h"
#include "plana/render/RenderGraph.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/rhi/ShaderCompiler.h"
#include "plana/runtime/Runtime.h"

TEST_CASE("Render Graph v1 schedules passes, culls dead passes, and synthesizes Sync2 barriers", "[render][graph]") {
    using plana::render::RenderGraph;
    using plana::rhi::ResourceState;

    RenderGraph Graph;
    const auto ColorTarget = Graph.ImportTexture(
        "SceneColor",
        plana::rhi::TextureHandle{.Index = 1, .Generation = 1},
        ResourceState::Undefined
    );
    const auto DepthTarget = Graph.ImportTexture(
        "SceneDepth",
        plana::rhi::TextureHandle{.Index = 2, .Generation = 1},
        ResourceState::Undefined
    );
    const auto PostColorTarget = Graph.ImportTexture(
        "PostColor",
        plana::rhi::TextureHandle{.Index = 4, .Generation = 1},
        ResourceState::Undefined
    );
    const auto DeadTexture = Graph.ImportTexture(
        "UnusedScratch",
        plana::rhi::TextureHandle{.Index = 3, .Generation = 1},
        ResourceState::Undefined
    );
    const auto ReadbackBuffer =
        Graph.ImportBuffer("Readback", plana::rhi::BufferHandle{.Index = 1, .Generation = 1}, ResourceState::Undefined);

    Graph.AddPass(
        "DeadUnusedPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteColor(DeadTexture, true);
        },
        [](plana::rhi::CommandList&) {}
    );

    Graph.AddPass(
        "BaseOpaquePass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteColor(ColorTarget, true);
            Builder.WriteDepth(DepthTarget, true);
        },
        [](plana::rhi::CommandList&) {}
    );

    Graph.AddPass(
        "PostProcessPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadTexture(ColorTarget, ResourceState::ShaderRead);
            Builder.ReadTexture(DepthTarget, ResourceState::DepthAttachmentRead);
            Builder.WriteColor(PostColorTarget, true);
        },
        [](plana::rhi::CommandList&) {}
    );

    Graph.AddPass(
        "FinalReadbackPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadTexture(PostColorTarget, ResourceState::TransferSource);
            Builder.WriteBuffer(ReadbackBuffer, ResourceState::TransferDestination);
            Builder.MarkSideEffect();
        },
        [](plana::rhi::CommandList&) {}
    );

    REQUIRE(Graph.Compile());
    REQUIRE(Graph.GetCulledPassCount() == 1);

    const auto Order = Graph.GetScheduledPassOrder();
    REQUIRE(Order.size() == 3);
    REQUIRE(Graph.GetPassName(Order[0]) == "BaseOpaquePass");
    REQUIRE(Graph.GetPassName(Order[1]) == "PostProcessPass");
    REQUIRE(Graph.GetPassName(Order[2]) == "FinalReadbackPass");
    REQUIRE(Graph.GetTotalBarrierCount() == 7);

    const nlohmann::json GraphJson = Graph.Inspect();
    REQUIRE(GraphJson["compiled"] == true);
    REQUIRE(GraphJson["culled_pass_count"] == 1);
    REQUIRE(GraphJson["culled_passes"][0] == "DeadUnusedPass");

    // Verify cycle rejection
    RenderGraph CyclicGraph;
    const auto TextureA = CyclicGraph.ImportTexture(
        "TextureA",
        plana::rhi::TextureHandle{.Index = 1, .Generation = 1},
        ResourceState::Undefined
    );
    const auto TextureB = CyclicGraph.ImportTexture(
        "TextureB",
        plana::rhi::TextureHandle{.Index = 2, .Generation = 1},
        ResourceState::Undefined
    );

    CyclicGraph.AddPass(
        "PassA",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadTexture(TextureB);
            Builder.WriteColor(TextureA);
            Builder.MarkSideEffect();
        },
        [](plana::rhi::CommandList&) {}
    );

    CyclicGraph.AddPass(
        "PassB",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadTexture(TextureA);
            Builder.WriteColor(TextureB);
            Builder.MarkSideEffect();
        },
        [](plana::rhi::CommandList&) {}
    );

    REQUIRE_FALSE(CyclicGraph.Compile());
}

TEST_CASE("Pixel sizes: every format has one, Undefined has none", "[rhi]") {
    using plana::rhi::Format;
    CHECK(plana::rhi::GetFormatBytesPerPixel(Format::RGBA8Unorm) == 4u);
    CHECK(plana::rhi::GetFormatBytesPerPixel(Format::RGBA16Float) == 8u);
    CHECK(plana::rhi::GetFormatBytesPerPixel(Format::RGB32Float) == 12u);
    CHECK(plana::rhi::GetFormatBytesPerPixel(Format::RGBA32Float) == 16u);
    CHECK(plana::rhi::GetFormatBytesPerPixel(Format::Undefined) == 0u);
}

TEST_CASE("Mesh LOD uses the distance to a submesh's bounds, not its centre", "[render][lod]") {
    using plana::render::MeshLodDistance;
    using plana::render::SelectMeshLod;

    // A 60 m town ground whose centre is 30 m away: the camera stands on it, so it must stay at LOD0.
    const plana::core::Vec3 GroundCenter{30.0f, -1.0f, 0.0f};
    CHECK(MeshLodDistance(GroundCenter, 60.0f) == 0.0f);
    CHECK(SelectMeshLod(MeshLodDistance(GroundCenter, 60.0f), 1.0f, 4u) == 0u);
    // Distance to the centre alone would have picked LOD2.
    CHECK(SelectMeshLod(30.0f, 1.0f, 4u) == 2u);

    // A small prop keeps the old behaviour: 0.5 m radius, 50 m away -> LOD3.
    const plana::core::Vec3 PropCenter{0.0f, 0.0f, 50.0f};
    CHECK(MeshLodDistance(PropCenter, 0.5f) == Catch::Approx(49.5f));
    CHECK(SelectMeshLod(MeshLodDistance(PropCenter, 0.5f), 1.0f, 4u) == 3u);

    // Thresholds, LodBias and LodCount clamping.
    CHECK(SelectMeshLod(12.9f, 1.0f, 4u) == 0u);
    CHECK(SelectMeshLod(13.0f, 1.0f, 4u) == 1u);
    CHECK(SelectMeshLod(26.0f, 1.0f, 4u) == 2u);
    CHECK(SelectMeshLod(26.0f, 2.0f, 4u) == 1u);
    CHECK(SelectMeshLod(100.0f, 1.0f, 2u) == 1u);
    CHECK(SelectMeshLod(100.0f, 1.0f, 1u) == 0u);
}

TEST_CASE("Slang ShaderCompiler compiles SPIR-V and extracts reflection metadata", "[rhi][slang]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::rhi::ShaderCompiler Compiler;
    REQUIRE(Compiler.Initialize());

    const char* ComputeShaderSource = R"(
        struct DispatchParams {
            float4 ScaleBias;
            uint ElementCount;
            uint BindlessSlot;
        };

        [[vk::push_constant]] ConstantBuffer<DispatchParams> Params;
        [[vk::binding(1, 0)]] RWStructuredBuffer<float4> OutBuffers[];

        [shader("compute")]
        [numthreads(16, 4, 1)]
        void ComputeMain(uint3 Tid : SV_DispatchThreadID) {
            if (Tid.x < Params.ElementCount) {
                OutBuffers[Params.BindlessSlot][Tid.x] = Params.ScaleBias * float(Tid.x);
            }
        }
    )";

    const auto Compiled = Compiler.Compile(
        plana::rhi::ShaderCompileRequest{
            .ModuleName = "UnitTestCompute",
            .SourceCode = ComputeShaderSource,
            .EntryPoint = "ComputeMain",
            .Stage = plana::rhi::ShaderStage::Compute,
        }
    );

    REQUIRE(Compiled.Success);
    REQUIRE(Compiled.SpirvWords.size() > 16);
    REQUIRE(Compiled.SpirvWords[0] == 0x07230203u);
    REQUIRE(Compiled.Reflection.SpirvEntryPoint == "ComputeMain");
    REQUIRE(Compiled.Reflection.PushConstantBytes >= 24);
    REQUIRE(Compiled.Reflection.PushConstantFields.size() == 3);
    REQUIRE(Compiled.Reflection.ThreadGroupSize == std::array<plana::u32, 3>{16, 4, 1});
    REQUIRE(!Compiled.Reflection.Bindings.empty());
    REQUIRE(Compiled.Reflection.Bindings[0].Set == 0);
    REQUIRE(Compiled.Reflection.Bindings[0].Binding == 1);
    // The JSON form names enum values by their enumerator.
    const nlohmann::json ReflectionJson = Compiled.Reflection.ToJson();
    CHECK(ReflectionJson["stage"] == "Compute");
    CHECK(ReflectionJson["bindings"][0]["kind"] == "StorageBuffer");

    // Invalid shader should fail cleanly with diagnostic text
    const auto Invalid = Compiler.Compile(
        plana::rhi::ShaderCompileRequest{
            .ModuleName = "BrokenShader",
            .SourceCode = "[shader(\"compute\")] void ComputeMain() { UndefinedSymbolXYZ(); }",
            .EntryPoint = "ComputeMain",
            .Stage = plana::rhi::ShaderStage::Compute,
        }
    );
    REQUIRE_FALSE(Invalid.Success);
    REQUIRE_FALSE(Invalid.Diagnostics.empty());

    Compiler.Shutdown();
}

TEST_CASE("GoldenImage PNG round-trip and SSIM/RMSE threshold comparison", "[render][golden]") {
    plana::render::ImageRgba8 BaseImage{};
    BaseImage.Width = 64;
    BaseImage.Height = 64;
    BaseImage.Pixels.resize(64ULL * 64ULL * 4ULL, 255);

    for (plana::u32 Py = 0; Py < BaseImage.Height; ++Py) {
        for (plana::u32 Px = 0; Px < BaseImage.Width; ++Px) {
            const plana::usize Off = (static_cast<plana::usize>(Py) * BaseImage.Width + Px) * 4ULL;
            BaseImage.Pixels[Off + 0] = static_cast<plana::u8>(Px * 4u);
            BaseImage.Pixels[Off + 1] = static_cast<plana::u8>(Py * 4u);
            BaseImage.Pixels[Off + 2] = 128u;
            BaseImage.Pixels[Off + 3] = 255u;
        }
    }

    const auto IdentityDiff = plana::render::CompareGoldenImage(BaseImage, BaseImage);
    REQUIRE(IdentityDiff.Passed);
    REQUIRE(IdentityDiff.Rmse == Catch::Approx(0.0).margin(1e-9));
    REQUIRE(IdentityDiff.Ssim == Catch::Approx(1.0).margin(1e-9));

    // Minor 1-LSB perturbation passes default hardware <-> Lavapipe tolerances
    plana::render::ImageRgba8 SlightlyJittered = BaseImage;
    for (plana::usize Index = 0; Index < SlightlyJittered.Pixels.size(); Index += 16) {
        if (SlightlyJittered.Pixels[Index] < 254) {
            SlightlyJittered.Pixels[Index] += 1;
        }
    }
    const auto MinorDiff = plana::render::CompareGoldenImage(SlightlyJittered, BaseImage);
    REQUIRE(MinorDiff.Passed);
    REQUIRE(MinorDiff.Ssim > 0.99);

    // Major visual corruption fails Golden Image check and populates heatmap
    plana::render::ImageRgba8 Corrupted = BaseImage;
    for (plana::u32 Py = 16; Py < 48; ++Py) {
        for (plana::u32 Px = 16; Px < 48; ++Px) {
            const plana::usize Off = (static_cast<plana::usize>(Py) * Corrupted.Width + Px) * 4ULL;
            Corrupted.Pixels[Off + 0] = 255u;
            Corrupted.Pixels[Off + 1] = 0u;
            Corrupted.Pixels[Off + 2] = 255u;
        }
    }
    plana::render::ImageRgba8 Heatmap{};
    const auto MajorDiff = plana::render::CompareGoldenImage(Corrupted, BaseImage, {}, &Heatmap);
    REQUIRE_FALSE(MajorDiff.Passed);
    REQUIRE(Heatmap.IsValid());

    const std::filesystem::path TemporaryPng =
        plana::test::MakeUniqueTemporaryPath("plana_golden_roundtrip_test", ".png");
    REQUIRE(plana::render::SavePng(TemporaryPng, BaseImage));

    plana::render::ImageRgba8 Loaded{};
    REQUIRE(plana::render::LoadPng(TemporaryPng, Loaded));
    const auto RoundTripDiff = plana::render::CompareGoldenImage(Loaded, BaseImage);
    REQUIRE(RoundTripDiff.MaxChannelDelta == 0);
    std::error_code Ec;
    std::filesystem::remove(TemporaryPng, Ec);
}

TEST_CASE(
    "Vulkan 1.3 Headless Renderer, Validation Layers=0, Camera-Relative LWC, and Golden Diff",
    "[rhi][render][golden]"
) {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::render::Renderer OffscreenRenderer;
    plana::render::RendererConfig Config{};
    Config.Width = 320;
    Config.Height = 240;
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    Config.EnableReadback = true;
    Config.DemoScene = plana::render::DemoSceneKind::Triangle;

    if (!OffscreenRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 physical device available on host; skipping GPU visual test");
    }

    auto& RhiDevice = OffscreenRenderer.GetDevice();
    REQUIRE(RhiDevice.GetProperties().ApiVersionMajor >= 1);
    REQUIRE(RhiDevice.GetProperties().ApiVersionMinor >= 3);
    REQUIRE(RhiDevice.IsValidationEnabled());

    // Test Buffer Device Address & Timeline Semaphore progression
    const auto BdaBuffer = RhiDevice.CreateBuffer(
        plana::rhi::BufferDescription{
            .SizeBytes = 256,
            .Usage = plana::rhi::BufferUsage::Storage | plana::rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = plana::rhi::MemoryUsage::GpuOnly,
            .DebugName = "TestBdaBuffer",
        }
    );
    REQUIRE(BdaBuffer.IsValid());
    REQUIRE(RhiDevice.GetBufferDeviceAddress(BdaBuffer) != 0ULL);
    RhiDevice.DestroyBuffer(BdaBuffer);

    // 1. Render & verify Triangle Golden Image
    REQUIRE(OffscreenRenderer.RenderFrame(true));
    plana::render::ImageRgba8 TriangleImage{};
    REQUIRE(OffscreenRenderer.CaptureOffscreenImage(TriangleImage));

    const std::filesystem::path GoldenDirectory = plana::test::GetGoldenDirectory();
    const std::filesystem::path TriangleGoldenPath = GoldenDirectory / "triangle_320x240.png";
    (void)plana::test::CaptureGoldenIfMissing(TriangleGoldenPath, TriangleImage);

    plana::render::ImageRgba8 ExpectedTriangle{};
    REQUIRE(plana::render::LoadPng(TriangleGoldenPath, ExpectedTriangle));
    const auto TriangleDiff = plana::render::CompareGoldenImage(TriangleImage, ExpectedTriangle);
    INFO("Triangle RMSE=" << TriangleDiff.Rmse << " SSIM=" << TriangleDiff.Ssim);
    REQUIRE(TriangleDiff.Passed);

    // 2. Render & verify Rotating Cube Golden Image at deterministic tick 10
    OffscreenRenderer.SetDemoScene(plana::render::DemoSceneKind::RotatingCube);
    OffscreenRenderer.SyncDemoScene(10, 10, 1.0 / 60.0);
    REQUIRE(OffscreenRenderer.RenderFrame(true));

    plana::render::ImageRgba8 CubeImage{};
    REQUIRE(OffscreenRenderer.CaptureOffscreenImage(CubeImage));

    const std::filesystem::path CubeGoldenPath = GoldenDirectory / "rotating_cube_tick10_320x240.png";
    (void)plana::test::CaptureGoldenIfMissing(CubeGoldenPath, CubeImage);

    plana::render::ImageRgba8 ExpectedCube{};
    REQUIRE(plana::render::LoadPng(CubeGoldenPath, ExpectedCube));
    const auto CubeDiff = plana::render::CompareGoldenImage(CubeImage, ExpectedCube);
    INFO("RotatingCube RMSE=" << CubeDiff.Rmse << " SSIM=" << CubeDiff.Ssim);
    REQUIRE(CubeDiff.Passed);

    // 3. Camera-Relative Large World Coordinates (WorldPosition64) bit-exact precision test
    // Render identical relative scene at origin (0, 0, 0) vs 1,000 km away (1e6, -5e5, 7.5e5).
    auto MakeLwcScene = [](const plana::core::DVec3& WorldShift) {
        plana::render::RenderScene Scene{};
        Scene.Camera.WorldOrigin =
            plana::core::WorldPosition64{0.0 + WorldShift.x, 1.55 + WorldShift.y, 3.45 + WorldShift.z};
        Scene.Camera.Forward = glm::normalize(plana::core::Vec3{0.0f, -0.41f, -1.0f});
        Scene.Camera.AspectRatio = 320.0f / 240.0f;

        plana::render::RenderObject Object{};
        Object.WorldPosition = plana::core::WorldPosition64{WorldShift.x, WorldShift.y, WorldShift.z};
        Object.Rotation = glm::angleAxis(0.75f, plana::core::Vec3{0.0f, 1.0f, 0.0f});
        Scene.Objects.push_back(Object);
        return Scene;
    };

    OffscreenRenderer.SetRenderScene(MakeLwcScene({0.0, 0.0, 0.0}));
    REQUIRE(OffscreenRenderer.RenderFrame(true));
    plana::render::ImageRgba8 OriginImage{};
    REQUIRE(OffscreenRenderer.CaptureOffscreenImage(OriginImage));

    OffscreenRenderer.SetRenderScene(MakeLwcScene({1000000.0, -500000.0, 750000.0}));
    REQUIRE(OffscreenRenderer.RenderFrame(true));
    plana::render::ImageRgba8 FarWorldImage{};
    REQUIRE(OffscreenRenderer.CaptureOffscreenImage(FarWorldImage));

    const auto LwcDiff = plana::render::CompareGoldenImage(FarWorldImage, OriginImage);
    REQUIRE(LwcDiff.MaxChannelDelta == 0);
    REQUIRE(LwcDiff.Rmse == Catch::Approx(0.0).margin(1e-12));

    // Verify Inspect() JSON completeness & 0 Validation Layer warnings/errors
    const nlohmann::json RendererJson = OffscreenRenderer.Inspect();
    REQUIRE(RendererJson["initialized"] == true);
    REQUIRE(RendererJson["lit_cube_vs_reflection"]["push_constant_bytes"] == 128);

    const auto ValidationStats = RhiDevice.GetValidationStats();
    INFO("Validation Errors=" << ValidationStats.ErrorCount << " Warnings=" << ValidationStats.WarningCount);
    REQUIRE(ValidationStats.ErrorCount == 0);
    REQUIRE(ValidationStats.WarningCount == 0);

    OffscreenRenderer.Shutdown();

    // 4. End-to-End CLI Headless Offscreen Render + Golden Image Verification
    const std::filesystem::path CliOutPng = plana::test::MakeUniqueTemporaryPath("plana_cli_m1_capture", ".png");
    const std::string GoldenArg = CubeGoldenPath.string();
    const std::string CaptureArg = CliOutPng.string();
    const std::array<std::string_view, 13> CliArgs = {
        "--headless",
        "--scene",
        "cube",
        "--frames",
        "10",
        "--width",
        "320",
        "--height",
        "240",
        "--golden",
        GoldenArg,
        "--capture",
        CaptureArg,
    };
    REQUIRE(plana::cli::RunCli(CliArgs) == 0);
    REQUIRE(std::filesystem::exists(CliOutPng));
    std::error_code Ec;
    std::filesystem::remove(CliOutPng, Ec);

#if !defined(PLANA_HEADLESS_ONLY)
    // 5. Real-time Windowed Swapchain Rendering verification (0 Validation Layer errors/warnings)
    plana::runtime::Runtime WindowRuntime;
    plana::runtime::RuntimeConfig WindowConfig{};
    WindowConfig.Mode = plana::runtime::RuntimeMode::Window;
    WindowConfig.Graphics = plana::runtime::GraphicsMode::Enabled;
    WindowConfig.EnableGpuValidation = true;
    WindowConfig.EnableVSync = false;
    WindowConfig.Window.Title = "PlanaEngine M1 Vulkan 1.3 Window Test";
    WindowConfig.Window.Width = 640;
    WindowConfig.Window.Height = 360;
    WindowConfig.Window.Hidden = true;
    WindowConfig.WorkerThreads = 2;
    WindowConfig.MaxFrames = 5;

    REQUIRE(WindowRuntime.Initialize(WindowConfig));
    REQUIRE(WindowRuntime.IsGraphicsActive());
    REQUIRE(WindowRuntime.GetRenderer()->GetDevice().HasSwapchain());

    const auto WinStats = WindowRuntime.Run();
    REQUIRE(WinStats.FramesExecuted == 5);

    const auto WindowValidationStats = WindowRuntime.GetRenderer()->GetDevice().GetValidationStats();
    INFO(
        "Window Validation Errors=" << WindowValidationStats.ErrorCount
                                    << " Warnings=" << WindowValidationStats.WarningCount
    );
    REQUIRE(WindowValidationStats.ErrorCount == 0);
    REQUIRE(WindowValidationStats.WarningCount == 0);
    WindowRuntime.Shutdown();
#endif
}
