#include "plana/render/Renderer.h"

#include <algorithm>
#include <iterator>
#include <ranges>

#include "RendererState.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/FileUtility.h"
#include "plana/render/LocalLightOrder.h"
#include "plana/render/ProbeGiPlan.h"

namespace plana::render {

namespace {

constexpr u32 AntiAliasingJitterFrames = 8;
// Traced shadows and reflections are smooth after these.
constexpr u32 SmoothImageFrames = 32;

}  // namespace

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
    if (const std::string UserData = platform::VirtualFileSystem::GetUserDataDirectory("plana"); !UserData.empty()) {
        DeviceConfig.PipelineCacheFile = platform::Utf8ToPath(UserData) / "gpu_pipelines.cache";
    }

    if (core::Result<void> DeviceUp = Impl->RhiDevice.Initialize(DeviceConfig); !DeviceUp) {
        return core::Fail(std::move(DeviceUp).error().WithContext("Vulkan device"));
    }

    if (core::Result<void> ShadersFound = Impl->ShaderFiles.Initialize(Config.ShaderSearchDirectory, Config.Files);
        !ShadersFound) {
        Impl->RhiDevice.Shutdown();
        return core::Fail(std::move(ShadersFound).error().WithContext("shaders"));
    }

    Impl->CustomSurfaceLoader.Initialize(1);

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
    if (core::Result<u32> Built =
            Impl->PipelineRecipes.Update(Impl->RhiDevice, Impl->ShaderFiles, Impl->Shaders, Impl->Pipelines);
        !Built) {
        Shutdown();
        return core::Fail(std::move(Built).error());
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
    Impl->AssetCache.Shutdown();
    Impl->Graph.Reset();
    Impl->CustomSurfaceLoader.Shutdown();
    Impl->CustomSurfacesInWork.reset();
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

void Renderer::ClearRenderScene() {
    RenderScene& Active = Impl->ActiveScene;
    Active = RenderScene{
        .Camera = Active.Camera,
        .CameraCutKey = Active.CameraCutKey,
        .DirectionToSun = Active.DirectionToSun,
        .Environment = std::move(Active.Environment),
        .CameraExposure = Active.CameraExposure,
        .PostProcess = std::move(Active.PostProcess),
        .Toon = Active.Toon,
    };
}

bool Renderer::PrepareSceneAssets(const RenderScene& Scene) {
    PLANA_PROFILE_SCOPE("Renderer::PrepareSceneAssets");
    if (!IsInitialized() || Impl->Assets == nullptr) {
        return true;
    }
    Impl->AssetCache.BeginFrameUploads();
    Impl->ResolveSceneAssets(Scene);
    return !Impl->AssetCache.HasAssetsLeft();
}

bool Renderer::PrepareCustomSurfaces(std::span<const std::string> ShaderPaths) {
    PLANA_PROFILE_SCOPE("Renderer::PrepareCustomSurfaces");
    if (IsInitialized() && Impl->AdvanceCustomSurfaces()) {
        Impl->StartCustomSurfaces(ShaderPaths);
    }
    return Impl->CustomSurfacesInWork == nullptr;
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
    return (Impl->ViewportCompositionMode ? Targets.ViewportColor : Targets.WindowColor).GetIndexForGpuTable();
}

void Renderer::SetSelectedEntityIds(std::vector<u64> EntityIds) {
    std::ranges::sort(EntityIds);
    Impl->SelectedEntityIds = std::move(EntityIds);
}

void Renderer::RecaptureReflectionProbes() noexcept {
    ++Impl->Probes.ContentRevision;
}

core::Result<FrameDraw> Renderer::RenderFrame(bool CaptureFrame, CaptureSource Source) {
    const bool Capture = CaptureFrame || Impl->Config.EnableReadback;
    return DrawFrame(Capture, Source, Capture ? rhi::FramePurpose::Unseen : rhi::FramePurpose::ForWindow);
}

core::Result<FrameDraw> Renderer::DrawFrame(bool Capture, CaptureSource Source, rhi::FramePurpose Purpose) {
    PLANA_PROFILE_SCOPE("Renderer::RenderFrame");
    if (!IsInitialized()) {
        return core::Fail(core::ErrorCode::Internal, "the renderer is not initialized");
    }
    Impl->LastFrameCaptured = false;

    FrameState F{};
    F.DoCapture = Capture;

    Impl->ResizeSwapchainTargetsIfNeeded();
    Impl->ResizeViewportTargetsIfNeeded();
    Impl->ApplyCameraCutIfNeeded();

    F.DirectionToSun = (glm::dot(Impl->ActiveScene.DirectionToSun, Impl->ActiveScene.DirectionToSun) > 1e-8f)
        ? glm::normalize(Impl->ActiveScene.DirectionToSun)
        : core::Axis::Up;
    F.ToonSettings = Impl->ActiveScene.Toon;
    Impl->SetUpFrameView(F);
    if (!Impl->PreparePbrFrame(F)) {
        return core::Fail(core::ErrorCode::DeviceLost, "the GPU buffers of the scene were not created");
    }

    rhi::CommandList Command;
    core::Result<rhi::FrameStart> Start = Impl->RhiDevice.BeginFrame(Command, Purpose);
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
    if (!Impl->UploadDebugLines(F) || !Impl->UploadUiDrawLists(F) || !Impl->PrepareFrameGpuData(F)) {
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
    if (!IsInitialized() || !Impl->LastFrameCaptured) {
        return false;
    }

    const usize ByteCount = static_cast<usize>(Impl->CapturedWidth) * static_cast<usize>(Impl->CapturedHeight) * 4ULL;
    OutImage.Width = Impl->CapturedWidth;
    OutImage.Height = Impl->CapturedHeight;
    OutImage.Pixels.resize(ByteCount);

    if (!Impl->RhiDevice
             .ReadMappedBuffer(Impl->Targets.ReadbackBuffer.GetHandle(), OutImage.Pixels.data(), ByteCount)) {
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
    return std::max(AntiAliasingJitterFrames, Impl->CountGiFramesToSettle());
}

core::Result<void> Renderer::RenderUntilSettled() {
    ProbeGiState& Gi = Impl->ProbeGi;
    const auto Draw = [&](bool OnlyLight) -> core::Result<void> {
        Impl->DrawsOnlyLight = OnlyLight;
        const core::Result<FrameDraw> Frame =
            DrawFrame(Impl->Config.EnableReadback, CaptureSource::Window, rhi::FramePurpose::Unseen);
        Impl->DrawsOnlyLight = false;
        if (!Frame) {
            return core::Fail(Frame.error());
        }
        if (*Frame == FrameDraw::Skipped) {
            Gi.ForgetSettledLight();
        } else {
            Impl->CountSettledGiFrame();
        }
        return {};
    };
    // The first frame draws everything, as it also moves the particles and the water.
    if (core::Result<void> Drawn = Draw(false); !Drawn) {
        return Drawn;
    }
    u32 ImageFrames = 1;
    for (u32 Frames = 1; std::max(Frames, Gi.SettledFrames) + 1u < Impl->CountGiFramesToSettle(); ++Frames) {
        if (core::Result<void> Drawn = Draw(true); !Drawn) {
            return Drawn;
        }
        ImageFrames = 0;
    }
    if (ImageFrames == 0u) {
        Impl->CutCamera();
    }
    for (; ImageFrames + 1u < std::min(CountSettleFrames(), SmoothImageFrames); ++ImageFrames) {
        if (core::Result<void> Drawn = Draw(false); !Drawn) {
            return Drawn;
        }
    }
    return {};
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

core::Result<void> Renderer::ReloadShaders() {
    if (!Impl->Initialized) {
        return core::Fail(core::ErrorCode::Refused, "renderer is not initialized");
    }
    ++Impl->ShaderReloadAttempts;
    // They are made of the shaders that are replaced here.
    Impl->FinishCustomSurfaces();

    const std::vector<u64> PreviousCode = Impl->Shaders.CodeHashes;
    if (core::Result<u32> Updated =
            Impl->PipelineRecipes.Update(Impl->RhiDevice, Impl->ShaderFiles, Impl->Shaders, Impl->Pipelines);
        !Updated) {
        Impl->LastShaderReload = core::Fail(std::move(Updated).error());
    } else {
        Impl->LastShaderReloadPipelinesMade = *Updated;
        if (Impl->Shaders.CodeHashes != PreviousCode) {
            Impl->PipelineRecipes.DestroyPipelines(Impl->RhiDevice, Impl->DebugViewPipelines);
            Impl->DebugViewPipelinesReady.reset();
        }
        Impl->LastShaderReload = Impl->ReloadCustomSurfacePipelines();
        Impl->ProbeGi.ForgetSettledLight();
    }
    if (!Impl->LastShaderReload) {
        PLANA_LOG_WARN("Shader Hot Reload failed; keeping the previous shaders");
        return Impl->LastShaderReload;
    }
    ++Impl->ShaderReloadsApplied;
    PLANA_LOG_INFO("Shader Hot Reload applied");
    return {};
}

std::vector<std::string> Renderer::ListCustomSurfaceShaders() const {
    std::vector<std::string> Paths;
    for (const auto& Variants : Impl->CustomSurfacePipelines) {
        std::ranges::copy(Variants | std::views::keys, std::back_inserter(Paths));
    }
    return Paths;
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
        {"SkyLightRefreshes", Impl->Ibl.FinishedRefreshes},
        {"Exposure",
         {
             {"CameraEv100", Impl->ActiveScene.PostProcess.CameraExposureEv100},
             {"CompensationEv", Impl->ActiveScene.PostProcess.ExposureCompensationEv},
             {"AutoExposureEnabled", Impl->ActiveScene.PostProcess.AutoExposureEnabled},
             {"AutoMinCompensationEv", Impl->ActiveScene.PostProcess.AutoExposureMinCompensationEv},
             {"AutoMaxCompensationEv", Impl->ActiveScene.PostProcess.AutoExposureMaxCompensationEv},
             {"SunPreExposed", Impl->ActiveScene.Environment.SunIntensity},
             {"SkyPreExposed", Impl->ActiveScene.Environment.SkyIntensity},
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
             {"LastResult", Impl->ShaderReloadAttempts == 0 ? "none" : (Impl->LastShaderReload ? "ok" : "failed")},
             {"LastDiagnostics", Impl->LastShaderReload ? "" : Impl->LastShaderReload.error().Message},
             {"LastPipelinesMade", Impl->LastShaderReloadPipelinesMade},
             {"ShaderRecipes", Impl->PipelineRecipes.GetShaderRecipes().size()},
             {"PipelineRecipes", Impl->PipelineRecipes.GetPipelineRecipes().size()},
             {"CustomSurfaceShaders", Impl->CustomSurfacePipelines[0].size()},
         }},
        {"LastFrameStats",
         {
             {"DrawCalls", Impl->LastStats.DrawCalls},
             {"InstancesSubmitted", Impl->LastStats.InstancesSubmitted},
             {"IndirectDrawMaxCount", Impl->LastStats.IndirectDrawMaxCount},
             {"ShadowCascadesRendered", Impl->LastStats.ShadowCascadesRendered},
             {"TrianglesSubmitted", Impl->LastStats.TrianglesSubmitted},
             {"MeshCopies", Impl->LastStats.MeshCopies},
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
