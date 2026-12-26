#include <array>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "TestConsoleSilence.h"
#include "TestGpu.h"
#include "TestPaths.h"
#include "TestTemporaryPath.h"
#include "TestValueOf.h"
#include "plana/cli/CliApp.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/platform/FileUtility.h"
#include "plana/render/GoldenImage.h"
#include "plana/render/RenderScene.h"
#include "plana/render/Renderer.h"
#include "plana/rhi/Device.h"
#include "plana/rhi/GraphicsSupport.h"
#include "plana/rhi/ShaderCompiler.h"
#include "plana/runtime/Runtime.h"

TEST_CASE("Format region sizes: texel formats by texel, block-compressed formats by whole 4x4 blocks", "[rhi]") {
    using plana::rhi::Format;
    using plana::rhi::GetFormatRegionBytes;
    CHECK(GetFormatRegionBytes(Format::RGBA8Unorm, 1, 1) == 4u);
    CHECK(GetFormatRegionBytes(Format::RGBA16Float, 1, 1) == 8u);
    CHECK(GetFormatRegionBytes(Format::RGB32Float, 1, 1) == 12u);
    CHECK(GetFormatRegionBytes(Format::RGBA32Float, 2, 3, 4) == 384u);
    CHECK(GetFormatRegionBytes(Format::BC7Srgb, 8, 8) == 64u);
    CHECK(GetFormatRegionBytes(Format::BC5Unorm, 5, 1) == 32u);
    CHECK(GetFormatRegionBytes(Format::BC7Unorm, 1, 1) == 16u);
    CHECK(GetFormatRegionBytes(Format::Undefined, 4, 4) == 0u);
}

TEST_CASE("FIFO presentation asks only for the frames in flight; unlocked presentation keeps a spare", "[rhi]") {
    using plana::rhi::GetSwapchainImageCount;
    CHECK(GetSwapchainImageCount(true, 2, 0, 2) == 2u);
    CHECK(GetSwapchainImageCount(true, 3, 4, 2) == 3u);
    CHECK(GetSwapchainImageCount(true, 1, 8, 2) == 2u);
    CHECK(GetSwapchainImageCount(false, 2, 0, 2) == 3u);
    CHECK(GetSwapchainImageCount(false, 2, 2, 2) == 2u);
    CHECK(GetSwapchainImageCount(false, 3, 8, 2) == 4u);
}

TEST_CASE("Compiled pipelines are kept in a file, and a damaged file is not used", "[rhi]") {
    const plana::test::ScopedTemporaryDirectory Temporary("plana_pipeline_cache");
    const std::filesystem::path File = Temporary.Path / "folder" / "pipelines.cache";
    plana::rhi::ShaderCompiler Compiler;
    REQUIRE(Compiler.Initialize(plana::rhi::ShaderCompilerConfig{}));
    const plana::rhi::CompiledShaderBlob Blob = Compiler.Compile(
        plana::rhi::ShaderCompileRequest{
            .ModuleName = "PipelineCacheTest",
            .SourceCode = R"(
                [[vk::binding(1, 0)]] RWStructuredBuffer<uint> OutBuffers[];
                [shader("compute")]
                [numthreads(1, 1, 1)]
                void ComputeMain(uint3 Id : SV_DispatchThreadID) { OutBuffers[0][Id.x] = Id.x; }
            )",
            .EntryPoint = "ComputeMain",
            .Stage = plana::rhi::ShaderStage::Compute,
        }
    );
    REQUIRE(Blob.Success);

    const auto StartAndMakePipeline = [&]() -> std::optional<plana::u64> {
        plana::rhi::Device Device;
        if (!Device.Initialize(plana::rhi::DeviceConfig{.PipelineCacheFile = File})) {
            return std::nullopt;
        }
        const plana::rhi::ShaderHandle Shader =
            Device.CreateShader(Blob.SpirvWords, plana::rhi::ShaderStage::Compute, Blob.Reflection.SpirvEntryPoint);
        const plana::rhi::PipelineHandles Pipelines =
            Device.CreatePipelines({}, std::vector{plana::rhi::ComputePipelineDescription{.ComputeShader = Shader}});
        CHECK(Pipelines.Compute[0].IsValid());
        const std::optional<plana::u64> LoadedBytes = Device.Inspect()["loaded_pipeline_cache_bytes"].AsU64();
        CHECK(Device.GetValidationStats().ErrorCount == 0u);
        return LoadedBytes;
    };

    const std::optional<plana::u64> First = StartAndMakePipeline();
    if (!First) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 ICD available on host; skipping GPU execution");
    }
    CHECK(First == 0u);
    REQUIRE(std::filesystem::exists(File));
    CHECK(StartAndMakePipeline() > 0u);

    plana::core::Result<std::vector<plana::u8>> Bytes = plana::platform::ReadFileBytes(File);
    REQUIRE(Bytes);
    Bytes->front() ^= 1u;
    REQUIRE(plana::platform::WriteFileAtomic(File, *Bytes));
    CHECK(StartAndMakePipeline() == 0u);
    CHECK(StartAndMakePipeline() > 0u);
}

TEST_CASE("A BC7 texture uploads whole 4x4 blocks for every mip, partial edge blocks included", "[rhi]") {
    plana::rhi::Device Device;
    plana::rhi::DeviceConfig Config{};
    Config.ApplicationName = "PlanaRhiBlockTextureTest";
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    if (!Device.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 ICD available on host; skipping GPU execution");
    }
    REQUIRE(Device.Initialize(Config));
    const plana::rhi::TextureHandle Texture = Device.CreateTexture(
        plana::rhi::TextureDescription{
            .Width = 6,
            .Height = 5,
            .MipLevels = 3,
            .PixelFormat = plana::rhi::Format::BC7Srgb,
            .Usage = plana::rhi::TextureUsage::Sampled | plana::rhi::TextureUsage::TransferDestination,
            .DebugName = "BlockCompressedTexture",
        }
    );
    REQUIRE(Texture.IsValid());
    const std::vector<plana::u8> Blocks(64, 0u);
    const std::array<plana::rhi::TextureUploadSlice, 3> Mips = {{
        {.MipLevel = 0, .Pixels = Blocks.data(), .SizeBytes = 64},
        {.MipLevel = 1, .Pixels = Blocks.data(), .SizeBytes = 16},
        {.MipLevel = 2, .Pixels = Blocks.data(), .SizeBytes = 16},
    }};
    CHECK(Device.UploadTextureSubresources(Texture, Mips, plana::rhi::ResourceState::ShaderRead));
    const std::array<plana::rhi::TextureUploadSlice, 1> Short = {{
        {.MipLevel = 0, .Pixels = Blocks.data(), .SizeBytes = 48},
    }};
    CHECK_FALSE(Device.UploadTextureSubresources(Texture, Short, plana::rhi::ResourceState::ShaderRead));
    Device.DestroyTexture(Texture);
    Device.WaitIdle();
}

TEST_CASE("Slang ShaderCompiler compiles SPIR-V and extracts reflection metadata", "[rhi][slang]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;

    plana::rhi::ShaderCompiler Compiler;
    REQUIRE(Compiler.Initialize(plana::rhi::ShaderCompilerConfig{}));
    REQUIRE(Compiler.Initialize(plana::rhi::ShaderCompilerConfig{}));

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
    const plana::core::Json ReflectionJson = Compiled.Reflection.ToJson();
    CHECK(ReflectionJson["stage"] == "Compute");
    CHECK(ReflectionJson["bindings"][0]["kind"] == "StorageBuffer");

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

TEST_CASE("CanRunEngine says yes only where a Device starts", "[rhi]") {
    const plana::test::ScopedConsoleSilence ConsoleSilence;
    if (!plana::rhi::CanRunEngine()) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 driver on this machine");
    }
    plana::rhi::Device Started;
    CHECK(Started.Initialize(plana::rhi::DeviceConfig{.EnableValidation = false}).has_value());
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

    if (!OffscreenRenderer.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 physical device available on host; skipping GPU visual test");
    }

    auto& RhiDevice = OffscreenRenderer.GetDevice();
    REQUIRE(RhiDevice.GetProperties().ApiVersionMajor >= 1);
    REQUIRE(RhiDevice.GetProperties().ApiVersionMinor >= 3);
    REQUIRE(RhiDevice.IsValidationEnabled());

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

    auto MakeLwcScene = [](const plana::core::DVec3& WorldShift) {
        plana::render::RenderScene Scene{};
        Scene.Environment.SunIntensity = 3.2f;
        Scene.Camera.WorldOrigin =
            plana::core::WorldPosition64{0.0 + WorldShift.x, 1.55 + WorldShift.y, 3.45 + WorldShift.z};
        Scene.Camera.Forward = glm::normalize(plana::core::Vec3{0.0f, -0.41f, -1.0f});
        Scene.Camera.AspectRatio = 320.0f / 240.0f;
        Scene.PostProcess.AntiAliasing = plana::render::AntiAliasingMode::Fxaa;

        plana::render::RenderObject Object{};
        Object.MeshKind = plana::render::RenderMeshKind::Box;
        Object.Scale = plana::core::Vec3{1.6f, 1.6f, 1.6f};
        Object.WorldPosition = plana::core::WorldPosition64{WorldShift.x, WorldShift.y, WorldShift.z};
        Object.Rotation = glm::angleAxis(0.75f, plana::core::Vec3{0.0f, 1.0f, 0.0f});
        Scene.Objects.push_back(Object);
        return Scene;
    };

    OffscreenRenderer.SetRenderScene(MakeLwcScene({0.0, 0.0, 0.0}));
    REQUIRE(OffscreenRenderer.RenderFrame(true));
    plana::render::ImageRgba8 OriginImage{};
    REQUIRE(OffscreenRenderer.ReadLastFrameImage(OriginImage));
    REQUIRE(OriginImage.IsValid());
    bool HasVariation = false;
    for (plana::usize Index = 4; Index < OriginImage.Pixels.size(); ++Index) {
        if (OriginImage.Pixels[Index] != OriginImage.Pixels[Index % 4u]) {
            HasVariation = true;
            break;
        }
    }
    REQUIRE(HasVariation);

    OffscreenRenderer.SetRenderScene(MakeLwcScene({1000000.0, -500000.0, 750000.0}));
    REQUIRE(OffscreenRenderer.RenderFrame(true));
    plana::render::ImageRgba8 FarWorldImage{};
    REQUIRE(OffscreenRenderer.ReadLastFrameImage(FarWorldImage));

    const auto LwcDiff = plana::render::CompareGoldenImage(FarWorldImage, OriginImage);
    REQUIRE(LwcDiff.MaxChannelDelta == 0);
    REQUIRE(LwcDiff.Rmse == Catch::Approx(0.0).margin(1e-12));

    const plana::core::Json RendererJson = OffscreenRenderer.Inspect();
    REQUIRE(RendererJson["initialized"] == true);

    const auto ValidationStats = RhiDevice.GetValidationStats();
    INFO("Validation Errors=" << ValidationStats.ErrorCount << " Warnings=" << ValidationStats.WarningCount);
    REQUIRE(ValidationStats.ErrorCount == 0);
    REQUIRE(ValidationStats.WarningCount == 0);

    const bool SoftwareRasterizer = RhiDevice.GetProperties().IsSoftwareRasterizer;
    OffscreenRenderer.Shutdown();

    const std::filesystem::path CliOutPng = plana::test::MakeUniqueTemporaryPath("plana_cli_capture", ".png");
    const std::string GoldenArg = (plana::test::GetGoldenDirectory() / "cli_point_shadow_320x240.png").string();
    const std::string CaptureArg = CliOutPng.string();
    const std::string GameContentArg = plana::test::GetTestGameContentDirectory().string();
    const std::string_view AntiAliasingOff =
        R"({"jsonrpc":"2.0","id":1,"method":"tuning_patch","params":{"domain":"render","patch":{"anti_aliasing":"None"}}})";
    const std::array<std::string_view, 16> CliArgs = {
        "--game-content-root",
        GameContentArg,
        "--scene",
        "game://scenes/point_shadow.scene.json",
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
        "--rpc",
        AntiAliasingOff,
    };
    const plana::i32 CliResult = plana::cli::RunCli(CliArgs);
    REQUIRE(std::filesystem::exists(CliOutPng));
    const plana::core::Result<plana::render::ImageRgba8> CliImageLoaded = plana::render::LoadPng(CliOutPng);
    REQUIRE(CliImageLoaded);
    const plana::render::ImageRgba8& CliImage = *CliImageLoaded;
    plana::test::CheckGoldenImage("cli_point_shadow_320x240.png", CliImage, SoftwareRasterizer);
    REQUIRE(CliResult == 0);
    std::error_code Ec;
    std::filesystem::remove(CliOutPng, Ec);

#if !defined(PLANA_HEADLESS_ONLY)
    for (const bool EnableVSync : {true, false}) {
        CAPTURE(EnableVSync);
        plana::runtime::Runtime WindowRuntime;
        plana::runtime::RuntimeConfig WindowConfig{};
        WindowConfig.Mode = plana::runtime::RuntimeMode::Window;
        WindowConfig.Graphics = plana::runtime::GraphicsMode::Enabled;
        WindowConfig.EnableGpuValidation = true;
        WindowConfig.EnableVSync = EnableVSync;
        WindowConfig.Window.Title = "PlanaEngine Vulkan 1.3 Window Test";
        WindowConfig.Window.Width = 640;
        WindowConfig.Window.Height = 360;
        WindowConfig.Window.Hidden = true;
        WindowConfig.WorkerThreads = 2;
        WindowConfig.MaxFrames = 5;

        REQUIRE(WindowRuntime.Initialize(WindowConfig));
        REQUIRE(WindowRuntime.IsGraphicsActive());
        REQUIRE(WindowRuntime.TryGetRenderer()->GetDevice().HasSwapchain());

        const plana::runtime::RuntimeStats WinStats = plana::test::ValueOf(WindowRuntime.Run());
        REQUIRE(WinStats.FramesExecuted == 5);

        const auto WindowValidationStats = WindowRuntime.TryGetRenderer()->GetDevice().GetValidationStats();
        INFO(
            "Window Validation Errors=" << WindowValidationStats.ErrorCount
                                        << " Warnings=" << WindowValidationStats.WarningCount
        );
        REQUIRE(WindowValidationStats.ErrorCount == 0);
        REQUIRE(WindowValidationStats.WarningCount == 0);
        WindowRuntime.Shutdown();
    }
#endif
}

TEST_CASE("RHI timeline: each submit advances it once; a cancelled frame frees what it retired", "[rhi]") {
    plana::rhi::Device Device;
    plana::rhi::DeviceConfig Config{};
    Config.ApplicationName = "PlanaRhiTimelineTest";
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    if (!Device.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 ICD available on host; skipping GPU execution");
    }
    const auto MakeBuffer = [&Device]() {
        return Device.CreateBuffer(
            plana::rhi::BufferDescription{
                .SizeBytes = 64,
                .Usage = plana::rhi::BufferUsage::Storage,
                .Memory = plana::rhi::MemoryUsage::GpuOnly,
                .DebugName = "TimelineTestBuffer",
            }
        );
    };
    const auto RecordNothing = [](plana::rhi::CommandList&) {};

    const plana::u64 Start = Device.GetSafeRetireTimelineValue();
    REQUIRE(Device.RecordBeforeFrame(RecordNothing));
    REQUIRE(Device.GetSafeRetireTimelineValue() == Start + 1u);
    REQUIRE(Device.GetCompletedTimelineValue() == Start);
    Device.WaitIdle();
    REQUIRE(Device.GetCompletedTimelineValue() == Start + 1u);

    plana::rhi::CommandList FrameCommand;
    REQUIRE(Device.BeginFrame(FrameCommand));
    const plana::rhi::BufferHandle FrameBuffer = MakeBuffer();
    REQUIRE(FrameBuffer.IsValid());
    Device.DestroyBuffer(FrameBuffer);
    // Work recorded inside a frame goes out with it, also past a wait.
    REQUIRE(Device.RecordBeforeFrame(RecordNothing));
    Device.WaitIdle();
    REQUIRE(Device.GetCompletedTimelineValue() == Start + 1u);
    REQUIRE(Device.GetPendingDeletionCount() == 1u);
    REQUIRE(Device.EndFrame(FrameCommand));
    Device.WaitIdle();
    REQUIRE(Device.GetPendingDeletionCount() == 0u);
    REQUIRE(Device.GetSafeRetireTimelineValue() == Start + 2u);

    REQUIRE(Device.BeginFrame(FrameCommand));
    const plana::rhi::BufferHandle CancelledBuffer = MakeBuffer();
    REQUIRE(CancelledBuffer.IsValid());
    Device.DestroyBuffer(CancelledBuffer);
    Device.CancelFrame();
    REQUIRE(Device.GetSafeRetireTimelineValue() == Start + 2u);
    REQUIRE(Device.CollectGarbage() == 1u);
    REQUIRE(Device.GetPendingDeletionCount() == 0u);

    REQUIRE(Device.BeginFrame(FrameCommand));
    REQUIRE(Device.EndFrame(FrameCommand));
    Device.WaitIdle();
    REQUIRE(Device.GetSafeRetireTimelineValue() == Start + 3u);
}

TEST_CASE("RHI uploads go out with the next frame without a wait, in the order they were made", "[rhi]") {
    plana::rhi::Device Device;
    plana::rhi::DeviceConfig Config{};
    Config.ApplicationName = "PlanaRhiUploadTest";
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    if (!Device.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 ICD available on host; skipping GPU execution");
    }
    constexpr plana::usize WordCount = 1024;
    constexpr plana::usize SizeBytes = WordCount * sizeof(plana::u32);
    const plana::rhi::BufferHandle Destination = Device.CreateBuffer(
        plana::rhi::BufferDescription{
            .SizeBytes = SizeBytes,
            .Usage = plana::rhi::BufferUsage::Storage | plana::rhi::BufferUsage::StagingSource,
            .Memory = plana::rhi::MemoryUsage::GpuOnly,
            .DebugName = "UploadDestination",
        }
    );
    const plana::rhi::BufferHandle Readback = Device.CreateBuffer(
        plana::rhi::BufferDescription{
            .SizeBytes = SizeBytes,
            .Usage = plana::rhi::BufferUsage::StagingDestination,
            .Memory = plana::rhi::MemoryUsage::GpuToCpu,
            .DebugName = "UploadReadback",
        }
    );
    const plana::u64 WaitsBefore = Device.GetWaitIdleCount();
    const plana::u64 Start = Device.GetSafeRetireTimelineValue();

    for (plana::u32 Frame = 0; Frame < 8u; ++Frame) {
        // The second upload covers half of the first.
        const std::vector<plana::u32> Whole(WordCount, Frame);
        const std::vector<plana::u32> Half(WordCount / 2u, Frame + 100u);
        REQUIRE(Device.UploadBufferData(Destination, Whole.data(), SizeBytes));
        REQUIRE(Device.UploadBufferData(Destination, Half.data(), SizeBytes / 2u));
        plana::rhi::CommandList Command;
        REQUIRE(Device.BeginFrame(Command));
        Command.BufferTransition(
            Destination,
            plana::rhi::ResourceState::StorageReadWrite,
            plana::rhi::ResourceState::TransferSource
        );
        Command.CopyBuffer(Destination, Readback, SizeBytes);
        REQUIRE(Device.EndFrame(Command));
    }
    REQUIRE(Device.GetWaitIdleCount() == WaitsBefore);
    REQUIRE(Device.GetSafeRetireTimelineValue() == Start + 8u);

    Device.WaitIdle();
    REQUIRE(Device.GetPendingDeletionCount() == 0u);
    std::vector<plana::u32> Output(WordCount, 0u);
    REQUIRE(Device.ReadbackBufferData(Readback, Output.data(), SizeBytes));
    REQUIRE(Output.front() == 107u);
    REQUIRE(Output[WordCount / 2u - 1u] == 107u);
    REQUIRE(Output[WordCount / 2u] == 7u);
    REQUIRE(Output.back() == 7u);

    // Loading far more than a frame's worth hands the copies to the GPU before staging memory piles up.
    const std::vector<plana::u8> Large(48ULL * 1024ULL * 1024ULL, 0u);
    const plana::rhi::BufferHandle LargeDestination = Device.CreateBuffer(
        plana::rhi::BufferDescription{
            .SizeBytes = Large.size(),
            .Usage = plana::rhi::BufferUsage::Storage,
            .Memory = plana::rhi::MemoryUsage::GpuOnly,
            .DebugName = "LargeUploadDestination",
        }
    );
    REQUIRE(Device.UploadBufferData(LargeDestination, Large.data(), Large.size()));
    REQUIRE(Device.GetPendingDeletionCount() == 1u);
    REQUIRE(Device.UploadBufferData(LargeDestination, Large.data(), Large.size()));
    REQUIRE(Device.GetPendingDeletionCount() == 0u);

    Device.DestroyBuffer(LargeDestination);
    Device.DestroyBuffer(Readback);
    Device.DestroyBuffer(Destination);
    REQUIRE(Device.GetValidationStats().ErrorCount == 0u);
    Device.Shutdown();
}

TEST_CASE("Every pass of a frame with a hundred passes gets its GPU time", "[rhi]") {
    plana::rhi::Device Device;
    plana::rhi::DeviceConfig Config{};
    Config.ApplicationName = "PlanaRhiTimestampTest";
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    if (!Device.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 ICD available on host; skipping GPU execution");
    }
    if (!Device.GetProperties().SupportsTimestampQueries) {
        SKIP("The GPU has no timestamps");
    }
    constexpr plana::usize PassCount = 100;
    // The times of a frame are read when its slot is used again.
    for (plana::u32 Frame = 0; Frame < 4; ++Frame) {
        plana::rhi::CommandList Command;
        REQUIRE(Device.BeginFrame(Command));
        for (plana::usize Pass = 0; Pass < PassCount; ++Pass) {
            Command.BeginGpuTimestampScope("Pass");
            Command.EndGpuTimestampScope();
        }
        REQUIRE(Device.EndFrame(Command));
    }
    CHECK(Device.GetLastGpuPassTimings().size() == PassCount);
    CHECK(Device.GetValidationStats().ErrorCount == 0u);
}

TEST_CASE("RHI Deferred Deletion, Bindless Free-List, Compute Dispatch, and IndirectCount", "[rhi]") {
    plana::rhi::Device Device;
    plana::rhi::DeviceConfig Config{};
    Config.ApplicationName = "PlanaRhiFeaturesTest";
    Config.EnableValidation = true;
    Config.EnableSwapchain = false;
    if (!Device.Initialize(Config)) {
        PLANA_TEST_GPU_UNAVAILABLE("No Vulkan 1.3 ICD available on host; skipping GPU execution");
    }

    const plana::rhi::SamplerHandle Sampler = Device.CreateSampler(
        plana::rhi::SamplerDescription{
            .LinearFilter = true,
            .DebugName = "TestBindlessSampler",
        }
    );
    REQUIRE(Sampler.IsValid());

    const std::array<plana::u8, 4> Pixel = {255, 128, 64, 255};
    plana::u32 FirstAllocatedSlot = plana::rhi::Device::InvalidBindlessIndex;
    for (plana::i32 Iteration = 0; Iteration < 8; ++Iteration) {
        const plana::rhi::TextureHandle Texture = Device.CreateTexture(
            plana::rhi::TextureDescription{
                .Width = 1,
                .Height = 1,
                .PixelFormat = plana::rhi::Format::RGBA8Unorm,
                .Usage = plana::rhi::TextureUsage::Sampled | plana::rhi::TextureUsage::TransferDestination,
                .DebugName = "TransientBindlessTexture",
            }
        );
        REQUIRE(Texture.IsValid());
        REQUIRE(Device.UploadTextureData(Texture, Pixel.data(), Pixel.size()));
        const plana::u32 Slot = Device.RegisterBindlessTexture(Texture, Sampler);
        REQUIRE(Slot != plana::rhi::Device::InvalidBindlessIndex);
        if (Iteration == 0) {
            FirstAllocatedSlot = Slot;
        } else {
            REQUIRE(Slot == FirstAllocatedSlot);
        }

        Device.UnregisterBindlessTexture(Slot);
        Device.UnregisterBindlessTexture(Slot);
        Device.DestroyTexture(Texture);
        Device.WaitIdle();
        Device.CollectGarbage();
        REQUIRE(Device.GetPendingDeletionCount() == 0u);
        REQUIRE(Device.GetRecycledBindlessTextureSlotCount() == 1u);
    }

    {
        const plana::rhi::TextureHandle InFlightTexture = Device.CreateTexture(
            plana::rhi::TextureDescription{
                .Width = 1,
                .Height = 1,
                .PixelFormat = plana::rhi::Format::RGBA8Unorm,
                .Usage = plana::rhi::TextureUsage::Sampled | plana::rhi::TextureUsage::TransferDestination,
                .DebugName = "InFlightDeferredTexture",
            }
        );
        REQUIRE(InFlightTexture.IsValid());
        const plana::u32 InFlightBindless = Device.RegisterBindlessTexture(InFlightTexture, Sampler);
        REQUIRE(InFlightBindless != plana::rhi::Device::InvalidBindlessIndex);

        plana::rhi::CommandList FrameCommand;
        REQUIRE(Device.BeginFrame(FrameCommand));
        Device.UnregisterBindlessTexture(InFlightBindless);
        Device.DestroyTexture(InFlightTexture);
        REQUIRE(Device.GetPendingDeletionCount() >= 2u);
        REQUIRE(Device.CollectGarbage() == 0u);
        REQUIRE(Device.EndFrame(FrameCommand));
        Device.WaitIdle();
        REQUIRE(Device.GetPendingDeletionCount() == 0u);
    }

    plana::rhi::ShaderCompiler Compiler;
    REQUIRE(Compiler.Initialize(plana::rhi::ShaderCompilerConfig{}));

    const char* ComputeSource = R"(
        struct PushData {
            uint OutBufferBindless;
            uint ElementCount;
        };
        [[vk::binding(1, 0)]] RWStructuredBuffer<uint> OutBuffers[];
        [[vk::push_constant]] ConstantBuffer<PushData> Push;

        [shader("compute")]
        [numthreads(32, 1, 1)]
        void ComputeMain(uint3 Tid : SV_DispatchThreadID) {
            if (Tid.x < Push.ElementCount) {
                OutBuffers[NonUniformResourceIndex(Push.OutBufferBindless)][Tid.x] =
                    Tid.x * 7u + 3u;
            }
        }
    )";

    const auto CsBlob = Compiler.Compile(
        plana::rhi::ShaderCompileRequest{
            .ModuleName = "InlineComputeTest",
            .SourceCode = ComputeSource,
            .EntryPoint = "ComputeMain",
            .Stage = plana::rhi::ShaderStage::Compute,
        }
    );
    INFO("Compute diagnostics: " << CsBlob.Diagnostics);
    REQUIRE(CsBlob.Success);

    const plana::rhi::ShaderHandle CsShader =
        Device.CreateShader(CsBlob.SpirvWords, plana::rhi::ShaderStage::Compute, CsBlob.Reflection.SpirvEntryPoint);
    const plana::rhi::ComputePipelineDescription InlinePipe{
        .ComputeShader = CsShader,
        .PushConstantBytes = 8,
        .DebugName = "InlineComputePipe",
    };
    {
        // Nobody finishes it, so it frees what it made.
        const plana::rhi::PipelineBuild Dropped = Device.StartPipelines({}, {&InlinePipe, 1});
    }
    const plana::rhi::PipelineHandles Pipes = Device.CreatePipelines(
        std::vector{plana::rhi::GraphicsPipelineDescription{.DebugName = "NoVertexShader"}},
        std::vector{plana::rhi::ComputePipelineDescription{.DebugName = "NoShader"}, InlinePipe}
    );
    REQUIRE(Pipes.Graphics.size() == 1u);
    CHECK_FALSE(Pipes.Graphics[0].IsValid());
    REQUIRE(Pipes.Compute.size() == 2u);
    CHECK_FALSE(Pipes.Compute[0].IsValid());
    const plana::rhi::ComputePipelineHandle ComponentPipe = Pipes.Compute[1];
    REQUIRE(ComponentPipe.IsValid());

    constexpr plana::u32 ElementCount = 64;
    const plana::rhi::BufferHandle GpuStorage = Device.CreateBuffer(
        plana::rhi::BufferDescription{
            .SizeBytes = ElementCount * sizeof(plana::u32),
            .Usage = plana::rhi::BufferUsage::Storage | plana::rhi::BufferUsage::StagingSource |
                plana::rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = plana::rhi::MemoryUsage::GpuOnly,
            .DebugName = "ComputeOutputBuffer",
        }
    );
    const plana::rhi::BufferHandle Readback = Device.CreateBuffer(
        plana::rhi::BufferDescription{
            .SizeBytes = ElementCount * sizeof(plana::u32),
            .Usage = plana::rhi::BufferUsage::StagingDestination,
            .Memory = plana::rhi::MemoryUsage::GpuToCpu,
            .DebugName = "ComputeReadbackBuffer",
        }
    );
    const plana::u32 StorageBindless = Device.RegisterBindlessStorageBuffer(GpuStorage);
    REQUIRE(StorageBindless != plana::rhi::Device::InvalidBindlessIndex);

    struct PushPayload {
        plana::u32 OutBindless = 0;
        plana::u32 Count = 0;
    } Payload{.OutBindless = StorageBindless, .Count = ElementCount};

    REQUIRE(Device.RecordBeforeFrame([&](plana::rhi::CommandList& Command) {
        Command.BufferTransition(
            GpuStorage,
            plana::rhi::ResourceState::Undefined,
            plana::rhi::ResourceState::StorageReadWrite
        );
        Command.BindComputePipeline(ComponentPipe);
        Command.PushComputeConstants(ComponentPipe, &Payload, sizeof(Payload), 0);
        Command.Dispatch(2, 1, 1);
        Command.BufferTransition(
            GpuStorage,
            plana::rhi::ResourceState::StorageReadWrite,
            plana::rhi::ResourceState::TransferSource
        );
        Command.CopyBuffer(GpuStorage, Readback, ElementCount * sizeof(plana::u32));
    }));
    Device.WaitIdle();

    std::vector<plana::u32> Output(ElementCount, 0u);
    REQUIRE(Device.ReadbackBufferData(Readback, Output.data(), Output.size() * sizeof(plana::u32)));
    for (plana::u32 Index = 0; Index < ElementCount; ++Index) {
        REQUIRE(Output[Index] == Index * 7u + 3u);
    }

    Device.UnregisterBindlessStorageBuffer(StorageBindless);
    Device.DestroyBuffer(Readback);
    Device.DestroyBuffer(GpuStorage);
    Device.DestroyComputePipeline(ComponentPipe);
    Device.DestroyShader(CsShader);
    Device.DestroySampler(Sampler);
    Compiler.Shutdown();

    const plana::rhi::ValidationStats Value = Device.GetValidationStats();
    REQUIRE(Value.ErrorCount == 0);
    REQUIRE(Value.WarningCount == 0);
    Device.Shutdown();
}
