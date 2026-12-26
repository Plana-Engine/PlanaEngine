#include "plana/render/Renderer.h"

#include <algorithm>

#include "RendererState.h"
#include "plana/render/LocalLightOrder.h"
#include "plana/render/ProbeGiPlan.h"

namespace plana::render {

Renderer::Renderer()
    : Impl(std::make_unique<ImplState>(RendererConfig{})) {}

Renderer::~Renderer() {
    Shutdown();
}

core::Result<void> Renderer::Initialize(const RendererConfig& Config) {
    if (Impl->Initialized) {
        return {};
    }

    Impl = std::make_unique<ImplState>(Config);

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

    if (!Impl->CreateInitialGpuResources(core::UVec2{InitialWidth, InitialHeight})) {
        Shutdown();
        return core::Fail(core::ErrorCode::DeviceLost, "the render targets or the GPU buffers were not created");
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
    Impl->RhiDevice.WaitIdle();
    Impl->DestroySurfaceVariants();
    Impl->AssetCache.Shutdown();
    Impl->Graph.Reset();
    Impl->ShaderFiles.Shutdown();
    // The device frees every GPU object that is left, so the handles only have to be forgotten.
    Impl->RhiDevice.Shutdown();
    Impl = std::make_unique<ImplState>(RendererConfig{});
}

bool Renderer::IsInitialized() const noexcept {
    return Impl->Initialized;
}

GpuAssetCache& Renderer::GetGpuAssetCache() noexcept {
    return Impl->AssetCache;
}

void Renderer::SetRenderScene(RenderScene Scene) {
    const u32 ViewW = Impl->ViewportCompositionMode ? Impl->ViewportWidth : Impl->TargetWidth;
    const u32 ViewH = Impl->ViewportCompositionMode ? Impl->ViewportHeight : Impl->TargetHeight;
    if (ViewH > 0 && Scene.Camera.AspectRatio <= 0.0f) {
        Scene.Camera.AspectRatio = static_cast<f32>(ViewW) / static_cast<f32>(ViewH);
    }
    SortLocalLightsByKind(Scene);
    Impl->ActiveScene = std::move(Scene);
}

const CameraData& Renderer::GetRenderCamera() const noexcept {
    return Impl->ActiveScene.Camera;
}

const std::vector<RenderParticleLiveCount>& Renderer::GetParticleLiveCounts() const noexcept {
    return Impl->Particles.LiveCounts;
}

void Renderer::SetUiDrawList(UiDrawLayer Layer, core::UiDrawList DrawList) {
    Impl->Overlay.NextLists[static_cast<usize>(Layer)] = std::move(DrawList);
}

u32 Renderer::CreateUiTexture(u32 Width, u32 Height) {
    const std::vector<std::byte> Blank(static_cast<usize>(Width) * Height);
    return Impl->AddUiTexture(core::UVec2{Width, Height}, rhi::Format::R8Unorm, Blank, "UiTexture")
        .value_or(core::UiNoTexture);
}

bool Renderer::UploadUiTexture(u32 BindlessTextureIndex, std::span<const u8> Pixels) {
    const UiTexture* Texture = Impl->FindUiTexture(BindlessTextureIndex);
    return Texture != nullptr && Pixels.size() == Texture->SizeBytes &&
        Impl->RhiDevice
            .UploadTextureData(Texture->Gpu.Texture, Pixels.data(), Pixels.size(), rhi::ResourceState::ShaderRead);
}

void Renderer::DestroyUiTexture(u32 BindlessTextureIndex) {
    std::erase_if(Impl->Overlay.UiTextures, [&](UiTexture& Texture) {
        const bool Matches = Texture.Gpu.BindlessIndex == BindlessTextureIndex;
        if (Matches) {
            DestroySampledTexture(Impl->RhiDevice, Texture.Gpu);
        }
        return Matches;
    });
}

std::optional<UiImageTextureInfo> Renderer::ResolveUiImage(std::string_view CookedTextureKey) {
    if (Impl->Assets == nullptr) {
        return std::nullopt;
    }
    auto Found = Impl->Overlay.UiImages.find(CookedTextureKey);
    if (Found == Impl->Overlay.UiImages.end()) {
        Found = Impl->Overlay.UiImages.emplace(std::string(CookedTextureKey), UiImage{}).first;
    }
    UiImage& Image = Found->second;
    if (Image.Lease.HoldsSlot() && Impl->Assets->GetState(Image.Lease.Get()) == asset::AssetLoadState::Unloaded) {
        if (Image.Info.has_value()) {
            DestroyUiTexture(Image.Info->BindlessTextureIndex);
        }
        Image = UiImage{};
    }
    if (!Image.Info.has_value() && !Image.Failed) {
        core::Result<UiImageTextureInfo> Loaded = Impl->LoadUiImage(Found->first, Image);
        if (Loaded) {
            Image.Info = *Loaded;
        } else {
            Image.Failed = true;
            PLANA_LOG_WARN("UI image '{}' does not draw: {}", CookedTextureKey, Loaded.error().Message);
        }
    }
    return Image.Info;
}

void Renderer::SetViewportCompositionMode(bool Enabled) noexcept {
    Impl->ViewportCompositionMode = Enabled;
}

bool Renderer::IsViewportCompositionMode() const noexcept {
    return Impl->ViewportCompositionMode;
}

void Renderer::SetViewportSize(u32 Width, u32 Height) noexcept {
    Impl->RequestedViewportWidth = std::max(64u, Width);
    Impl->RequestedViewportHeight = std::max(64u, Height);
}

u32 Renderer::GetViewportWidth() const noexcept {
    if (Impl->ViewportCompositionMode) {
        return Impl->RequestedViewportWidth > 0 ? Impl->RequestedViewportWidth : Impl->ViewportWidth;
    }
    return Impl->TargetWidth;
}

u32 Renderer::GetViewportHeight() const noexcept {
    if (Impl->ViewportCompositionMode) {
        return Impl->RequestedViewportHeight > 0 ? Impl->RequestedViewportHeight : Impl->ViewportHeight;
    }
    return Impl->TargetHeight;
}

u32 Renderer::GetViewportBindlessTextureIndex() const noexcept {
    const RenderTargetState& Targets = Impl->Targets;
    return (Impl->ViewportCompositionMode ? Targets.ViewportColor : Targets.SceneColor).GetIndexForGpuTable();
}

void Renderer::SetSelectedEntityIds(std::vector<u64> EntityIds) {
    std::ranges::sort(EntityIds);
    Impl->SelectedEntityIds = std::move(EntityIds);
}

core::Result<FrameDraw> Renderer::RenderFrame(bool CaptureFrame, CaptureSource Source) {
    PLANA_PROFILE_SCOPE("Renderer::RenderFrame");
    if (!IsInitialized()) {
        return core::Fail(core::ErrorCode::Internal, "the renderer is not initialized");
    }
    Impl->LastFrameCaptured = false;

    FrameState F{};
    F.DoCapture = CaptureFrame || Impl->Config.EnableReadback;

    Impl->ResizeSwapchainTargetsIfNeeded();
    Impl->ResizeViewportTargetsIfNeeded();
    Impl->ApplyCameraCutIfNeeded();

    F.SafeSun = (glm::dot(Impl->ActiveScene.SunDirection, Impl->ActiveScene.SunDirection) > 1e-8f)
        ? glm::normalize(Impl->ActiveScene.SunDirection)
        : core::Axis::Up;
    F.ToonConfig = Impl->ActiveScene.Toon;
    Impl->SetUpFrameView(F);
    if (!Impl->PreparePbrFrame(F)) {
        return core::Fail(core::ErrorCode::DeviceLost, "the GPU buffers of the scene were not created");
    }

    rhi::CommandList Command;
    core::Result<rhi::FrameStart> Start = Impl->RhiDevice.BeginFrame(Command);
    if (!Start) {
        return core::Fail(std::move(Start).error());
    }
    if (*Start == rhi::FrameStart::Skipped) {
        return FrameDraw::Skipped;
    }
    // BeginFrame can recreate the swapchain in a new size.
    Impl->ResizeSwapchainTargetsIfNeeded();
    Impl->SetUpFrameView(F);

    PLANA_PROFILE_SCOPE("Renderer::RecordFrame");
    // A viewport larger than the window does not fit the readback buffer.
    F.CaptureViewport = Source == CaptureSource::Viewport && Impl->ViewportCompositionMode &&
        Impl->ViewportWidth <= Impl->TargetWidth && Impl->ViewportHeight <= Impl->TargetHeight;
    F.RingSlot = Impl->RhiDevice.GetCurrentFrameSlot() % FrameRingSlots;
    if (!Impl->UploadDebugLines(F) || !Impl->UploadUiDrawLists(F) || !Impl->UploadPbrFrameData(F)) {
        Impl->RhiDevice.CancelFrame();
        return core::Fail(core::ErrorCode::DeviceLost, "the frame's data was not uploaded to the GPU");
    }

    Impl->BeginFrameGraph(F);
    Impl->AddFramePasses(F);
    if (!Impl->Graph.Compile()) {
        Impl->RhiDevice.CancelFrame();
        return core::Fail(core::ErrorCode::Internal, "the render graph did not compile");
    }
    Impl->Graph.Execute(Command, Impl->RhiDevice);

    if (core::Result<void> Ended = Impl->RhiDevice.EndFrame(Command); !Ended) {
        return core::Fail(std::move(Ended).error());
    }

    if (F.DoCapture) {
        Impl->RhiDevice.WaitIdle();
    }
    Impl->LastFrameCaptured = F.DoCapture;
    Impl->CapturedWidth = F.CaptureViewport ? Impl->ViewportWidth : Impl->TargetWidth;
    Impl->CapturedHeight = F.CaptureViewport ? Impl->ViewportHeight : Impl->TargetHeight;
    ++Impl->RenderedFrames;
    return FrameDraw::Drawn;
}

bool Renderer::ReadLastFrameImage(ImageRgba8& OutImage) {
    OutImage = ImageRgba8{};
    if (!IsInitialized()) {
        return false;
    }

    if (!Impl->LastFrameCaptured) {
        if (const core::Result<FrameDraw> Frame = RenderFrame(true); !Frame || *Frame == FrameDraw::Skipped) {
            return false;
        }
    }

    const usize ByteCount = static_cast<usize>(Impl->CapturedWidth) * static_cast<usize>(Impl->CapturedHeight) * 4ULL;
    OutImage.Width = Impl->CapturedWidth;
    OutImage.Height = Impl->CapturedHeight;
    OutImage.Pixels.resize(ByteCount);

    if (!Impl->RhiDevice
             .ReadbackBufferData(Impl->Targets.ReadbackBuffer.GetHandle(), OutImage.Pixels.data(), ByteCount)) {
        OutImage = ImageRgba8{};
        return false;
    }
    return OutImage.IsValid();
}

u32 Renderer::GetTargetWidth() const noexcept {
    return Impl->TargetWidth;
}

u32 Renderer::GetTargetHeight() const noexcept {
    return Impl->TargetHeight;
}

const RenderFrameStats& Renderer::GetLastFrameStats() const noexcept {
    return Impl->LastStats;
}

u32 Renderer::CountSettleFrames() const noexcept {
    constexpr u32 AntiAliasingJitterFrames = 8;
    if (!Impl->ProbeGi.Active) {
        return AntiAliasingJitterFrames;
    }
    const RenderGiSettings& Gi = Impl->ActiveScene.PostProcess.Gi;
    return std::max(
        AntiAliasingJitterFrames,
        CountGiSettleFrames(Impl->ProbeGi.TotalProbes, Gi.ProbesPerFrame, Gi.HistoryWeight)
    );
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
        Built = Impl->PipelineRecipes.CreatePipelines(Impl->RhiDevice, FreshShaders, FreshPipelines);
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

    Impl->DestroySurfaceVariants();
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
    const core::Vec4 Splits = Impl->Shadows.LastCascadeSplits;
    return core::Json{
        {"Subsystem", "plana::render::Renderer"},
        {"Initialized", Impl->Initialized},
        {"TargetWidth", Impl->TargetWidth},
        {"TargetHeight", Impl->TargetHeight},
        {"ViewportWidth", GetViewportWidth()},
        {"ViewportHeight", GetViewportHeight()},
        {"ViewportCompositionMode", Impl->ViewportCompositionMode},
        {"RenderedFrames", Impl->RenderedFrames},
        {"CameraCuts", Impl->CameraHistory.CameraCuts},
        {"CsmSplitDistancesM", std::array{Splits.x, Splits.y, Splits.z, Splits.w}},
        {"ShadowMapResolution", Impl->Shadows.ShadowMapResolution},
        {"IblBaked", Impl->Ibl.BakedFrom.has_value()},
        {"Exposure",
         {
             {"CameraEv100", Impl->ActiveScene.PostProcess.CameraExposureEv100},
             {"CompensationEv", Impl->ActiveScene.PostProcess.ExposureCompensationEv},
             {"AutoExposureEnabled", Impl->ActiveScene.PostProcess.AutoExposureEnabled},
             {"AutoMinCompensationEv", Impl->ActiveScene.PostProcess.AutoExposureMinCompensationEv},
             {"AutoMaxCompensationEv", Impl->ActiveScene.PostProcess.AutoExposureMaxCompensationEv},
             {"SunPreExposed", Impl->ActiveScene.Environment.SunIntensity},
             {"SkyPreExposed", Impl->ActiveScene.Environment.IblIntensity},
             {"ToneMapper", static_cast<u32>(Impl->ActiveScene.PostProcess.ToneMapper)},
             {"TonyLutLoaded", Impl->LookTextures.TonyLut.IsValid()},
         }},
        {"LocalLights",
         {
             {"LightCount", Impl->LastStats.LocalLights},
             {"ToonKeyLightIndex",
              Impl->LightClusters.LastToonKeyLightIndex == NoToonKeyLight
                  ? -1
                  : static_cast<i64>(Impl->LightClusters.LastToonKeyLightIndex)},
             {"ClusterGrid",
              {Impl->LightClusters.ClusterGrid.TilesX,
               Impl->LightClusters.ClusterGrid.TilesY,
               Impl->LightClusters.ClusterGrid.Slices}},
             {"NonEmptyClusters", Impl->LastStats.LightClustersNonEmpty},
             {"MaxLightsPerCluster", Impl->LastStats.MaxLightsPerCluster},
             {"AvgLightsPerNonEmptyCluster", Impl->LastStats.AverageLightsPerCluster},
             {"DroppedClusterEntries", Impl->LightClusters.LastClusterStats.DroppedIndices},
             {"ShadowAtlasTiles", Impl->LastStats.LocalShadowTiles},
             {"ShadowAtlasResolution", Impl->Shadows.LocalShadowAtlasResolution},
             {"ShadowTileSizes",
              [this]() {
                  core::Json Sizes = core::Json::MakeArray();
                  for (const LocalShadowView& View : Impl->Shadows.LocalShadowViews) {
                      Sizes.PushBack(View.Size);
                  }
                  return Sizes;
              }()},
         }},
        {"Volumetrics",
         {
             {"Enabled", Impl->VolumetricFog.FogActive},
             {"FroxelGrid",
              {Impl->VolumetricFog.CpuFogParams.GridX,
               Impl->VolumetricFog.CpuFogParams.GridY,
               Impl->VolumetricFog.CpuFogParams.GridZ}},
             {"Froxels", Impl->LastStats.VolumetricFroxels},
             {"Beams", Impl->LastStats.VolumetricBeams},
             {"SpotBeamsEnabled", Impl->ActiveScene.Volumetrics.SpotBeamsEnabled},
             {"BeamMethod", SpotBeamMethodName(Impl->ActiveScene.Volumetrics.BeamMethod)},
             {"TemporalHistory", Impl->VolumetricFog.CpuFogParams.LightScales.w > 0.5f},
             {"MaxDistanceM", Impl->VolumetricFog.CpuFogParams.DepthParams.y},
         }},
        {"ShaderHotReload",
         {
             {"ShaderDir", Impl->ShaderFiles.GetShaderDirectory().generic_string()},
             {"Attempts", Impl->ShaderReloadAttempts},
             {"Applied", Impl->ShaderReloadsApplied},
             {"LastResult", Impl->ShaderReloadAttempts == 0 ? "none" : (Impl->LastShaderReloadOk ? "ok" : "failed")},
             {"LastDiagnostics", Impl->LastShaderReloadDiagnostics},
             {"ShaderRecipes", Impl->PipelineRecipes.GetShaderRecipes().size()},
             {"PipelineRecipes", Impl->PipelineRecipes.GetPipelineRecipes().size()},
         }},
        {"LastFrameStats",
         {
             {"DrawCalls", Impl->LastStats.DrawCalls},
             {"InstancesSubmitted", Impl->LastStats.InstancesSubmitted},
             {"IndirectDrawMaxCount", Impl->LastStats.IndirectDrawMaxCount},
             {"ShadowCascadesRendered", Impl->LastStats.ShadowCascadesRendered},
             {"TrianglesSubmitted", Impl->LastStats.TrianglesSubmitted},
             {"DebugLinesSubmitted", Impl->LastStats.DebugLinesSubmitted},
             {"OverlayDrawCalls", Impl->LastStats.OverlayDrawCalls},
             {"UploadedAssetBytes", Impl->LastStats.UploadedAssetBytes},
             {"ToonInstances", Impl->LastStats.ToonInstances},
             {"OutlineInstances", Impl->LastStats.OutlineInstances},
             {"HairStencilInstances", Impl->LastStats.HairStencilInstances},
             {"SeeThroughDraws", Impl->LastStats.SeeThroughDraws},
             {"BloomMipsRendered", Impl->LastStats.BloomMipsRendered},
             {"BloomDiffusionMipsRendered", Impl->LastStats.BloomDiffusionMipsRendered},
             {"DepthPrepassRendered", Impl->LastStats.DepthPrepassRendered},
             {"HairDepthRendered", Impl->LastStats.HairDepthRendered},
             {"ScreenOcclusionRendered", Impl->LastStats.ScreenOcclusionRendered},
             {"ScreenReflectionsRendered", Impl->LastStats.ScreenReflectionsRendered},
             {"DepthOfFieldRendered", Impl->LastStats.DepthOfFieldRendered},
             {"MotionBlurRendered", Impl->LastStats.MotionBlurRendered},
             {"ColorGradingApplied", Impl->LastStats.ColorGradingApplied},
             {"LocalLights", Impl->LastStats.LocalLights},
             {"LocalShadowTiles", Impl->LastStats.LocalShadowTiles},
             {"VolumetricFroxels", Impl->LastStats.VolumetricFroxels},
             {"VolumetricBeams", Impl->LastStats.VolumetricBeams},
             {"ParticleSlots", Impl->LastStats.ParticleSlots},
             {"ParticleEmitters", Impl->LastStats.ParticleEmitters},
             {"ReflectionProbes", Impl->LastStats.ReflectionProbes},
             {"ReflectionProbeCaptured", Impl->LastStats.ReflectionProbeCaptured},
             {"ReflectionProbeCaptures", Impl->LastStats.ReflectionProbeCaptures},
             {"OcclusionCullingRan", Impl->LastStats.OcclusionCullingRan},
             {"OcclusionCulledInstances", Impl->LastStats.OcclusionCulledInstances},
             {"OcclusionLateInstances", Impl->LastStats.OcclusionLateInstances},
         }},
        {"Toon",
         {
             {"RampAtlasBakes", Impl->LookTextures.ToonRampBakeCount},
             {"RampAtlasBindless", Impl->LookTextures.ToonRampAtlas.BindlessIndex},
             {"MatCapBindless", Impl->LookTextures.ToonMatCap.BindlessIndex},
             {"PrepassTargetValid", Impl->Targets.PrepassDepth.IsValid()},
             {"HairDepthTargetValid", Impl->Targets.ToonHairDepth.IsValid()},
             {"ColorLutSize", Impl->LookTextures.UploadedLutSize},
             {"BloomMipCapacity", Impl->Targets.BloomChain.MipCount},
         }},
        {"GpuAssetCache", Impl->AssetCache.Inspect()},
        {"ShaderLoader", Impl->ShaderFiles.Inspect()},
        {"RenderGraph", Impl->Graph.Inspect()},
        {"RhiDevice", Impl->RhiDevice.Inspect()},
    };
}

}  // namespace plana::render
