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
        .SunDirection = Active.SunDirection,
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

    F.SafeSun = (glm::dot(Impl->ActiveScene.SunDirection, Impl->ActiveScene.SunDirection) > 1e-8f)
        ? glm::normalize(Impl->ActiveScene.SunDirection)
        : core::Axis::Up;
    F.ToonConfig = Impl->ActiveScene.Toon;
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

ShaderReloadResult Renderer::ReloadShaders() {
    ShaderReloadResult Result{};
    if (!Impl->Initialized) {
        Result.Diagnostics = "renderer is not initialized";
        return Result;
    }
    ++Impl->ShaderReloadAttempts;
    // They are made of the shaders that are replaced here.
    Impl->FinishCustomSurfaces();

    const std::vector<u64> PreviousCode = Impl->Shaders.CodeHashes;
    if (const core::Result<u32> Updated =
            Impl->PipelineRecipes.Update(Impl->RhiDevice, Impl->ShaderFiles, Impl->Shaders, Impl->Pipelines);
        !Updated) {
        Result.Diagnostics = Updated.error().Message;
    } else {
        Impl->LastShaderReloadPipelinesMade = *Updated;
        if (Impl->Shaders.CodeHashes != PreviousCode) {
            Impl->PipelineRecipes.DestroyPipelines(Impl->RhiDevice, Impl->DebugViewPipelines);
            Impl->DebugViewPipelinesReady.reset();
        }
        Result.Diagnostics = Impl->ReloadCustomSurfacePipelines();
        Impl->ProbeGi.ForgetSettledLight();
    }
    Result.Success = Result.Diagnostics.empty();
    Impl->LastShaderReloadOk = Result.Success;
    Impl->LastShaderReloadDiagnostics = Result.Diagnostics;
    if (!Result.Success) {
        PLANA_LOG_WARN("Shader Hot Reload failed; keeping the previous shaders");
        return Result;
    }
    ++Impl->ShaderReloadsApplied;
    PLANA_LOG_INFO("Shader Hot Reload applied");
    return Result;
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
        {"subsystem", "plana::render::Renderer"},
        {"initialized", Impl->Initialized},
        {"target_width", Impl->TargetWidth},
        {"target_height", Impl->TargetHeight},
        {"viewport_width", GetViewportWidth()},
        {"viewport_height", GetViewportHeight()},
        {"viewport_composition_mode", Impl->ViewportCompositionMode},
        {"rendered_frames", Impl->RenderedFrames},
        {"camera_cuts", Impl->CameraHistory.CameraCuts},
        {"csm_split_distances_m", std::array{Splits.x, Splits.y, Splits.z, Splits.w}},
        {"shadow_map_resolution", Impl->Shadows.ShadowMapResolution},
        {"ibl_baked", Impl->Ibl.BakedFrom.has_value()},
        {"sky_light_refreshes", Impl->Ibl.FinishedRefreshes},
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
             {"tony_lut_loaded", Impl->LookTextures.TonyLut.IsValid()},
         }},
        {"local_lights",
         {
             {"light_count", Impl->LastStats.LocalLights},
             {"toon_key_light_index",
              Impl->LightClusters.LastToonKeyLightIndex == NoToonKeyLight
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
             {"last_pipelines_made", Impl->LastShaderReloadPipelinesMade},
             {"shader_recipes", Impl->PipelineRecipes.GetShaderRecipes().size()},
             {"pipeline_recipes", Impl->PipelineRecipes.GetPipelineRecipes().size()},
             {"custom_surface_shaders", Impl->CustomSurfacePipelines[0].size()},
         }},
        {"last_frame_stats",
         {
             {"draw_calls", Impl->LastStats.DrawCalls},
             {"instances_submitted", Impl->LastStats.InstancesSubmitted},
             {"indirect_draw_max_count", Impl->LastStats.IndirectDrawMaxCount},
             {"shadow_cascades_rendered", Impl->LastStats.ShadowCascadesRendered},
             {"triangles_submitted", Impl->LastStats.TrianglesSubmitted},
             {"mesh_copies", Impl->LastStats.MeshCopies},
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
             {"particle_slots", Impl->LastStats.ParticleSlots},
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
             {"ramp_atlas_bindless", Impl->LookTextures.ToonRampAtlas.BindlessIndex},
             {"matcap_bindless", Impl->LookTextures.ToonMatCap.BindlessIndex},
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
