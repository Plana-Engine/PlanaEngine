#include "plana/render/Renderer.h"

#include "RendererState.h"

namespace plana::render {

Renderer::Renderer()
    : Impl(std::make_unique<ImplState>()) {}

Renderer::~Renderer() {
    try {
        Shutdown();
    } catch (...) {
        std::fputs("[ERROR][Renderer] Exception during destructor Shutdown\n", stderr);
    }
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
bool Renderer::Initialize(const RendererConfig& Config) {
    if (Impl->Initialized) {
        return true;
    }

    Impl->Config = Config;
    Impl->Assets = Config.Assets;
    Impl->LastStats = RenderFrameStats{};
    Impl->RenderedFrames = 0;
    Impl->CameraHistory.TemporalSequenceStart = 0;
    Impl->CameraHistory.CameraCuts = 0;
    Impl->LastFrameCaptured = false;
    Impl->Ibl.BrdfLutBaked = false;
    Impl->Ibl.IblDirty = true;
    Impl->AutoExposure.ExposureInitialized = false;

    rhi::DeviceConfig DeviceConfig{};
    DeviceConfig.ApplicationName = "PlanaEngine";
    DeviceConfig.EnableValidation = Config.EnableValidation;
    DeviceConfig.EnableSwapchain = Config.EnableSwapchain;
    DeviceConfig.EnableVSync = Config.EnableVSync;
    DeviceConfig.TargetPlatform = Config.TargetPlatform;

    if (!Impl->RhiDevice.Initialize(DeviceConfig)) {
        return false;
    }

    if (!Impl->Compiler.Initialize()) {
        Impl->RhiDevice.Shutdown();
        return false;
    }

    // Create shared samplers BEFORE target creation so Bindless target registrations succeed.
    Impl->MaterialAnisotropySampler = Impl->RhiDevice.CreateSampler(
        rhi::SamplerDescription{
            .LinearFilter = true,
            .LinearMipFilter = true,
            .AddressClamp = false,
            .MaxAnisotropy = 8.0f,
            .MaxLod = 16.0f,
            .DebugName = "MaterialAnisotropySampler",
        }
    );
    Impl->LinearClampSampler = Impl->RhiDevice.CreateSampler(
        rhi::SamplerDescription{
            .LinearFilter = true,
            .LinearMipFilter = true,
            .AddressClamp = true,
            .MaxAnisotropy = 1.0f,
            .MaxLod = 16.0f,
            .DebugName = "LinearClampSampler",
        }
    );
    Impl->NearestClampSampler = Impl->RhiDevice.CreateSampler(
        rhi::SamplerDescription{
            .LinearFilter = false,
            .LinearMipFilter = false,
            .AddressClamp = true,
            .MaxAnisotropy = 1.0f,
            .MaxLod = 1.0f,
            .DebugName = "NearestClampSampler",
        }
    );
    Impl->ShadowCompareSampler = Impl->RhiDevice.CreateSampler(
        rhi::SamplerDescription{
            .LinearFilter = true,
            .LinearMipFilter = false,
            .AddressClamp = true,
            .AddressBorderWhite = true,
            .MaxLod = 1.0f,
            .CompareEnable = true,
            .Compare = rhi::CompareOp::LessOrEqual,
            .DebugName = "CsmPcfCompareSampler",
        }
    );

    const u32 InitialWidth = (Config.EnableSwapchain && Impl->RhiDevice.GetSwapchainWidth() > 0)
        ? Impl->RhiDevice.GetSwapchainWidth()
        : std::max<u32>(1u, Config.Width);
    const u32 InitialHeight = (Config.EnableSwapchain && Impl->RhiDevice.GetSwapchainHeight() > 0)
        ? Impl->RhiDevice.GetSwapchainHeight()
        : std::max<u32>(1u, Config.Height);

    if (!Impl->RecreateRenderTargets(InitialWidth, InitialHeight) ||
        !Impl->EnsureShadowMapArray(Impl->Shadows.ShadowMapResolution) ||
        !Impl->AssetCache.Initialize(Impl->RhiDevice, Impl->MaterialAnisotropySampler)) {
        Shutdown();
        return false;
    }

    // Create IBL textures & Bindless registrations
    Impl->Ibl.SkyCubeTexture = Impl->RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = ImplState::SkyCubeDimension,
            .Height = ImplState::SkyCubeDimension,
            .MipLevels = ImplState::SkyCubeMips,
            .ArrayLayers = 6,
            .Dimension = rhi::TextureDimension::TextureCube,
            .PixelFormat = rhi::Format::RGBA16Float,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "IblSkyCubemap",
        }
    );
    Impl->Ibl.IrradianceCubeTexture = Impl->RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = ImplState::IrradianceCubeDimension,
            .Height = ImplState::IrradianceCubeDimension,
            .MipLevels = 1,
            .ArrayLayers = 6,
            .Dimension = rhi::TextureDimension::TextureCube,
            .PixelFormat = rhi::Format::RGBA16Float,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "IblIrradianceCubemap",
        }
    );
    Impl->Ibl.PrefilteredCubeTexture = Impl->RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = ImplState::PrefilterCubeDimension,
            .Height = ImplState::PrefilterCubeDimension,
            .MipLevels = ImplState::PrefilterCubeMips,
            .ArrayLayers = 6,
            .Dimension = rhi::TextureDimension::TextureCube,
            .PixelFormat = rhi::Format::RGBA16Float,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "IblPrefilteredCubemap",
        }
    );
    Impl->Ibl.BrdfLutTexture = Impl->RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = ImplState::BrdfLutDimension,
            .Height = ImplState::BrdfLutDimension,
            .MipLevels = 1,
            .Dimension = rhi::TextureDimension::Texture2D,
            .PixelFormat = rhi::Format::RG16Float,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "IblBrdfLut",
        }
    );
    if (!Impl->Ibl.SkyCubeTexture.IsValid() || !Impl->Ibl.IrradianceCubeTexture.IsValid() ||
        !Impl->Ibl.PrefilteredCubeTexture.IsValid() || !Impl->Ibl.BrdfLutTexture.IsValid()) {
        Shutdown();
        return false;
    }

    Impl->Ibl.SkyCubeBindless =
        Impl->RhiDevice.RegisterBindlessCubemap(Impl->Ibl.SkyCubeTexture, Impl->LinearClampSampler);
    Impl->Ibl.IrradianceCubeBindless =
        Impl->RhiDevice.RegisterBindlessCubemap(Impl->Ibl.IrradianceCubeTexture, Impl->LinearClampSampler);
    Impl->Ibl.PrefilteredCubeBindless =
        Impl->RhiDevice.RegisterBindlessCubemap(Impl->Ibl.PrefilteredCubeTexture, Impl->LinearClampSampler);
    Impl->Ibl.BrdfLutBindless =
        Impl->RhiDevice.RegisterBindlessTexture(Impl->Ibl.BrdfLutTexture, Impl->LinearClampSampler);

    // Create Per-Frame Globals, Indirect Count, Histogram, Exposure, Instance/Indirect buffers
    for (u32 Slot = 0; Slot < ImplState::FrameRingSlots; ++Slot) {
        Impl->FrameBuffers.GlobalsBuffers[Slot] = Impl->RhiDevice.CreateBuffer(
            rhi::BufferDescription{
                .SizeBytes = sizeof(GpuSceneGlobals),
                .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
                .Memory = rhi::MemoryUsage::CpuToGpu,
                .DebugName = "PbrSceneGlobalsBuffer",
            }
        );
        Impl->FrameBuffers.DrawCountBuffers[Slot] = Impl->RhiDevice.CreateBuffer(
            rhi::BufferDescription{
                .SizeBytes = interop::IndirectViewCount * sizeof(u32),
                .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::Indirect | rhi::BufferUsage::StagingDestination |
                    rhi::BufferUsage::ShaderDeviceAddress,
                .Memory = rhi::MemoryUsage::GpuOnly,
                .DebugName = "PbrIndirectDrawCounts",
            }
        );
        if (!Impl->FrameBuffers.GlobalsBuffers[Slot].IsValid() ||
            !Impl->FrameBuffers.DrawCountBuffers[Slot].IsValid()) {
            Shutdown();
            return false;
        }
        Impl->FrameBuffers.GlobalsBindless[Slot] =
            Impl->RhiDevice.RegisterBindlessStorageBuffer(Impl->FrameBuffers.GlobalsBuffers[Slot]);
        Impl->FrameBuffers.DrawCountBindless[Slot] =
            Impl->RhiDevice.RegisterBindlessStorageBuffer(Impl->FrameBuffers.DrawCountBuffers[Slot]);
    }

    Impl->AutoExposure.LuminanceHistogramBuffer = Impl->RhiDevice.CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = 256 * sizeof(u32),
            .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::StagingDestination |
                rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "LuminanceHistogramBuffer",
        }
    );
    Impl->AutoExposure.ExposureStateBuffer = Impl->RhiDevice.CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = 4 * sizeof(f32),
            .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::StagingDestination |
                rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "AutoExposureStateBuffer",
        }
    );
    if (!Impl->AutoExposure.LuminanceHistogramBuffer.IsValid() || !Impl->AutoExposure.ExposureStateBuffer.IsValid() ||
        !Impl->EnsureInstanceAndIndirectCapacity(ImplState::InitialMaxInstances) ||
        !Impl->EnsureDebugLineBufferCapacity(ImplState::InitialMaxDebugLineVertices) ||
        !Impl->EnsureOverlayBufferCapacity(ImplState::InitialOverlayVertices, ImplState::InitialOverlayIndices)) {
        Shutdown();
        return false;
    }

    const std::vector<u32> ZeroBins(256, 0u);
    const std::array<f32, 4> InitialExposure = {1.0f, 1.0f, 0.0f, 0.0f};
    (void)Impl->RhiDevice
        .UploadBufferData(Impl->AutoExposure.LuminanceHistogramBuffer, ZeroBins.data(), ZeroBins.size() * sizeof(u32));
    (void)Impl->RhiDevice
        .UploadBufferData(Impl->AutoExposure.ExposureStateBuffer, InitialExposure.data(), sizeof(InitialExposure));
    Impl->AutoExposure.HistogramBindless =
        Impl->RhiDevice.RegisterBindlessStorageBuffer(Impl->AutoExposure.LuminanceHistogramBuffer);
    Impl->AutoExposure.ExposureBindless =
        Impl->RhiDevice.RegisterBindlessStorageBuffer(Impl->AutoExposure.ExposureStateBuffer);

    const std::filesystem::path ShaderDirectory = ResolveShaderDirectory(Config.ShaderSearchDirectory);
    if (ShaderDirectory.empty()) {
        PLANA_LOG_ERROR(Render, "Could not locate Slang shader directory (PbrCommon.slang)");
        Shutdown();
        return false;
    }
    Impl->ShaderEnvironment =
        ShaderCompileEnvironment{.ShaderDirectory = ShaderDirectory, .SearchPaths = {ShaderDirectory.string()}};
    if (!Impl->PipelineRecipes
             .CompileShaders(Impl->RhiDevice, Impl->Compiler, Impl->ShaderEnvironment, Impl->Shaders)) {
        Shutdown();
        return false;
    }
    if (!Impl->PipelineRecipes.CreatePipelines(Impl->RhiDevice, Impl->Shaders, Impl->Pipelines)) {
        Shutdown();
        return false;
    }

    Impl->Initialized = true;
    PLANA_LOG_INFO(
        Render,
        "Initialized Renderer ({}x{}, swapchain={})",
        Impl->TargetWidth,
        Impl->TargetHeight,
        Config.EnableSwapchain
    );
    return true;
}

void Renderer::Shutdown() {
    if (!Impl) {
        return;
    }
    Impl->RhiDevice.WaitIdle();
    Impl->AssetCache.Shutdown();
    Impl->Graph.Reset();
    Impl->Compiler.Shutdown();
    Impl->RhiDevice.Shutdown();
    Impl->Targets.SceneColor = {};
    Impl->Targets.SceneDepth = {};
    Impl->Targets.ReadbackBuffer = {};
    Impl->Targets.ViewportColor = {};
    Impl->Targets.ViewportDepth = {};
    Impl->Targets.HdrSceneColor = {};
    Impl->Targets.VelocityTexture = {};
    Impl->Targets.LdrPostTemporary = {};
    Impl->Targets.SelectionMaskTexture = {};
    Impl->Targets.ParticleReactiveTexture = {};
    Impl->Targets.TaaHistory = {};
    Impl->Targets.PrepassDepth = {};
    Impl->Targets.ScreenOcclusion = {};
    Impl->Targets.ScreenOcclusionBindless.fill(rhi::Device::InvalidBindlessIndex);
    Impl->Targets.PrepassNormalRoughness = {};
    Impl->Targets.PrepassNormalRoughnessBindless = rhi::Device::InvalidBindlessIndex;
    Impl->Targets.ScreenReflection = {};
    Impl->Targets.ScreenReflectionBindless.fill(rhi::Device::InvalidBindlessIndex);
    Impl->Targets.ScreenReflectionWidth = 0;
    Impl->Targets.ScreenReflectionHeight = 0;
    Impl->Targets.DofColor = {};
    Impl->Targets.MotionBlurColor = {};
    Impl->Targets.BloomChain = {};
    Impl->Targets.DiffusionChain = {};
    Impl->LookTextures.ToonRampAtlasTexture = {};
    Impl->LookTextures.ToonMatCapTexture = {};
    Impl->LookTextures.ColorLutTexture = {};
    Impl->LookTextures.TonyLutTexture = {};
    Impl->LookTextures.TonyLutBindless = rhi::Device::InvalidBindlessIndex;
    Impl->LookTextures.TonyLutAttempted = false;
    Impl->Targets.PrepassDepthBindless = rhi::Device::InvalidBindlessIndex;
    Impl->Targets.DofColorBindless = rhi::Device::InvalidBindlessIndex;
    Impl->Targets.MotionBlurColorBindless = rhi::Device::InvalidBindlessIndex;
    Impl->Targets.SceneDepthBindless = rhi::Device::InvalidBindlessIndex;
    Impl->Targets.ViewportDepthBindless = rhi::Device::InvalidBindlessIndex;
    Impl->LookTextures.ToonRampAtlasBindless = rhi::Device::InvalidBindlessIndex;
    Impl->LookTextures.ToonMatCapBindless = rhi::Device::InvalidBindlessIndex;
    Impl->LookTextures.ColorLutBindless = rhi::Device::InvalidBindlessIndex;
    Impl->LookTextures.UploadedToonRampRevision = 0;
    Impl->LookTextures.UploadedLutRevision = 0;
    Impl->LookTextures.UploadedLutSize = 0;
    Impl->Shadows.ShadowArrayTexture = {};
    Impl->Ibl.SkyCubeTexture = {};
    Impl->Ibl.IrradianceCubeTexture = {};
    Impl->Ibl.PrefilteredCubeTexture = {};
    Impl->Ibl.BrdfLutTexture = {};
    Impl->Targets.SceneColorBindless = rhi::Device::InvalidBindlessIndex;
    Impl->Targets.ViewportColorBindless = rhi::Device::InvalidBindlessIndex;
    Impl->Targets.HdrSceneBindless = rhi::Device::InvalidBindlessIndex;
    Impl->Targets.VelocityBindless = rhi::Device::InvalidBindlessIndex;
    Impl->Targets.LdrPostTemporaryBindless = rhi::Device::InvalidBindlessIndex;
    Impl->Targets.SelectionMaskBindless = rhi::Device::InvalidBindlessIndex;
    Impl->Targets.ParticleReactiveBindless = rhi::Device::InvalidBindlessIndex;
    Impl->Shadows.ShadowArrayBindless = rhi::Device::InvalidBindlessIndex;
    Impl->Ibl.SkyCubeBindless = rhi::Device::InvalidBindlessIndex;
    Impl->Ibl.IrradianceCubeBindless = rhi::Device::InvalidBindlessIndex;
    Impl->Ibl.PrefilteredCubeBindless = rhi::Device::InvalidBindlessIndex;
    Impl->Ibl.BrdfLutBindless = rhi::Device::InvalidBindlessIndex;
    Impl->FrameBuffers.GlobalsBuffers = {};
    Impl->FrameBuffers.InstanceBuffers = {};
    Impl->FrameBuffers.IndirectBuffers = {};
    Impl->FrameBuffers.DrawCountBuffers = {};
    Impl->FrameBuffers.BonePaletteBuffers = {};
    Impl->FrameBuffers.BonePaletteBindless = {
        rhi::Device::InvalidBindlessIndex,
        rhi::Device::InvalidBindlessIndex,
    };
    Impl->FrameBuffers.ActiveMorphBuffers = {};
    Impl->FrameBuffers.ActiveMorphBindless = {
        rhi::Device::InvalidBindlessIndex,
        rhi::Device::InvalidBindlessIndex,
    };
    Impl->Overlay.OverlayVertexBuffers = {};
    Impl->Overlay.OverlayIndexBuffers = {};
    Impl->Overlay.DebugLineBuffers = {};
    Impl->Overlay.UiTextures.clear();
    Impl->FrameBuffers.InstanceCapacity = 0;
    Impl->FrameBuffers.BonePaletteCapacity = 0;
    Impl->FrameBuffers.ActiveMorphCapacity = 0;
    Impl->LightClusters.LocalLightRing.Reset();
    Impl->Shadows.LocalShadowRing.Reset();
    Impl->Shadows.LocalShadowAtlasTexture = {};
    Impl->Shadows.LocalShadowAtlasBindless = rhi::Device::InvalidBindlessIndex;
    Impl->Shadows.LocalShadowAtlasResolution = 0;
    Impl->Shadows.LocalShadowAtlasState = rhi::ResourceState::Undefined;
    Impl->Shadows.LocalShadowViews.clear();
    Impl->LightClusters.ClusterGridRing.Reset();
    Impl->LightClusters.ClusterIndexRing.Reset();
    Impl->VolumetricFog.FogParamsRing.Reset();
    Impl->VolumetricFog.FogScatter = {};
    Impl->VolumetricFog.FogScatterBindless = {rhi::Device::InvalidBindlessIndex, rhi::Device::InvalidBindlessIndex};
    Impl->VolumetricFog.FogIntegrated = {};
    Impl->VolumetricFog.FogIntegratedBindless = rhi::Device::InvalidBindlessIndex;
    Impl->VolumetricFog.FogRaw = {};
    Impl->VolumetricFog.FogRawBindless = rhi::Device::InvalidBindlessIndex;
    Impl->VolumetricFog.FogVolumeCells = 0;
    Impl->VolumetricFog.FogActive = false;
    Impl->VolumetricFog.FogHistoryValid = false;
    // The device shutdown above destroyed the probe and occlusion culling resources; forget their handles.
    Impl->Probes = ImplState::ReflectionProbeState{};
    Impl->Occlusion = ImplState::OcclusionCullState{};
    Impl->Particles = ImplState::ParticleGpuState{};
    Impl->Overlay.OverlayVertexCapacity = 0;
    Impl->Overlay.OverlayIndexCapacity = 0;
    Impl->Initialized = false;
}

bool Renderer::IsInitialized() const noexcept {
    return Impl && Impl->Initialized;
}

asset::AssetManager* Renderer::GetAssetManager() const noexcept {
    return Impl ? Impl->Assets : nullptr;
}

GpuAssetCache& Renderer::GetGpuAssetCache() noexcept {
    return Impl->AssetCache;
}

const GpuAssetCache& Renderer::GetGpuAssetCache() const noexcept {
    return Impl->AssetCache;
}

void Renderer::SetRenderScene(RenderScene Scene) {
    const u32 ViewW = Impl->ViewportCompositionMode ? Impl->ViewportWidth : Impl->TargetWidth;
    const u32 ViewH = Impl->ViewportCompositionMode ? Impl->ViewportHeight : Impl->TargetHeight;
    if (ViewH > 0 && Scene.Camera.AspectRatio <= 0.0f) {
        Scene.Camera.AspectRatio = static_cast<f32>(ViewW) / static_cast<f32>(ViewH);
    }
    Impl->ActiveScene = std::move(Scene);
}

const CameraData& Renderer::GetRenderCamera() const noexcept {
    return Impl->ActiveScene.Camera;
}

const std::vector<RenderParticleLiveCount>& Renderer::GetParticleLiveCounts() const noexcept {
    return Impl->Particles.LiveCounts;
}

void Renderer::SetUiDrawList(UiDrawLayer Layer, core::UiDrawList DrawList) {
    Impl->Overlay.PendingLayers[static_cast<usize>(Layer)] = std::move(DrawList);
}

u32 Renderer::CreateUiTexture(u32 Width, u32 Height) {
    rhi::Device& Device = Impl->RhiDevice;
    const rhi::TextureHandle Texture = Device.CreateTexture(
        rhi::TextureDescription{
            .Width = Width,
            .Height = Height,
            .PixelFormat = rhi::Format::R8Unorm,
            .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination,
            .DebugName = "UiTexture",
        }
    );
    if (!Texture.IsValid()) {
        return core::UiNoTexture;
    }
    // Cleared once so the texture is readable before its first upload.
    const std::vector<u8> Blank(static_cast<usize>(Width) * Height, u8{0});
    if (!Device.UploadTextureData(Texture, Blank.data(), Blank.size(), rhi::ResourceState::ShaderRead)) {
        Device.DestroyTexture(Texture);
        return core::UiNoTexture;
    }
    const u32 BindlessIndex = Device.RegisterBindlessTexture(Texture, Impl->LinearClampSampler);
    Impl->Overlay.UiTextures.push_back({.Texture = Texture, .BindlessIndex = BindlessIndex, .SizeBytes = Blank.size()});
    return BindlessIndex;
}

bool Renderer::UploadUiTexture(u32 BindlessTextureIndex, std::span<const u8> Pixels) {
    for (const ImplState::OverlayState::UiTexture& Entry : Impl->Overlay.UiTextures) {
        if (Entry.BindlessIndex == BindlessTextureIndex) {
            // An immediate submit waits for the frames before it, so no frame in flight reads the texture meanwhile.
            return Pixels.size() == Entry.SizeBytes &&
                Impl->RhiDevice
                    .UploadTextureData(Entry.Texture, Pixels.data(), Pixels.size(), rhi::ResourceState::ShaderRead);
        }
    }
    return false;
}

void Renderer::SetViewportCompositionMode(bool Enabled) noexcept {
    Impl->ViewportCompositionMode = Enabled;
}

bool Renderer::IsViewportCompositionMode() const noexcept {
    return Impl ? Impl->ViewportCompositionMode : false;
}

void Renderer::SetViewportSize(u32 Width, u32 Height) noexcept {
    if (!Impl) {
        return;
    }
    Impl->RequestedViewportWidth = std::max(64u, Width);
    Impl->RequestedViewportHeight = std::max(64u, Height);
}

u32 Renderer::GetViewportWidth() const noexcept {
    if (!Impl) {
        return 0u;
    }
    if (Impl->ViewportCompositionMode) {
        return Impl->RequestedViewportWidth > 0 ? Impl->RequestedViewportWidth : Impl->ViewportWidth;
    }
    return Impl->TargetWidth;
}

u32 Renderer::GetViewportHeight() const noexcept {
    if (!Impl) {
        return 0u;
    }
    if (Impl->ViewportCompositionMode) {
        return Impl->RequestedViewportHeight > 0 ? Impl->RequestedViewportHeight : Impl->ViewportHeight;
    }
    return Impl->TargetHeight;
}

u32 Renderer::GetViewportBindlessTextureIndex() const noexcept {
    if (!Impl) {
        return rhi::Device::InvalidBindlessIndex;
    }
    return Impl->ViewportCompositionMode ? Impl->Targets.ViewportColorBindless : Impl->Targets.SceneColorBindless;
}

void Renderer::SetSelectedEntityId(u64 EntityId) noexcept {
    if (Impl) {
        Impl->SelectedEntityId = EntityId;
    }
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
bool Renderer::RenderFrame(bool CaptureFrame) {
    PLANA_PROFILE_SCOPE("Renderer::RenderFrame");
    if (!IsInitialized()) {
        return false;
    }

    ImplState::FrameState F{};
    bool& DoCapture = F.DoCapture;
    bool& HasDebugLines = F.HasDebugLines;
    bool& HasOverlay = F.HasOverlay;
    core::Vec3& SafeSun = F.SafeSun;
    u32& PbrInstanceCount = F.PbrInstanceCount;
    u32& TotalPbrTriangles = F.TotalPbrTriangles;
    bool& HasDoubleSidedInstances = F.HasDoubleSidedInstances;
    std::vector<SelectedOutlineDrawItem>& SelectedDraws = F.SelectedDraws;
    u32& ToonInstanceCount = F.ToonInstanceCount;
    u32& OutlineInstanceCount = F.OutlineInstanceCount;
    u32& HairStencilInstanceCount = F.HairStencilInstanceCount;
    bool& RunDepthPrepass = F.RunDepthPrepass;
    bool& RunSeeThrough = F.RunSeeThrough;
    bool& RunScreenOcclusion = F.RunScreenOcclusion;
    RenderToonSettings& ToonConfig = F.ToonConfig;
    u32& RingSlot = F.RingSlot;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    CameraData& Camera = F.Camera;
    u32& ActiveCascadeCount = F.ActiveCascadeCount;
    core::Mat4& UnjitteredViewProj = F.UnjitteredViewProj;
    RenderGraphTextureHandle& RenderGraphSceneColor = F.RenderGraphSceneColor;
    RenderGraphTextureHandle& RenderGraphSceneDepth = F.RenderGraphSceneDepth;
    RenderGraphBufferHandle& RenderGraphReadback = F.RenderGraphReadback;
    RenderGraphTextureHandle& RenderGraphViewportColor = F.RenderGraphViewportColor;
    RenderGraphTextureHandle& RenderGraphViewportDepth = F.RenderGraphViewportDepth;
    bool& HasSelectionOutline = F.HasSelectionOutline;
    RenderGraphTextureHandle& RenderGraphHdrColor = F.RenderGraphHdrColor;
    RenderGraphTextureHandle& RenderGraphVelocity = F.RenderGraphVelocity;
    RenderGraphTextureHandle& RenderGraphShadowArray = F.RenderGraphShadowArray;
    RenderGraphTextureHandle& RenderGraphLocalShadowAtlas = F.RenderGraphLocalShadowAtlas;
    RenderGraphTextureHandle& RenderGraphLdrTemporary = F.RenderGraphLdrTemporary;
    RenderGraphTextureHandle& RenderGraphSelectionMask = F.RenderGraphSelectionMask;
    RenderGraphTextureHandle& RenderGraphPrepassDepth = F.RenderGraphPrepassDepth;
    std::array<RenderGraphTextureHandle, 2>& RenderGraphScreenOcclusion = F.RenderGraphScreenOcclusion;
    RenderGraphTextureHandle& RenderGraphDofColor = F.RenderGraphDofColor;
    RenderGraphTextureHandle& RenderGraphMotionBlurColor = F.RenderGraphMotionBlurColor;
    DoCapture = CaptureFrame || Impl->Config.EnableReadback;

    // 1. Handle swapchain or DevTools docked viewport resizing BEFORE BeginFrame.
    if (Impl->RhiDevice.HasSwapchain()) {
        const u32 SwapW = Impl->RhiDevice.GetSwapchainWidth();
        const u32 SwapH = Impl->RhiDevice.GetSwapchainHeight();
        if (SwapW > 0 && SwapH > 0 && (SwapW != Impl->TargetWidth || SwapH != Impl->TargetHeight)) {
            // Ignored on purpose, as before RendererState.h made it [[nodiscard]]: the frame goes on even when the
            // rebuild fails.
            (void)Impl->RecreateRenderTargets(SwapW, SwapH);
        }
    }

    if (Impl->ViewportCompositionMode) {
        const u32 DesiredW = (Impl->RequestedViewportWidth > 0) ? Impl->RequestedViewportWidth : Impl->TargetWidth;
        const u32 DesiredH = (Impl->RequestedViewportHeight > 0) ? Impl->RequestedViewportHeight : Impl->TargetHeight;
        if (DesiredW != Impl->ViewportWidth || DesiredH != Impl->ViewportHeight) {
            // Ignored on purpose, as before RendererState.h made it [[nodiscard]]: the frame goes on even when the
            // rebuild fails.
            (void)Impl->RecreateViewportTargets(DesiredW, DesiredH);
        }
    } else if (Impl->ViewportWidth != Impl->TargetWidth || Impl->ViewportHeight != Impl->TargetHeight) {
        // Ignored on purpose, as before RendererState.h made it [[nodiscard]]: the frame goes on even when the rebuild
        // fails.
        (void)Impl->RecreateViewportTargets(Impl->TargetWidth, Impl->TargetHeight);
    }
    Impl->ApplyCameraCutIfNeeded();

    if (!Impl->PrepareDebugLinesAndOverlay(F)) {
        return false;
    }

    // 4. Prepare PBR Assets, IBL, and CPU Instance list BEFORE BeginFrame (uses ImmediateSubmit)
    SafeSun = (glm::dot(Impl->ActiveScene.SunDirection, Impl->ActiveScene.SunDirection) > 1e-8f)
        ? glm::normalize(Impl->ActiveScene.SunDirection)
        : core::Vec3{0.0f, 1.0f, 0.0f};

    PbrInstanceCount = 0;
    TotalPbrTriangles = 0;
    HasDoubleSidedInstances = false;
    ToonInstanceCount = 0;
    OutlineInstanceCount = 0;
    HairStencilInstanceCount = 0;
    RunDepthPrepass = false;
    RunSeeThrough = false;
    // Screen-space AO / sun contact shadows; both need the depth prepass.
    RunScreenOcclusion = false;
    ToonConfig = Impl->ActiveScene.Toon;

    if (!Impl->PreparePbrFrame(F)) {
        return false;
    }

    // 5. Begin RHI Command Recording (waits on InFlightFence for CurrentFrameSlot!)
    rhi::CommandList Command;
    if (!Impl->RhiDevice.BeginFrame(Command)) {
        return !DoCapture && Impl->Config.EnableSwapchain;
    }

    // Re-check swapchain size if recreated inside BeginFrame
    if (Impl->RhiDevice.HasSwapchain()) {
        const u32 SwapW = Impl->RhiDevice.GetSwapchainWidth();
        const u32 SwapH = Impl->RhiDevice.GetSwapchainHeight();
        if (SwapW > 0 && SwapH > 0 && (SwapW != Impl->TargetWidth || SwapH != Impl->TargetHeight)) {
            // Ignored on purpose, as before RendererState.h made it [[nodiscard]]: the frame goes on even when the
            // rebuild fails.
            (void)Impl->RecreateRenderTargets(SwapW, SwapH);
        }
    }

    PLANA_PROFILE_SCOPE("Renderer::RecordFrame");
    RingSlot = Impl->RhiDevice.GetCurrentFrameSlot() % ImplState::FrameRingSlots;
    ViewW = Impl->ViewportCompositionMode ? Impl->ViewportWidth : Impl->TargetWidth;
    ViewH = Impl->ViewportCompositionMode ? Impl->ViewportHeight : Impl->TargetHeight;

    Camera = Impl->ActiveScene.Camera;
    if (ViewH > 0) {
        Camera.AspectRatio = static_cast<f32>(ViewW) / static_cast<f32>(ViewH);
    }

    Impl->UploadDebugLinesAndOverlay(F);

    ActiveCascadeCount = 0;
    UnjitteredViewProj = Camera.ComputeCameraRelativeViewProj();

    if (!Impl->UploadPbrFrameData(F)) {
        Impl->RhiDevice.CancelFrame();
        return false;
    }

    Impl->LastStats = RenderFrameStats{};
    Impl->LastStats.LocalLights = Impl->LightClusters.LastClusterStats.LightCount;
    Impl->LastStats.LightClustersNonEmpty = Impl->LightClusters.LastClusterStats.NonEmptyClusters;
    Impl->LastStats.MaxLightsPerCluster = Impl->LightClusters.LastClusterStats.MaxLightsPerCluster;
    Impl->LastStats.AverageLightsPerCluster = Impl->LightClusters.LastClusterStats.AverageLightsPerNonEmptyCluster;
    Impl->Graph.Reset();

    RenderGraphSceneColor =
        Impl->Graph.ImportTexture("SceneColor", Impl->Targets.SceneColor, Impl->Targets.SceneColorState);
    RenderGraphSceneDepth =
        Impl->Graph.ImportTexture("SceneDepth", Impl->Targets.SceneDepth, Impl->Targets.SceneDepthState);
    RenderGraphReadback =
        Impl->Graph.ImportBuffer("ReadbackStaging", Impl->Targets.ReadbackBuffer, rhi::ResourceState::Undefined);

    RenderGraphViewportColor = Impl->ViewportCompositionMode
        ? Impl->Graph.ImportTexture("ViewportColor", Impl->Targets.ViewportColor, Impl->Targets.ViewportColorState)
        : RenderGraphSceneColor;
    RenderGraphViewportDepth = Impl->ViewportCompositionMode
        ? Impl->Graph.ImportTexture("ViewportDepth", Impl->Targets.ViewportDepth, Impl->Targets.ViewportDepthState)
        : RenderGraphSceneDepth;
    HasSelectionOutline = !SelectedDraws.empty();

    Impl->ImportPbrResources(F);
    Impl->AddParticleStepPasses(F);
    Impl->AddCullPasses(F);
    Impl->AddShadowPasses(F);
    Impl->AddReflectionProbeCapturePasses(F);
    Impl->AddPrepassAndOcclusionPasses(F);
    Impl->AddScreenReflectionPasses(F);
    Impl->AddOpaquePass(F);
    Impl->AddOutlineAndSeeThroughPasses(F);
    Impl->AddVolumetricFogPasses(F);
    Impl->AddTransparentAndParticlePasses(F);
    Impl->AddTaaAndDofPasses(F);
    Impl->AddMotionBlurPass(F);
    Impl->AddExposureAndBloomPasses(F);
    Impl->AddToneMapPasses(F);

    if (HasSelectionOutline) {
        Impl->AddSelectionOutlinePass(F);
    }
    if (HasDebugLines) {
        Impl->AddDebugLinePass(F);
    }
    if (Impl->ViewportCompositionMode || HasOverlay) {
        Impl->AddOverlayCompositionPass(F);
    }

    if (DoCapture) {
        Impl->Graph.AddPass(
            "OffscreenReadbackPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(RenderGraphSceneColor, rhi::ResourceState::TransferSource);
                Builder.WriteBuffer(RenderGraphReadback, rhi::ResourceState::TransferDestination);
                Builder.MarkSideEffect();
            },
            [this](rhi::CommandList& PassCommand) {
                PassCommand.CopyTextureToBuffer(Impl->Targets.SceneColor, Impl->Targets.ReadbackBuffer);
            }
        );
    }

    if (Impl->RhiDevice.HasSwapchain()) {
        Impl->Graph.AddPass(
            "SwapchainPresentBlitPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(RenderGraphSceneColor, rhi::ResourceState::TransferSource);
                Builder.MarkSideEffect();
            },
            [this](rhi::CommandList& PassCommand) {
                PassCommand.BlitToSwapchain(Impl->Targets.SceneColor);
            }
        );
    }

    if (!Impl->Graph.Compile()) {
        Impl->RhiDevice.CancelFrame();
        return false;
    }

    Impl->Graph.Execute(Command, Impl->RhiDevice);

    Impl->Targets.SceneColorState = Impl->Graph.GetFinalTextureState(RenderGraphSceneColor);
    Impl->Targets.SceneDepthState = Impl->Graph.GetFinalTextureState(RenderGraphSceneDepth);
    if (Impl->ViewportCompositionMode) {
        Impl->Targets.ViewportColorState = Impl->Graph.GetFinalTextureState(RenderGraphViewportColor);
        Impl->Targets.ViewportDepthState = Impl->Graph.GetFinalTextureState(RenderGraphViewportDepth);
    }
    if (RenderGraphHdrColor.IsValid()) {
        Impl->Targets.HdrColorState = Impl->Graph.GetFinalTextureState(RenderGraphHdrColor);
    }
    if (RenderGraphVelocity.IsValid()) {
        Impl->Targets.VelocityState = Impl->Graph.GetFinalTextureState(RenderGraphVelocity);
    }
    if (RenderGraphShadowArray.IsValid()) {
        Impl->Shadows.ShadowArrayState = Impl->Graph.GetFinalTextureState(RenderGraphShadowArray);
    }
    if (RenderGraphLocalShadowAtlas.IsValid()) {
        Impl->Shadows.LocalShadowAtlasState = Impl->Graph.GetFinalTextureState(RenderGraphLocalShadowAtlas);
    }
    if (RenderGraphLdrTemporary.IsValid() && RenderGraphLdrTemporary != RenderGraphViewportColor) {
        Impl->Targets.LdrTemporaryState = Impl->Graph.GetFinalTextureState(RenderGraphLdrTemporary);
    }
    if (RenderGraphSelectionMask.IsValid()) {
        Impl->Targets.SelectionMaskState = Impl->Graph.GetFinalTextureState(RenderGraphSelectionMask);
    }
    if (F.RenderGraphParticleReactive.IsValid()) {
        Impl->Targets.ParticleReactiveState = Impl->Graph.GetFinalTextureState(F.RenderGraphParticleReactive);
    }
    if (RenderGraphPrepassDepth.IsValid()) {
        Impl->Targets.PrepassDepthState = Impl->Graph.GetFinalTextureState(RenderGraphPrepassDepth);
    }
    for (u32 Index = 0; Index < 2u; ++Index) {
        if (RenderGraphScreenOcclusion[Index].IsValid()) {
            Impl->Targets.ScreenOcclusionStates[Index] =
                Impl->Graph.GetFinalTextureState(RenderGraphScreenOcclusion[Index]);
        }
        if (F.RenderGraphScreenReflection[Index].IsValid()) {
            Impl->Targets.ScreenReflectionStates[Index] =
                Impl->Graph.GetFinalTextureState(F.RenderGraphScreenReflection[Index]);
        }
    }
    if (F.RenderGraphPrepassNormalRoughness.IsValid()) {
        Impl->Targets.PrepassNormalRoughnessState =
            Impl->Graph.GetFinalTextureState(F.RenderGraphPrepassNormalRoughness);
    }
    if (RenderGraphDofColor.IsValid()) {
        Impl->Targets.DofColorState = Impl->Graph.GetFinalTextureState(RenderGraphDofColor);
    }
    if (RenderGraphMotionBlurColor.IsValid()) {
        Impl->Targets.MotionBlurColorState = Impl->Graph.GetFinalTextureState(RenderGraphMotionBlurColor);
    }
    Impl->StoreBloomChainStates(Impl->Targets.BloomChain, F.BloomFrame);
    Impl->StoreBloomChainStates(Impl->Targets.DiffusionChain, F.DiffusionFrame);
    Impl->StoreReflectionProbeStates(F);

    if (!Impl->RhiDevice.EndFrame(Command)) {
        return false;
    }

    if (DoCapture) {
        Impl->RhiDevice.WaitIdle();
        Impl->LastFrameCaptured = true;
    } else {
        Impl->LastFrameCaptured = false;
    }

    Impl->LastStats.GpuFrameTimeMs = Impl->RhiDevice.GetLastGpuFrameTimeMs();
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

    const usize ByteCount = static_cast<usize>(Impl->TargetWidth) * static_cast<usize>(Impl->TargetHeight) * 4ULL;
    OutImage.Width = Impl->TargetWidth;
    OutImage.Height = Impl->TargetHeight;
    OutImage.Pixels.resize(ByteCount);

    if (!Impl->RhiDevice.ReadbackBufferData(Impl->Targets.ReadbackBuffer, OutImage.Pixels.data(), ByteCount)) {
        OutImage = ImageRgba8{};
        return false;
    }
    return OutImage.IsValid();
}

u32 Renderer::GetTargetWidth() const noexcept {
    return Impl ? Impl->TargetWidth : 0u;
}

u32 Renderer::GetTargetHeight() const noexcept {
    return Impl ? Impl->TargetHeight : 0u;
}

const RenderFrameStats& Renderer::GetLastFrameStats() const noexcept {
    return Impl->LastStats;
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

std::string Renderer::GetShaderDirectory() const {
    return Impl->ShaderEnvironment.ShaderDirectory.string();
}

ShaderReloadResult Renderer::ReloadShaders() {
    ShaderReloadResult Result{};
    if (!Impl->Initialized) {
        Result.Diagnostics = "renderer is not initialized";
        return Result;
    }
    ++Impl->ShaderReloadAttempts;

    RendererShaders FreshShaders;
    RendererPipelines FreshPipelines;
    bool Ok = Impl->PipelineRecipes.CompileShaders(
        Impl->RhiDevice,
        Impl->Compiler,
        Impl->ShaderEnvironment,
        FreshShaders,
        &Result.Diagnostics
    );
    if (Ok) {
        Ok = Impl->PipelineRecipes
                 .CreatePipelines(Impl->RhiDevice, FreshShaders, FreshPipelines, &Impl->Pipelines, &Result.Diagnostics);
    }
    if (!Ok) {
        Impl->PipelineRecipes.DestroyPipelines(Impl->RhiDevice, FreshPipelines);
        Impl->PipelineRecipes.DestroyShaders(Impl->RhiDevice, FreshShaders);
        Impl->LastShaderReloadOk = false;
        Impl->LastShaderReloadDiagnostics = Result.Diagnostics;
        PLANA_LOG_WARN(Render, "Shader Hot Reload failed; keeping the previous shaders");
        return Result;
    }

    Impl->PipelineRecipes.DestroyPipelines(Impl->RhiDevice, Impl->Pipelines);
    Impl->PipelineRecipes.DestroyShaders(Impl->RhiDevice, Impl->Shaders);
    Impl->Shaders = FreshShaders;
    Impl->Pipelines = FreshPipelines;
    ++Impl->ShaderReloadsApplied;
    Impl->LastShaderReloadOk = true;
    Impl->LastShaderReloadDiagnostics.clear();
    PLANA_LOG_INFO(Render, "Shader Hot Reload applied ({} shaders)", Impl->PipelineRecipes.GetShaderRecipes().size());
    Result.Success = true;
    return Result;
}

core::Json Renderer::Inspect() const {
    return core::Json{
        {"subsystem", "plana::render::Renderer"},
        {"initialized", Impl->Initialized},
        {"target_width", Impl->TargetWidth},
        {"target_height", Impl->TargetHeight},
        {"viewport_width", GetViewportWidth()},
        {"viewport_height", GetViewportHeight()},
        {"viewport_composition_mode", Impl->ViewportCompositionMode},
        {"rendered_frames", Impl->RenderedFrames},
        {"camera_cuts", Impl->CameraHistory.CameraCuts},
        {"csm_splits_view_z", Impl->Shadows.LastCascadeSplits},
        {"shadow_map_resolution", Impl->Shadows.ShadowMapResolution},
        {"ibl_baked", !Impl->Ibl.IblDirty && Impl->Ibl.BrdfLutBaked},
        // Physical light units (ARCHITECTURE 3.3): lights arrive pre-exposed by camera_ev100; auto-exposure then
        // adjusts within [min, max] compensation stops on top of it (+ = brighter).
        {"exposure",
         {
             {"camera_ev100", Impl->ActiveScene.PostProcess.CameraExposureEv100},
             {"compensation_ev", Impl->ActiveScene.PostProcess.ExposureCompensationEv},
             {"auto_exposure_enabled", Impl->ActiveScene.PostProcess.AutoExposureEnabled},
             {"auto_min_compensation_ev", Impl->ActiveScene.PostProcess.AutoExposureMinCompensationEv},
             {"auto_max_compensation_ev", Impl->ActiveScene.PostProcess.AutoExposureMaxCompensationEv},
             {"sun_pre_exposed", Impl->ActiveScene.Environment.SunIntensity},
             {"sky_pre_exposed", Impl->ActiveScene.Environment.IblIntensity},
             {"tone_mapper", static_cast<u32>(Impl->ActiveScene.PostProcess.ToneMapper)},
             {"tony_lut_loaded", Impl->LookTextures.TonyLutBindless != rhi::Device::InvalidBindlessIndex},
         }},
        {"local_lights",
         {
             {"light_count", Impl->LastStats.LocalLights},
             {"toon_key_light_index",
              Impl->LightClusters.LastToonKeyLightIndex == 0xFFFFFFFFu
                  ? -1
                  : static_cast<i64>(Impl->LightClusters.LastToonKeyLightIndex)},
             {"cluster_grid",
              {Impl->LightClusters.ClusterGrid.TilesX,
               Impl->LightClusters.ClusterGrid.TilesY,
               Impl->LightClusters.ClusterGrid.Slices}},
             {"non_empty_clusters", Impl->LastStats.LightClustersNonEmpty},
             {"max_lights_per_cluster", Impl->LastStats.MaxLightsPerCluster},
             {"avg_lights_per_non_empty_cluster", Impl->LastStats.AverageLightsPerCluster},
             {"dropped_cluster_entries", Impl->LightClusters.LastClusterStats.DroppedIndices},
             {"shadow_atlas_tiles", Impl->LastStats.LocalShadowTiles},
             {"shadow_atlas_resolution", Impl->Shadows.LocalShadowAtlasResolution},
             {"shadow_tile_sizes",
              [this]() {
                  core::Json Sizes = core::Json::MakeArray();
                  for (const ImplState::LocalShadowView& View : Impl->Shadows.LocalShadowViews) {
                      Sizes.PushBack(View.Size);
                  }
                  return Sizes;
              }()},
         }},
        {"volumetrics",
         {
             {"enabled", Impl->VolumetricFog.FogActive},
             {"froxel_grid",
              {Impl->VolumetricFog.CpuFogParams.GridX,
               Impl->VolumetricFog.CpuFogParams.GridY,
               Impl->VolumetricFog.CpuFogParams.GridZ}},
             {"froxels", Impl->LastStats.VolumetricFroxels},
             {"beams", Impl->LastStats.VolumetricBeams},
             {"spot_beams_enabled", Impl->ActiveScene.Volumetrics.SpotBeamsEnabled},
             {"beam_method", SpotBeamMethodName(Impl->ActiveScene.Volumetrics.BeamMethod)},
             {"temporal_history", Impl->VolumetricFog.CpuFogParams.LightScales.w > 0.5f},
             {"max_distance_m", Impl->VolumetricFog.CpuFogParams.DepthParams.y},
         }},
        {"shader_hot_reload",
         {
             {"shader_dir", Impl->ShaderEnvironment.ShaderDirectory.generic_string()},
             {"attempts", Impl->ShaderReloadAttempts},
             {"applied", Impl->ShaderReloadsApplied},
             {"last_result", Impl->ShaderReloadAttempts == 0 ? "none" : (Impl->LastShaderReloadOk ? "ok" : "failed")},
             {"last_diagnostics", Impl->LastShaderReloadDiagnostics},
             {"shader_recipes", Impl->PipelineRecipes.GetShaderRecipes().size()},
             {"pipeline_recipes", Impl->PipelineRecipes.GetPipelineRecipes().size()},
         }},
        {"last_frame_stats",
         {
             {"draw_calls", Impl->LastStats.DrawCalls},
             {"instances_submitted", Impl->LastStats.InstancesSubmitted},
             {"indirect_draw_max_count", Impl->LastStats.IndirectDrawMaxCount},
             {"shadow_cascades_rendered", Impl->LastStats.ShadowCascadesRendered},
             {"triangles_submitted", Impl->LastStats.TrianglesSubmitted},
             {"debug_lines_submitted", Impl->LastStats.DebugLinesSubmitted},
             {"overlay_draw_calls", Impl->LastStats.OverlayDrawCalls},
             {"uploaded_asset_bytes", Impl->LastStats.UploadedAssetBytes},
             {"gpu_frame_time_ms", Impl->RhiDevice.GetLastGpuFrameTimeMs()},
             {"toon_instances", Impl->LastStats.ToonInstances},
             {"outline_instances", Impl->LastStats.OutlineInstances},
             {"hair_stencil_instances", Impl->LastStats.HairStencilInstances},
             {"see_through_draws", Impl->LastStats.SeeThroughDraws},
             {"bloom_mips_rendered", Impl->LastStats.BloomMipsRendered},
             {"bloom_diffusion_mips_rendered", Impl->LastStats.BloomDiffusionMipsRendered},
             {"depth_prepass_rendered", Impl->LastStats.DepthPrepassRendered},
             {"screen_occlusion_rendered", Impl->LastStats.ScreenOcclusionRendered},
             {"screen_reflections_rendered", Impl->LastStats.ScreenReflectionsRendered},
             {"depth_of_field_rendered", Impl->LastStats.DepthOfFieldRendered},
             {"motion_blur_rendered", Impl->LastStats.MotionBlurRendered},
             {"color_grading_applied", Impl->LastStats.ColorGradingApplied},
             {"local_lights", Impl->LastStats.LocalLights},
             {"local_shadow_tiles", Impl->LastStats.LocalShadowTiles},
             {"volumetric_froxels", Impl->LastStats.VolumetricFroxels},
             {"volumetric_beams", Impl->LastStats.VolumetricBeams},
             {"particles", Impl->LastStats.Particles},
             {"particle_emitters", Impl->LastStats.ParticleEmitters},
             {"reflection_probes", Impl->LastStats.ReflectionProbes},
             {"reflection_probe_captured", Impl->LastStats.ReflectionProbeCaptured},
             {"reflection_probe_captures", Impl->LastStats.ReflectionProbeCaptures},
             {"occlusion_culling_ran", Impl->LastStats.OcclusionCullingRan},
             {"occlusion_culled_instances", Impl->LastStats.OcclusionCulledInstances},
             {"occlusion_late_instances", Impl->LastStats.OcclusionLateInstances},
         }},
        {"toon",
         {
             {"ramp_atlas_revision", Impl->LookTextures.UploadedToonRampRevision},
             {"ramp_atlas_bindless", Impl->LookTextures.ToonRampAtlasBindless},
             {"matcap_bindless", Impl->LookTextures.ToonMatCapBindless},
             {"prepass_target_valid", Impl->Targets.PrepassDepth.IsValid()},
             {"color_lut_size", Impl->LookTextures.UploadedLutSize},
             {"bloom_mip_capacity", Impl->Targets.BloomChain.MipCount},
         }},
        {"gpu_asset_cache", Impl->AssetCache.Inspect()},
        {"shader_compiler", Impl->Compiler.Inspect()},
        {"render_graph", Impl->Graph.Inspect()},
        {"rhi_device", Impl->RhiDevice.Inspect()},
    };
}

}  // namespace plana::render
