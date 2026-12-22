#include "plana/render/Renderer.h"

#include <algorithm>

#include "RendererState.h"

namespace plana::render {

Renderer::Renderer()
    : Impl(std::make_unique<ImplState>()) {}

Renderer::~Renderer() {
    Shutdown();
}

core::Result<void> Renderer::Initialize(const RendererConfig& Config) {
    if (Impl->Initialized) {
        return {};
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
    Impl->Ibl.BakedSkyTexture = rhi::Device::InvalidBindlessIndex;
    Impl->AutoExposure.ExposureInitialized = false;

    rhi::DeviceConfig DeviceConfig{};
    DeviceConfig.ApplicationName = "PlanaEngine";
    DeviceConfig.EnableValidation = Config.EnableValidation;
    DeviceConfig.EnableSwapchain = Config.EnableSwapchain;
    DeviceConfig.EnableVSync = Config.EnableVSync;
    DeviceConfig.TargetPlatform = Config.TargetPlatform;

    if (core::Result<void> DeviceUp = Impl->RhiDevice.Initialize(DeviceConfig); !DeviceUp) {
        return core::Fail(std::move(DeviceUp).error().WithContext("Vulkan device"));
    }

    if (core::Result<void> ShadersFound = Impl->ShaderFiles.Initialize(Config.ShaderSearchDirectory, Config.Files);
        !ShadersFound) {
        Impl->RhiDevice.Shutdown();
        return core::Fail(std::move(ShadersFound).error().WithContext("shaders"));
    }

    Impl->CreateSharedSamplers();

    const u32 InitialWidth = (Config.EnableSwapchain && Impl->RhiDevice.GetSwapchainWidth() > 0)
        ? Impl->RhiDevice.GetSwapchainWidth()
        : std::max<u32>(1u, Config.Width);
    const u32 InitialHeight = (Config.EnableSwapchain && Impl->RhiDevice.GetSwapchainHeight() > 0)
        ? Impl->RhiDevice.GetSwapchainHeight()
        : std::max<u32>(1u, Config.Height);

    if (!Impl->RecreateRenderTargets(InitialWidth, InitialHeight) ||
        !Impl->EnsureShadowMapArray(Impl->Shadows.ShadowMapResolution) ||
        !Impl->AssetCache.Initialize(
            Impl->RhiDevice,
            Impl->EnsureMaterialSampler(RenderPostProcessSettings{}.TextureMaxAnisotropy)
        )) {
        Shutdown();
        return core::Fail(core::ErrorCode::DeviceLost, "the render targets or the GPU asset buffers were not created");
    }

    if (!Impl->CreateIblTextures() || !Impl->CreateFrameRingBuffers() || !Impl->CreateAutoExposureBuffers() ||
        !Impl->EnsureInstanceAndIndirectCapacity(InitialMaxInstances) ||
        !Impl->EnsureDebugLineBufferCapacity(InitialMaxDebugLineVertices) ||
        !Impl->EnsureOverlayBufferCapacity(InitialOverlayVertices, InitialOverlayIndices)) {
        Shutdown();
        return core::Fail(core::ErrorCode::DeviceLost, "the renderer's GPU buffers were not created");
    }
    if (core::Result<void> Built = Impl->LoadShadersAndPipelines(); !Built) {
        Shutdown();
        return Built;
    }

    Impl->Initialized = true;
    PLANA_LOG_INFO(
        "Initialized Renderer ({}x{}, swapchain={})",
        Impl->TargetWidth,
        Impl->TargetHeight,
        Config.EnableSwapchain
    );
    return {};
}

void Renderer::Shutdown() {
    if (!Impl) {
        return;
    }
    Impl->RhiDevice.WaitIdle();
    Impl->DestroyCustomSurfacePipelines();
    Impl->AssetCache.Shutdown();
    Impl->Graph.Reset();
    Impl->ShaderFiles.Shutdown();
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
    Impl->Targets.ParticleRefractionShift = {};
    Impl->Targets.RefractedHdrColor = {};
    Impl->Targets.TaaHistory = {};
    Impl->Targets.PrepassDepth = {};
    Impl->Targets.ToonHairDepth = {};
    Impl->Targets.ToonHairDepthState = rhi::ResourceState::Undefined;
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
    Impl->Targets.ToonHairDepthBindless = rhi::Device::InvalidBindlessIndex;
    Impl->Targets.DofColorBindless = rhi::Device::InvalidBindlessIndex;
    Impl->Targets.MotionBlurColorBindless = rhi::Device::InvalidBindlessIndex;
    Impl->Targets.SceneDepthBindless = rhi::Device::InvalidBindlessIndex;
    Impl->Targets.ViewportDepthBindless = rhi::Device::InvalidBindlessIndex;
    Impl->LookTextures.ToonRampAtlasBindless = rhi::Device::InvalidBindlessIndex;
    Impl->LookTextures.ToonMatCapBindless = rhi::Device::InvalidBindlessIndex;
    Impl->LookTextures.ColorLutBindless = rhi::Device::InvalidBindlessIndex;
    Impl->LookTextures.ToonRampBakeCount = 0;
    Impl->LookTextures.UploadedLutRevision = 0;
    Impl->LookTextures.UploadedLutSize = 0;
    Impl->Shadows.ShadowArrayTexture = {};
    Impl->Shadows.CascadeCasterMaps = {};
    Impl->Shadows.LocalCasterMap = {};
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
    Impl->Targets.ParticleRefractionShiftBindless = rhi::Device::InvalidBindlessIndex;
    Impl->Targets.RefractedHdrBindless = rhi::Device::InvalidBindlessIndex;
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
    Impl->Overlay.UiImages.clear();
    Impl->FrameBuffers.InstanceCapacity = 0;
    Impl->FrameBuffers.BonePaletteCapacity = 0;
    Impl->FrameBuffers.ActiveMorphCapacity = 0;
    Impl->FrameBuffers.ToneCurveRing.Reset();
    Impl->LightClusters.LocalLightRing.Reset();
    Impl->Shadows.LocalShadowRing.Reset();
    Impl->Shadows.LocalShadowAtlasTexture = {};
    Impl->Shadows.LocalShadowAtlasBindless = rhi::Device::InvalidBindlessIndex;
    Impl->Shadows.LocalShadowAtlasResolution = 0;
    Impl->Shadows.LocalShadowAtlasState = rhi::ResourceState::Undefined;
    Impl->Shadows.LocalShadowViews.clear();
    Impl->LightClusters.ClusterGridRing.Reset();
    Impl->LightClusters.ClusterIndexRing.Reset();
    Impl->Decals.DecalRing.Reset();
    Impl->Decals.ClusterGridRing.Reset();
    Impl->Decals.ClusterIndexRing.Reset();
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
    Impl->Probes = ReflectionProbeState{};
    Impl->Occlusion = OcclusionCullState{};
    Impl->Particles = ParticleGpuState{};
    Impl->ProbeGi = ProbeGiState{};
    Impl->Overlay.OverlayVertexCapacity = 0;
    Impl->Overlay.OverlayIndexCapacity = 0;
    Impl->Initialized = false;
}

bool Renderer::IsInitialized() const noexcept {
    return Impl && Impl->Initialized;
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
    for (const OverlayState::UiTexture& Entry : Impl->Overlay.UiTextures) {
        if (Entry.BindlessIndex == BindlessTextureIndex) {
            return Pixels.size() == Entry.SizeBytes &&
                Impl->RhiDevice
                    .UploadTextureData(Entry.Texture, Pixels.data(), Pixels.size(), rhi::ResourceState::ShaderRead);
        }
    }
    return false;
}

void Renderer::DestroyUiTexture(u32 BindlessTextureIndex) {
    auto& Textures = Impl->Overlay.UiTextures;
    const auto Found = std::ranges::find(Textures, BindlessTextureIndex, &OverlayState::UiTexture::BindlessIndex);
    if (Found == Textures.end()) {
        return;
    }
    Impl->RhiDevice.UnregisterBindlessTexture(Found->BindlessIndex);
    Impl->RhiDevice.DestroyTexture(Found->Texture);
    Textures.erase(Found);
}

std::optional<UiImageTextureInfo> Renderer::ResolveUiImage(std::string_view CookedTextureKey) {
    if (!Impl || Impl->Assets == nullptr) {
        return std::nullopt;
    }
    auto Found = Impl->Overlay.UiImages.find(CookedTextureKey);
    if (Found == Impl->Overlay.UiImages.end()) {
        Found = Impl->Overlay.UiImages.emplace(std::string(CookedTextureKey), OverlayState::UiImage{}).first;
    }
    OverlayState::UiImage& Entry = Found->second;
    if (Entry.Lease.IsValid() && Impl->Assets->GetTextureState(Entry.Lease.Get()) == asset::AssetLoadState::Unloaded) {
        if (Entry.Info.has_value()) {
            DestroyUiTexture(Entry.Info->BindlessTextureIndex);
        }
        Entry = OverlayState::UiImage{};
    }
    if (Entry.Info.has_value() || Entry.Failed) {
        return Entry.Info;
    }
    const auto Fail = [&](std::string_view Reason) -> std::optional<UiImageTextureInfo> {
        Entry.Failed = true;
        PLANA_LOG_WARN("UI image '{}' does not draw: {}", CookedTextureKey, Reason);
        return std::nullopt;
    };
    if (!Entry.Lease.IsValid()) {
        Entry.Lease = Impl->Assets->LoadTextureSync(Found->first);
    }
    const asset::TextureAssetPtr Cpu = Impl->Assets->GetTexture(Entry.Lease.Get());
    if (!Cpu) {
        return Fail("no cooked texture has this key");
    }
    const auto Top = std::ranges::find_if(Cpu->Mips, [](const asset::TextureMipPayload& Mip) {
        return Mip.MipLevel == 0 && Mip.ArrayLayer == 0;
    });
    rhi::Format StoredFormat = rhi::Format::Undefined;
    switch (Cpu->Header.PixelFormat) {
        case asset::CookedPixelFormat::RGBA8Unorm:
        case asset::CookedPixelFormat::RGBA8Srgb:
            StoredFormat = rhi::Format::RGBA8Unorm;
            break;
        case asset::CookedPixelFormat::BC7Unorm:
        case asset::CookedPixelFormat::BC7Srgb:
            StoredFormat = rhi::Format::BC7Unorm;
            break;
        case asset::CookedPixelFormat::Undefined:
        case asset::CookedPixelFormat::RG16Float:
        case asset::CookedPixelFormat::RGBA16Float:
        case asset::CookedPixelFormat::RGBA32Float:
        case asset::CookedPixelFormat::BC5Unorm:
            break;
    }
    if (StoredFormat == rhi::Format::Undefined || Cpu->Header.IsCubemap != 0 || Top == Cpu->Mips.end()) {
        return Fail("a UI image is a 2D RGBA8 or BC7 texture");
    }
    rhi::Device& Device = Impl->RhiDevice;
    const rhi::TextureHandle Texture = Device.CreateTexture(
        rhi::TextureDescription{
            .Width = Top->Width,
            .Height = Top->Height,
            .PixelFormat = StoredFormat,
            .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination,
            .DebugName = Found->first,
        }
    );
    if (!Texture.IsValid() ||
        !Device.UploadTextureData(Texture, Top->Pixels.data(), Top->Pixels.size(), rhi::ResourceState::ShaderRead)) {
        if (Texture.IsValid()) {
            Device.DestroyTexture(Texture);
        }
        return Fail("the GPU refused the texture");
    }
    const u32 BindlessIndex = Device.RegisterBindlessTexture(Texture, Impl->LinearClampSampler);
    Impl->Overlay.UiTextures.push_back(
        {.Texture = Texture, .BindlessIndex = BindlessIndex, .SizeBytes = Top->Pixels.size()}
    );
    Entry.Info = UiImageTextureInfo{
        .BindlessTextureIndex = BindlessIndex,
        .WidthPixels = Top->Width,
        .HeightPixels = Top->Height
    };
    return Entry.Info;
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

void Renderer::SetSelectedEntityIds(std::vector<u64> EntityIds) {
    if (Impl) {
        std::ranges::sort(EntityIds);
        Impl->SelectedEntityIds = std::move(EntityIds);
    }
}

bool Renderer::RenderFrame(bool CaptureFrame) {
    PLANA_PROFILE_SCOPE("Renderer::RenderFrame");
    if (!IsInitialized()) {
        return false;
    }

    FrameState F{};
    F.DoCapture = CaptureFrame || Impl->Config.EnableReadback;

    Impl->ResizeSwapchainTargetsIfNeeded();
    Impl->ResizeViewportTargetsIfNeeded();
    Impl->ApplyCameraCutIfNeeded();

    if (!Impl->PrepareDebugLinesAndOverlay(F)) {
        return false;
    }

    F.SafeSun = (glm::dot(Impl->ActiveScene.SunDirection, Impl->ActiveScene.SunDirection) > 1e-8f)
        ? glm::normalize(Impl->ActiveScene.SunDirection)
        : core::Axis::Up;
    F.ToonConfig = Impl->ActiveScene.Toon;
    if (!Impl->PreparePbrFrame(F)) {
        return false;
    }

    rhi::CommandList Command;
    if (!Impl->RhiDevice.BeginFrame(Command)) {
        return !F.DoCapture && Impl->Config.EnableSwapchain;
    }
    Impl->ResizeSwapchainTargetsIfNeeded();

    PLANA_PROFILE_SCOPE("Renderer::RecordFrame");
    Impl->SetUpFrameView(F);
    Impl->UploadDebugLinesAndOverlay(F);
    if (!Impl->UploadPbrFrameData(F)) {
        Impl->RhiDevice.CancelFrame();
        return false;
    }

    Impl->BeginFrameGraph(F);
    Impl->AddFramePasses(F);
    if (!Impl->Graph.Compile()) {
        Impl->RhiDevice.CancelFrame();
        return false;
    }
    Impl->Graph.Execute(Command, Impl->RhiDevice);
    Impl->StoreFinalResourceStates(F);

    if (!Impl->RhiDevice.EndFrame(Command)) {
        return false;
    }

    if (F.DoCapture) {
        Impl->RhiDevice.WaitIdle();
    }
    Impl->LastFrameCaptured = F.DoCapture;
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
    return Impl->ShaderFiles.GetShaderDirectory().string();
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
    core::Result<void> Built = Impl->PipelineRecipes.LoadShaders(Impl->RhiDevice, Impl->ShaderFiles, FreshShaders);
    if (Built) {
        Built = Impl->PipelineRecipes.CreatePipelines(Impl->RhiDevice, FreshShaders, FreshPipelines, &Impl->Pipelines);
    }
    if (!Built) {
        Result.Diagnostics = std::move(Built).error().Message;
        Impl->PipelineRecipes.DestroyPipelines(Impl->RhiDevice, FreshPipelines);
        Impl->PipelineRecipes.DestroyShaders(Impl->RhiDevice, FreshShaders);
        Impl->LastShaderReloadOk = false;
        Impl->LastShaderReloadDiagnostics = Result.Diagnostics;
        PLANA_LOG_WARN("Shader Hot Reload failed; keeping the previous shaders");
        return Result;
    }

    Impl->DestroyCustomSurfacePipelines();
    Impl->PipelineRecipes.DestroyPipelines(Impl->RhiDevice, Impl->Pipelines);
    Impl->PipelineRecipes.DestroyShaders(Impl->RhiDevice, Impl->Shaders);
    Impl->Shaders = FreshShaders;
    Impl->Pipelines = FreshPipelines;
    ++Impl->ShaderReloadsApplied;
    Impl->LastShaderReloadOk = true;
    Impl->LastShaderReloadDiagnostics.clear();
    PLANA_LOG_INFO("Shader Hot Reload applied ({} shaders)", Impl->PipelineRecipes.GetShaderRecipes().size());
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
                  for (const LocalShadowView& View : Impl->Shadows.LocalShadowViews) {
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
             {"shader_dir", Impl->ShaderFiles.GetShaderDirectory().generic_string()},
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
             {"toon_instances", Impl->LastStats.ToonInstances},
             {"outline_instances", Impl->LastStats.OutlineInstances},
             {"hair_stencil_instances", Impl->LastStats.HairStencilInstances},
             {"see_through_draws", Impl->LastStats.SeeThroughDraws},
             {"bloom_mips_rendered", Impl->LastStats.BloomMipsRendered},
             {"bloom_diffusion_mips_rendered", Impl->LastStats.BloomDiffusionMipsRendered},
             {"depth_prepass_rendered", Impl->LastStats.DepthPrepassRendered},
             {"hair_depth_rendered", Impl->LastStats.HairDepthRendered},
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
             {"ramp_atlas_bakes", Impl->LookTextures.ToonRampBakeCount},
             {"ramp_atlas_bindless", Impl->LookTextures.ToonRampAtlasBindless},
             {"matcap_bindless", Impl->LookTextures.ToonMatCapBindless},
             {"prepass_target_valid", Impl->Targets.PrepassDepth.IsValid()},
             {"hair_depth_target_valid", Impl->Targets.ToonHairDepth.IsValid()},
             {"color_lut_size", Impl->LookTextures.UploadedLutSize},
             {"bloom_mip_capacity", Impl->Targets.BloomChain.MipCount},
         }},
        {"gpu_asset_cache", Impl->AssetCache.Inspect()},
        {"shader_loader", Impl->ShaderFiles.Inspect()},
        {"render_graph", Impl->Graph.Inspect()},
        {"rhi_device", Impl->RhiDevice.Inspect()},
    };
}

}  // namespace plana::render
