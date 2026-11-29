#include "plana/render/Renderer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <vector>

#include "plana/core/Log.h"
#include "plana/platform/Platform.h"
#include "plana/rhi/ShaderCompiler.h"

namespace plana::render {

namespace {

struct TriangleVertex {
    core::Vec3 Position{};
    core::Vec3 Color{};
};

struct CubeVertex {
    core::Vec3 Position{};
    core::Vec3 Normal{};
    core::Vec3 Color{};
    core::Vec2 Uv{};
};

// Matches `DrawPushConstants` in engine/render/shaders/Common.slang (exact 128 bytes).
struct GpuDrawPushConstants {
    core::Mat4 CameraRelativeMvp{1.0f};
    core::Vec4 NormalCol0AndLightX{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 NormalCol1AndLightY{0.0f, 1.0f, 0.0f, 1.0f};
    core::Vec4 NormalCol2AndLightZ{0.0f, 0.0f, 1.0f, 0.0f};
    u32 BindlessTextureIndex = 0;
    u32 BindlessBufferIndex = 0;
    u32 TintRgba8 = 0xFFFFFFFFu;
    u32 Flags = 0;
};
static_assert(sizeof(GpuDrawPushConstants) == 128,
              "GpuDrawPushConstants must fit within Vulkan universal 128-byte push constant limit");

u32 PackColorRgba8(const core::Vec4& Color) noexcept {
    const auto ClampByte = [](f32 Value) -> u32 {
        const f32 Clamped = std::clamp(Value, 0.0f, 1.0f);
        return static_cast<u32>(std::lround(Clamped * 255.0f));
    };
    return (ClampByte(Color.x) << 0u) | (ClampByte(Color.y) << 8u) | (ClampByte(Color.z) << 16u) |
           (ClampByte(Color.w) << 24u);
}

std::filesystem::path ResolveShaderDir(const std::string& ConfiguredDir) {
    std::error_code Ec;
    if (!ConfiguredDir.empty()) {
        const std::filesystem::path Direct(ConfiguredDir);
        if (std::filesystem::exists(Direct / "Common.slang", Ec)) {
            return Direct;
        }
    }

    const std::filesystem::path Cwd = std::filesystem::current_path(Ec);
    const std::array<std::filesystem::path, 4> Candidates = {
        Cwd / "shaders",
        Cwd / "engine" / "render" / "shaders",
#if defined(PLANA_SHADER_SOURCE_DIR)
        std::filesystem::path(PLANA_SHADER_SOURCE_DIR),
#else
        Cwd,
#endif
        Cwd.parent_path() / "shaders",
    };

    for (const auto& Dir : Candidates) {
        if (!Dir.empty() && std::filesystem::exists(Dir / "Common.slang", Ec)) {
            return Dir;
        }
    }
    return {};
}

void BuildUnitCubeGeometry(std::vector<CubeVertex>& OutVertices, std::vector<u32>& OutIndices) {
    OutVertices.clear();
    OutIndices.clear();
    OutVertices.reserve(24);
    OutIndices.reserve(36);

    auto AppendFace = [&](const core::Vec3& Normal, const core::Vec3& Color, const core::Vec3& P0,
                          const core::Vec3& P1, const core::Vec3& P2, const core::Vec3& P3) {
        const auto Base = static_cast<u32>(OutVertices.size());
        OutVertices.push_back(
            {.Position = P0, .Normal = Normal, .Color = Color, .Uv = {0.0f, 0.0f}});
        OutVertices.push_back(
            {.Position = P1, .Normal = Normal, .Color = Color, .Uv = {1.0f, 0.0f}});
        OutVertices.push_back(
            {.Position = P2, .Normal = Normal, .Color = Color, .Uv = {1.0f, 1.0f}});
        OutVertices.push_back(
            {.Position = P3, .Normal = Normal, .Color = Color, .Uv = {0.0f, 1.0f}});
        // CCW outward winding in right-handed space (+Y up)
        OutIndices.insert(OutIndices.end(),
                          {Base + 0, Base + 1, Base + 2, Base + 0, Base + 2, Base + 3});
    };

    // +Z Front (Coral Red)
    AppendFace({0.0f, 0.0f, 1.0f}, {0.95f, 0.35f, 0.32f}, {-0.8f, -0.8f, 0.8f}, {0.8f, -0.8f, 0.8f},
               {0.8f, 0.8f, 0.8f}, {-0.8f, 0.8f, 0.8f});
    // -Z Back (Teal Cyan)
    AppendFace({0.0f, 0.0f, -1.0f}, {0.22f, 0.78f, 0.85f}, {0.8f, -0.8f, -0.8f},
               {-0.8f, -0.8f, -0.8f}, {-0.8f, 0.8f, -0.8f}, {0.8f, 0.8f, -0.8f});
    // +X Right (Emerald Green)
    AppendFace({1.0f, 0.0f, 0.0f}, {0.30f, 0.86f, 0.48f}, {0.8f, -0.8f, 0.8f}, {0.8f, -0.8f, -0.8f},
               {0.8f, 0.8f, -0.8f}, {0.8f, 0.8f, 0.8f});
    // -X Left (Amber Gold)
    AppendFace({-1.0f, 0.0f, 0.0f}, {0.96f, 0.76f, 0.25f}, {-0.8f, -0.8f, -0.8f},
               {-0.8f, -0.8f, 0.8f}, {-0.8f, 0.8f, 0.8f}, {-0.8f, 0.8f, -0.8f});
    // +Y Top (Sky Blue)
    AppendFace({0.0f, 1.0f, 0.0f}, {0.36f, 0.58f, 0.98f}, {-0.8f, 0.8f, 0.8f}, {0.8f, 0.8f, 0.8f},
               {0.8f, 0.8f, -0.8f}, {-0.8f, 0.8f, -0.8f});
    // -Y Bottom (Violet)
    AppendFace({0.0f, -1.0f, 0.0f}, {0.72f, 0.38f, 0.92f}, {-0.8f, -0.8f, -0.8f},
               {0.8f, -0.8f, -0.8f}, {0.8f, -0.8f, 0.8f}, {-0.8f, -0.8f, 0.8f});
}

}  // namespace

struct Renderer::ImplState {
    RendererConfig Config{};
    rhi::Device RhiDevice;
    rhi::ShaderCompiler Compiler;
    RenderGraph Graph;

    u32 TargetWidth = 0;
    u32 TargetHeight = 0;
    rhi::TextureHandle SceneColor{};
    rhi::TextureHandle SceneDepth{};
    rhi::BufferHandle ReadbackBuffer{};

    rhi::BufferHandle TriangleVertexBuffer{};
    rhi::ShaderHandle TriangleVs{};
    rhi::ShaderHandle TriangleFs{};
    rhi::GraphicsPipelineHandle TrianglePipeline{};

    rhi::BufferHandle CubeVertexBuffer{};
    rhi::BufferHandle CubeIndexBuffer{};
    u32 CubeIndexCount = 0;
    rhi::ShaderHandle CubeVs{};
    rhi::ShaderHandle CubeFs{};
    rhi::GraphicsPipelineHandle CubePipeline{};
    rhi::ShaderReflection CubeVsReflection{};
    rhi::ShaderReflection CubeFsReflection{};

    rhi::TextureHandle CheckerTexture{};
    rhi::SamplerHandle LinearSampler{};
    rhi::BufferHandle PaletteStorageBuffer{};
    u32 CheckerBindlessIndex = rhi::Device::InvalidBindlessIndex;
    u32 PaletteBindlessIndex = rhi::Device::InvalidBindlessIndex;

    RenderScene ActiveScene{};
    u64 RenderedFrames = 0;
    bool LastFrameCaptured = false;
    bool Initialized = false;

    bool RecreateRenderTargets(u32 NewWidth, u32 NewHeight) {
        if (NewWidth == 0 || NewHeight == 0) {
            return false;
        }
        if (SceneColor.IsValid() && TargetWidth == NewWidth && TargetHeight == NewHeight) {
            return true;
        }

        RhiDevice.WaitIdle();
        if (SceneColor.IsValid()) {
            RhiDevice.DestroyTexture(SceneColor);
        }
        if (SceneDepth.IsValid()) {
            RhiDevice.DestroyTexture(SceneDepth);
        }
        if (ReadbackBuffer.IsValid()) {
            RhiDevice.DestroyBuffer(ReadbackBuffer);
        }

        SceneColor = RhiDevice.CreateTexture(rhi::TextureDesc{
            .Width = NewWidth,
            .Height = NewHeight,
            .PixelFormat = rhi::Format::RGBA8Unorm,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::TransferSrc |
                     rhi::TextureUsage::Sampled,
            .DebugName = "SceneColorTarget",
        });
        SceneDepth = RhiDevice.CreateTexture(rhi::TextureDesc{
            .Width = NewWidth,
            .Height = NewHeight,
            .PixelFormat = rhi::Format::D32Float,
            .Usage = rhi::TextureUsage::DepthStencilAttachment,
            .DebugName = "SceneDepthTarget",
        });

        const u64 ReadbackBytes = static_cast<u64>(NewWidth) * static_cast<u64>(NewHeight) * 4ULL;
        ReadbackBuffer = RhiDevice.CreateBuffer(rhi::BufferDesc{
            .SizeBytes = ReadbackBytes,
            .Usage = rhi::BufferUsage::StagingDst,
            .Memory = rhi::MemoryUsage::GpuToCpu,
            .DebugName = "SceneReadbackBuffer",
        });

        TargetWidth = NewWidth;
        TargetHeight = NewHeight;
        return SceneColor.IsValid() && SceneDepth.IsValid() && ReadbackBuffer.IsValid();
    }
};

Renderer::Renderer() : Impl(std::make_unique<ImplState>()) {}

Renderer::~Renderer() {
    try {
        Shutdown();
    } catch (...) {
        std::fputs("[ERROR][Renderer] Exception during destructor Shutdown\n", stderr);
    }
}

bool Renderer::Initialize(const RendererConfig& Config) {
    if (Impl->Initialized) {
        return true;
    }

    Impl->Config = Config;
    Impl->RenderedFrames = 0;
    Impl->LastFrameCaptured = false;

    rhi::DeviceConfig DevCfg{};
    DevCfg.ApplicationName = "PlanaEngine";
    DevCfg.EnableValidation = Config.EnableValidation;
    DevCfg.EnableSwapchain = Config.EnableSwapchain;
    DevCfg.EnableVSync = Config.EnableVSync;
    DevCfg.TargetPlatform = Config.TargetPlatform;

    if (!Impl->RhiDevice.Initialize(DevCfg)) {
        return false;
    }

    if (!Impl->Compiler.Initialize()) {
        Impl->RhiDevice.Shutdown();
        return false;
    }

    const u32 InitWidth = (Config.EnableSwapchain && Impl->RhiDevice.GetSwapchainWidth() > 0)
                              ? Impl->RhiDevice.GetSwapchainWidth()
                              : std::max<u32>(1u, Config.Width);
    const u32 InitHeight = (Config.EnableSwapchain && Impl->RhiDevice.GetSwapchainHeight() > 0)
                               ? Impl->RhiDevice.GetSwapchainHeight()
                               : std::max<u32>(1u, Config.Height);

    if (!Impl->RecreateRenderTargets(InitWidth, InitHeight)) {
        Shutdown();
        return false;
    }

    const std::filesystem::path ShaderDir = ResolveShaderDir(Config.ShaderSearchDir);
    if (ShaderDir.empty()) {
        PLANA_LOG_ERROR("Renderer", "Could not locate Slang shader directory (Common.slang)");
        Shutdown();
        return false;
    }

    const std::vector<std::string> SearchPaths = {ShaderDir.string()};

    // 1. Compile Triangle.slang
    const auto TriVsBlob = Impl->Compiler.Compile(rhi::ShaderCompileRequest{
        .ModuleName = "Triangle",
        .SourcePath = (ShaderDir / "Triangle.slang").string(),
        .EntryPoint = "VertexMain",
        .Stage = rhi::ShaderStage::Vertex,
        .SearchPaths = SearchPaths,
    });
    const auto TriFsBlob = Impl->Compiler.Compile(rhi::ShaderCompileRequest{
        .ModuleName = "Triangle",
        .SourcePath = (ShaderDir / "Triangle.slang").string(),
        .EntryPoint = "FragmentMain",
        .Stage = rhi::ShaderStage::Fragment,
        .SearchPaths = SearchPaths,
    });
    if (!TriVsBlob.Success || !TriFsBlob.Success) {
        Shutdown();
        return false;
    }

    Impl->TriangleVs =
        Impl->RhiDevice.CreateShader(TriVsBlob.SpirvWords, rhi::ShaderStage::Vertex,
                                     TriVsBlob.Reflection.SpirvEntryPoint, "TriangleVS");
    Impl->TriangleFs =
        Impl->RhiDevice.CreateShader(TriFsBlob.SpirvWords, rhi::ShaderStage::Fragment,
                                     TriFsBlob.Reflection.SpirvEntryPoint, "TriangleFS");

    Impl->TrianglePipeline = Impl->RhiDevice.CreateGraphicsPipeline(rhi::GraphicsPipelineDesc{
        .VertexShader = Impl->TriangleVs,
        .FragmentShader = Impl->TriangleFs,
        .VertexAttributes =
            {
                {.Location = 0, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 0},
                {.Location = 1,
                 .AttributeFormat = rhi::Format::RGB32Float,
                 .OffsetBytes = sizeof(core::Vec3)},
            },
        .VertexStrideBytes = sizeof(TriangleVertex),
        .ColorAttachmentFormats = {rhi::Format::RGBA8Unorm},
        .DepthAttachmentFormat = rhi::Format::D32Float,
        .DepthTestEnable = false,
        .DepthWriteEnable = false,
        .Cull = rhi::CullMode::None,
        .PushConstantBytes = 0,
        .DebugName = "TrianglePipeline",
    });

    // 2. Compile LitCube.slang & capture Slang reflection metadata
    const auto CubeVsBlob = Impl->Compiler.Compile(rhi::ShaderCompileRequest{
        .ModuleName = "LitCube",
        .SourcePath = (ShaderDir / "LitCube.slang").string(),
        .EntryPoint = "VertexMain",
        .Stage = rhi::ShaderStage::Vertex,
        .SearchPaths = SearchPaths,
    });
    const auto CubeFsBlob = Impl->Compiler.Compile(rhi::ShaderCompileRequest{
        .ModuleName = "LitCube",
        .SourcePath = (ShaderDir / "LitCube.slang").string(),
        .EntryPoint = "FragmentMain",
        .Stage = rhi::ShaderStage::Fragment,
        .SearchPaths = SearchPaths,
    });
    if (!CubeVsBlob.Success || !CubeFsBlob.Success) {
        Shutdown();
        return false;
    }

    Impl->CubeVsReflection = CubeVsBlob.Reflection;
    Impl->CubeFsReflection = CubeFsBlob.Reflection;

    Impl->CubeVs = Impl->RhiDevice.CreateShader(CubeVsBlob.SpirvWords, rhi::ShaderStage::Vertex,
                                                CubeVsBlob.Reflection.SpirvEntryPoint, "LitCubeVS");
    Impl->CubeFs = Impl->RhiDevice.CreateShader(CubeFsBlob.SpirvWords, rhi::ShaderStage::Fragment,
                                                CubeFsBlob.Reflection.SpirvEntryPoint, "LitCubeFS");

    const u32 ReflectedPushSize = std::max<u32>({static_cast<u32>(sizeof(GpuDrawPushConstants)),
                                                 CubeVsBlob.Reflection.PushConstantBytes,
                                                 CubeFsBlob.Reflection.PushConstantBytes});

    Impl->CubePipeline = Impl->RhiDevice.CreateGraphicsPipeline(rhi::GraphicsPipelineDesc{
        .VertexShader = Impl->CubeVs,
        .FragmentShader = Impl->CubeFs,
        .VertexAttributes =
            {
                {.Location = 0, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 0},
                {.Location = 1, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 12},
                {.Location = 2, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 24},
                {.Location = 3, .AttributeFormat = rhi::Format::RG32Float, .OffsetBytes = 36},
            },
        .VertexStrideBytes = sizeof(CubeVertex),
        .ColorAttachmentFormats = {rhi::Format::RGBA8Unorm},
        .DepthAttachmentFormat = rhi::Format::D32Float,
        .DepthTestEnable = true,
        .DepthWriteEnable = true,
        .DepthCompare = rhi::CompareOp::LessOrEqual,
        .Cull = rhi::CullMode::Back,
        .PushConstantBytes = ReflectedPushSize,
        .DebugName = "LitCubePipeline",
    });

    if (!Impl->TrianglePipeline.IsValid() || !Impl->CubePipeline.IsValid()) {
        Shutdown();
        return false;
    }

    // 3. Upload static Triangle & Cube meshes (with ShaderDeviceAddress enabled).
    const std::array<TriangleVertex, 3> TriVerts = {{
        {.Position = {-0.62f, -0.55f, 0.0f}, .Color = {0.98f, 0.25f, 0.32f}},
        {.Position = {0.62f, -0.55f, 0.0f}, .Color = {0.22f, 0.92f, 0.48f}},
        {.Position = {0.00f, 0.62f, 0.0f}, .Color = {0.28f, 0.52f, 0.98f}},
    }};
    Impl->TriangleVertexBuffer = Impl->RhiDevice.CreateBuffer(rhi::BufferDesc{
        .SizeBytes = sizeof(TriVerts),
        .Usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::ShaderDeviceAddress,
        .Memory = rhi::MemoryUsage::GpuOnly,
        .DebugName = "TriangleVertexBuffer",
    });
    if (!Impl->RhiDevice.UploadBufferData(Impl->TriangleVertexBuffer, TriVerts.data(),
                                          sizeof(TriVerts))) {
        Shutdown();
        return false;
    }

    std::vector<CubeVertex> CubeVerts;
    std::vector<u32> CubeIndices;
    BuildUnitCubeGeometry(CubeVerts, CubeIndices);
    Impl->CubeIndexCount = static_cast<u32>(CubeIndices.size());

    Impl->CubeVertexBuffer = Impl->RhiDevice.CreateBuffer(rhi::BufferDesc{
        .SizeBytes = CubeVerts.size() * sizeof(CubeVertex),
        .Usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::ShaderDeviceAddress,
        .Memory = rhi::MemoryUsage::GpuOnly,
        .DebugName = "CubeVertexBuffer",
    });
    Impl->CubeIndexBuffer = Impl->RhiDevice.CreateBuffer(rhi::BufferDesc{
        .SizeBytes = CubeIndices.size() * sizeof(u32),
        .Usage = rhi::BufferUsage::Index | rhi::BufferUsage::ShaderDeviceAddress,
        .Memory = rhi::MemoryUsage::GpuOnly,
        .DebugName = "CubeIndexBuffer",
    });

    if (!Impl->RhiDevice.UploadBufferData(Impl->CubeVertexBuffer, CubeVerts.data(),
                                          CubeVerts.size() * sizeof(CubeVertex)) ||
        !Impl->RhiDevice.UploadBufferData(Impl->CubeIndexBuffer, CubeIndices.data(),
                                          CubeIndices.size() * sizeof(u32))) {
        Shutdown();
        return false;
    }

    // 4. Create Bindless checkerboard texture + storage palette buffer.
    constexpr u32 TexDim = 64;
    std::vector<u8> CheckerPixels(static_cast<usize>(TexDim) * TexDim * 4ULL, 255u);
    for (u32 Py = 0; Py < TexDim; ++Py) {
        for (u32 Px = 0; Px < TexDim; ++Px) {
            const bool Bright = (((Px / 8u) + (Py / 8u)) % 2u) == 0u;
            const u8 Val = Bright ? 255u : 196u;
            const usize Base = (static_cast<usize>(Py) * TexDim + Px) * 4ULL;
            CheckerPixels[Base + 0] = Val;
            CheckerPixels[Base + 1] = Val;
            CheckerPixels[Base + 2] = Val;
            CheckerPixels[Base + 3] = 255u;
        }
    }

    Impl->CheckerTexture = Impl->RhiDevice.CreateTexture(rhi::TextureDesc{
        .Width = TexDim,
        .Height = TexDim,
        .PixelFormat = rhi::Format::RGBA8Unorm,
        .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst,
        .DebugName = "BindlessCheckerTexture",
    });
    if (!Impl->RhiDevice.UploadTextureData(Impl->CheckerTexture, CheckerPixels.data(),
                                           CheckerPixels.size(), rhi::ResourceState::ShaderRead)) {
        Shutdown();
        return false;
    }

    Impl->LinearSampler = Impl->RhiDevice.CreateSampler(rhi::SamplerDesc{
        .LinearFilter = false,
        .AddressClamp = false,
        .DebugName = "NearestRepeatSampler",
    });
    Impl->CheckerBindlessIndex =
        Impl->RhiDevice.RegisterBindlessTexture(Impl->CheckerTexture, Impl->LinearSampler);

    const std::array<core::Vec4, 4> Palette = {{
        {1.0f, 1.0f, 1.0f, 1.0f},
        {0.95f, 0.95f, 1.0f, 1.0f},
        {1.0f, 0.95f, 0.90f, 1.0f},
        {0.90f, 1.0f, 0.95f, 1.0f},
    }};
    Impl->PaletteStorageBuffer = Impl->RhiDevice.CreateBuffer(rhi::BufferDesc{
        .SizeBytes = sizeof(Palette),
        .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
        .Memory = rhi::MemoryUsage::GpuOnly,
        .DebugName = "BindlessPaletteBuffer",
    });
    if (!Impl->RhiDevice.UploadBufferData(Impl->PaletteStorageBuffer, Palette.data(),
                                          sizeof(Palette))) {
        Shutdown();
        return false;
    }
    Impl->PaletteBindlessIndex =
        Impl->RhiDevice.RegisterBindlessStorageBuffer(Impl->PaletteStorageBuffer);

    SyncDemoScene(0, 0, 1.0 / 60.0);
    Impl->Initialized = true;
    PLANA_LOG_INFO("Renderer", "Initialized Renderer ({}x{}, swapchain={}, scene={})",
                   Impl->TargetWidth, Impl->TargetHeight, Config.EnableSwapchain,
                   Config.DemoScene == DemoSceneKind::Triangle ? "Triangle" : "RotatingCube");
    return true;
}

void Renderer::Shutdown() {
    if (!Impl) {
        return;
    }
    Impl->RhiDevice.WaitIdle();
    Impl->Graph.Reset();
    Impl->Compiler.Shutdown();
    Impl->RhiDevice.Shutdown();
    Impl->SceneColor = {};
    Impl->SceneDepth = {};
    Impl->ReadbackBuffer = {};
    Impl->TriangleVertexBuffer = {};
    Impl->TriangleVs = {};
    Impl->TriangleFs = {};
    Impl->TrianglePipeline = {};
    Impl->CubeVertexBuffer = {};
    Impl->CubeIndexBuffer = {};
    Impl->CubeVs = {};
    Impl->CubeFs = {};
    Impl->CubePipeline = {};
    Impl->CheckerTexture = {};
    Impl->LinearSampler = {};
    Impl->PaletteStorageBuffer = {};
    Impl->Initialized = false;
}

bool Renderer::IsInitialized() const noexcept {
    return Impl && Impl->Initialized;
}

void Renderer::SetDemoScene(DemoSceneKind Kind) noexcept {
    Impl->Config.DemoScene = Kind;
}

DemoSceneKind Renderer::GetDemoScene() const noexcept {
    return Impl->Config.DemoScene;
}

void Renderer::SyncDemoScene(u64 FrameIndex, u64 SimTick, f64 FixedDeltaSeconds) {
    if (Impl->Config.DemoScene == DemoSceneKind::CustomScene) {
        Impl->ActiveScene.FrameIndex = FrameIndex;
        Impl->ActiveScene.SimTick = SimTick;
        return;
    }

    RenderScene Scene{};
    Scene.FrameIndex = FrameIndex;
    Scene.SimTick = SimTick;
    Scene.Camera.WorldOrigin = core::WorldPos64{0.0, 1.55, 3.45};
    Scene.Camera.Forward = glm::normalize(core::Vec3{0.0f, -0.41f, -1.0f});
    Scene.Camera.Up = core::Vec3{0.0f, 1.0f, 0.0f};
    Scene.Camera.FovYRadians = glm::radians(50.0f);
    Scene.Camera.AspectRatio =
        (Impl->TargetHeight > 0)
            ? (static_cast<f32>(Impl->TargetWidth) / static_cast<f32>(Impl->TargetHeight))
            : (16.0f / 9.0f);

    const f32 TimeSec = static_cast<f32>(static_cast<f64>(SimTick) * FixedDeltaSeconds);
    const f32 YawAngle = 0.62f + TimeSec * 1.15f;
    const f32 PitchAngle = 0.34f + 0.18f * std::sin(TimeSec * 0.9f);

    RenderObject CubeObj{};
    CubeObj.WorldPosition = core::WorldPos64{0.0, 0.0, 0.0};
    CubeObj.Rotation = glm::angleAxis(YawAngle, core::Vec3{0.0f, 1.0f, 0.0f}) *
                       glm::angleAxis(PitchAngle, core::Vec3{1.0f, 0.0f, 0.0f});
    CubeObj.Scale = core::Vec3{1.0f, 1.0f, 1.0f};
    CubeObj.TintColor = core::Vec4{1.0f, 1.0f, 1.0f, 1.0f};
    CubeObj.UseBindlessChecker = true;
    Scene.Objects.push_back(CubeObj);

    Impl->ActiveScene = std::move(Scene);
}

void Renderer::SetRenderScene(RenderScene Scene) {
    Impl->Config.DemoScene = DemoSceneKind::CustomScene;
    Impl->ActiveScene = std::move(Scene);
}

bool Renderer::RenderFrame(bool CaptureFrame) {
    if (!IsInitialized()) {
        return false;
    }

    const bool DoCapture = CaptureFrame || Impl->Config.EnableReadback;

    rhi::CommandList Cmd;
    if (!Impl->RhiDevice.BeginFrame(Cmd)) {
        // Minimized window or transient swapchain recreate; not a fatal error in windowed mode.
        return Impl->Config.EnableSwapchain;
    }

    if (Impl->RhiDevice.HasSwapchain()) {
        const u32 SwapW = Impl->RhiDevice.GetSwapchainWidth();
        const u32 SwapH = Impl->RhiDevice.GetSwapchainHeight();
        if (SwapW > 0 && SwapH > 0 && (SwapW != Impl->TargetWidth || SwapH != Impl->TargetHeight)) {
            Impl->RecreateRenderTargets(SwapW, SwapH);
            Impl->ActiveScene.Camera.AspectRatio =
                static_cast<f32>(SwapW) / static_cast<f32>(SwapH);
        }
    }

    Impl->Graph.Reset();
    const RgTextureHandle RgColor =
        Impl->Graph.ImportTexture("SceneColor", Impl->SceneColor, rhi::ResourceState::Undefined);
    const RgTextureHandle RgDepth =
        Impl->Graph.ImportTexture("SceneDepth", Impl->SceneDepth, rhi::ResourceState::Undefined);
    const RgTextureHandle RgChecker = Impl->Graph.ImportTexture(
        "BindlessChecker", Impl->CheckerTexture, rhi::ResourceState::ShaderRead);
    const RgBufferHandle RgPalette = Impl->Graph.ImportBuffer(
        "BindlessPalette", Impl->PaletteStorageBuffer, rhi::ResourceState::ShaderRead);
    const RgBufferHandle RgReadback = Impl->Graph.ImportBuffer(
        "ReadbackStaging", Impl->ReadbackBuffer, rhi::ResourceState::Undefined);

    const DemoSceneKind Mode = Impl->Config.DemoScene;
    const u32 RenderW = Impl->TargetWidth;
    const u32 RenderH = Impl->TargetHeight;

    Impl->Graph.AddPass(
        "OpaqueGeometryPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteColor(RgColor, true, core::Vec4{0.05f, 0.07f, 0.11f, 1.0f});
            Builder.WriteDepth(RgDepth, true, 1.0f);
            if (Mode != DemoSceneKind::Triangle) {
                Builder.ReadTexture(RgChecker, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgPalette, rhi::ResourceState::ShaderRead);
            }
            if (!DoCapture && !Impl->RhiDevice.HasSwapchain()) {
                Builder.MarkSideEffect();
            }
        },
        [this, Mode, RenderW, RenderH](rhi::CommandList& PassCmd) {
            PassCmd.SetViewportAndScissor(RenderW, RenderH, true);

            if (Mode == DemoSceneKind::Triangle) {
                PassCmd.BindGraphicsPipeline(Impl->TrianglePipeline);
                PassCmd.BindVertexBuffer(Impl->TriangleVertexBuffer);
                PassCmd.Draw(3, 1, 0, 0);
                return;
            }

            PassCmd.BindGraphicsPipeline(Impl->CubePipeline);
            PassCmd.BindVertexBuffer(Impl->CubeVertexBuffer);
            PassCmd.BindIndexBufferU32(Impl->CubeIndexBuffer);

            const CameraData& Cam = Impl->ActiveScene.Camera;
            const core::Mat4 ViewProj = Cam.ComputeCameraRelativeViewProj();
            const core::Vec3 LightDir = glm::normalize(Impl->ActiveScene.SunDirection);

            for (const RenderObject& Obj : Impl->ActiveScene.Objects) {
                const core::Mat4 CameraRelModel =
                    Obj.BuildCameraRelativeModelMatrix(Cam.WorldOrigin);
                const core::Mat3 NormalMat = Obj.BuildNormalMatrix();

                GpuDrawPushConstants Push{};
                Push.CameraRelativeMvp = ViewProj * CameraRelModel;
                Push.NormalCol0AndLightX =
                    core::Vec4{NormalMat[0].x, NormalMat[0].y, NormalMat[0].z, LightDir.x};
                Push.NormalCol1AndLightY =
                    core::Vec4{NormalMat[1].x, NormalMat[1].y, NormalMat[1].z, LightDir.y};
                Push.NormalCol2AndLightZ =
                    core::Vec4{NormalMat[2].x, NormalMat[2].y, NormalMat[2].z, LightDir.z};
                Push.BindlessTextureIndex = Impl->CheckerBindlessIndex;
                Push.BindlessBufferIndex = Impl->PaletteBindlessIndex;
                Push.TintRgba8 = PackColorRgba8(Obj.TintColor);
                Push.Flags = Obj.UseBindlessChecker ? 3u : 0u;

                PassCmd.PushConstants(Impl->CubePipeline, &Push, sizeof(Push), 0);
                PassCmd.DrawIndexed(Impl->CubeIndexCount, 1, 0, 0, 0);
            }
        });

    if (DoCapture) {
        Impl->Graph.AddPass(
            "OffscreenReadbackPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(RgColor, rhi::ResourceState::TransferSrc);
                Builder.WriteBuffer(RgReadback, rhi::ResourceState::TransferDst);
                Builder.MarkSideEffect();
            },
            [this](rhi::CommandList& PassCmd) {
                PassCmd.CopyTextureToBuffer(Impl->SceneColor, Impl->ReadbackBuffer);
            });
    }

    if (Impl->RhiDevice.HasSwapchain()) {
        Impl->Graph.AddPass(
            "SwapchainPresentBlitPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(RgColor, rhi::ResourceState::TransferSrc);
                Builder.MarkSideEffect();
            },
            [this](rhi::CommandList& PassCmd) { PassCmd.BlitToSwapchain(Impl->SceneColor); });
    }

    if (!Impl->Graph.Compile()) {
        return false;
    }

    Impl->Graph.Execute(Cmd, Impl->RhiDevice);

    if (!Impl->RhiDevice.EndFrame(Cmd)) {
        return false;
    }

    if (DoCapture) {
        Impl->RhiDevice.WaitIdle();
        Impl->LastFrameCaptured = true;
    } else {
        Impl->LastFrameCaptured = false;
    }

    ++Impl->RenderedFrames;
    return true;
}

bool Renderer::CaptureOffscreenImage(ImageRgba8& OutImage) {
    OutImage = ImageRgba8{};
    if (!IsInitialized()) {
        return false;
    }

    if (!Impl->LastFrameCaptured) {
        if (!RenderFrame(true)) {
            return false;
        }
    }

    const usize ByteCount =
        static_cast<usize>(Impl->TargetWidth) * static_cast<usize>(Impl->TargetHeight) * 4ULL;
    OutImage.Width = Impl->TargetWidth;
    OutImage.Height = Impl->TargetHeight;
    OutImage.Pixels.resize(ByteCount);

    if (!Impl->RhiDevice.ReadbackBufferData(Impl->ReadbackBuffer, OutImage.Pixels.data(),
                                            ByteCount)) {
        OutImage = ImageRgba8{};
        return false;
    }
    return OutImage.IsValid();
}

rhi::Device& Renderer::GetDevice() noexcept {
    return Impl->RhiDevice;
}

const rhi::Device& Renderer::GetDevice() const noexcept {
    return Impl->RhiDevice;
}

const RenderGraph& Renderer::GetLastRenderGraph() const noexcept {
    return Impl->Graph;
}

nlohmann::json Renderer::Inspect() const {
    return nlohmann::json{
        {"subsystem", "plana::render::Renderer"},
        {"initialized", Impl->Initialized},
        {"target_width", Impl->TargetWidth},
        {"target_height", Impl->TargetHeight},
        {"rendered_frames", Impl->RenderedFrames},
        {"demo_scene",
         Impl->Config.DemoScene == DemoSceneKind::Triangle
             ? "Triangle"
             : (Impl->Config.DemoScene == DemoSceneKind::RotatingCube ? "RotatingCube"
                                                                      : "CustomScene")},
        {"shader_compiler", Impl->Compiler.Inspect()},
        {"lit_cube_vs_reflection", Impl->CubeVsReflection.ToJson()},
        {"lit_cube_fs_reflection", Impl->CubeFsReflection.ToJson()},
        {"render_graph", Impl->Graph.Inspect()},
        {"rhi_device", Impl->RhiDevice.Inspect()},
    };
}

}  // namespace plana::render
