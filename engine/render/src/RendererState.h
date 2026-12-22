#pragma once

#include "RendererStateTypes.h"

namespace plana::render {

struct Renderer::ImplState {
    [[nodiscard]] static SkyCubeSizes GradientSkyCubes(u32 Resolution) {
        const u32 SkyDimension = std::clamp(Resolution, 64u, 1024u);
        return {.SkyDimension = SkyDimension, .SkyMips = 4, .PrefilterDimension = SkyDimension / 2u};
    }
    [[nodiscard]] static SkyCubeSizes PanoramaSkyCubes(u32 Resolution) {
        const u32 SkyDimension = std::clamp(Resolution, 256u, 2048u);
        const auto SkyMips = static_cast<u32>(std::bit_width(SkyDimension / 8u));
        return {.SkyDimension = SkyDimension, .SkyMips = SkyMips, .PrefilterDimension = SkyDimension / 4u};
    }

    RendererConfig Config{};
    asset::AssetManager* Assets = nullptr;
    rhi::Device RhiDevice;
    ShaderLoader ShaderFiles;
    PipelineRegistry PipelineRecipes;
    RendererShaders Shaders;
    RendererPipelines Pipelines;
    std::map<std::string, CustomSurfacePipelineSet, std::less<>> CustomSurfacePipelines;
    u64 ShaderReloadAttempts = 0;
    u64 ShaderReloadsApplied = 0;
    bool LastShaderReloadOk = true;
    std::string LastShaderReloadDiagnostics;
    GpuAssetCache AssetCache;
    RenderGraph Graph;

    u32 TargetWidth = 0;
    u32 TargetHeight = 0;
    u32 ViewportWidth = 0;
    u32 ViewportHeight = 0;
    u32 RequestedViewportWidth = 0;
    u32 RequestedViewportHeight = 0;
    bool ViewportCompositionMode = false;

    ReflectionProbeState Probes{};

    std::array<rhi::SamplerHandle, 16> MaterialSamplers{};
    rhi::SamplerHandle LinearClampSampler{};
    rhi::SamplerHandle NearestClampSampler{};
    rhi::SamplerHandle ShadowCompareSampler{};

    u64 SelectedEntityId = 0;

    OcclusionCullState Occlusion{};

    ParticleGpuState Particles{};

    RenderTargetState Targets{};

    LookTextureState LookTextures{};

    IblState Ibl{};

    ShadowState Shadows{};

    FrameBufferState FrameBuffers{};

    LightClusterState LightClusters{};

    DecalState Decals{};

    VolumetricFogState VolumetricFog{};

    ProbeGiState ProbeGi{};
    RaySceneState RayScene{};

    AutoExposureState AutoExposure{};

    OverlayState Overlay{};

    CameraHistoryState CameraHistory{};

    [[nodiscard]] u64 TemporalFrame() const noexcept {
        return RenderedFrames - CameraHistory.TemporalSequenceStart;
    }

    void ApplyCameraCutIfNeeded() {
        const u64 Key = ActiveScene.CameraCutKey;
        if (Key == CameraHistory.LastCameraCutKey) {
            return;
        }
        CameraHistory.LastCameraCutKey = Key;
        if (RenderedFrames > 0) {
            ++CameraHistory.CameraCuts;
        }
        CameraHistory.HasPreviousCamera = false;
        Targets.TaaHistoryValid = false;
        VolumetricFog.FogHistoryValid = false;
        AutoExposure.ExposureInitialized = false;
        CameraHistory.TemporalSequenceStart = RenderedFrames;
    }

    RenderScene ActiveScene{};
    RenderFrameStats LastStats{};
    u64 RenderedFrames = 0;
    bool LastFrameCaptured = false;
    bool Initialized = false;

    void UnregisterAndDestroyTexture(rhi::TextureHandle& Texture, u32& BindlessSlot) {
        if (BindlessSlot != rhi::Device::InvalidBindlessIndex) {
            RhiDevice.UnregisterBindlessTexture(BindlessSlot);
            BindlessSlot = rhi::Device::InvalidBindlessIndex;
        }
        if (Texture.IsValid()) {
            RhiDevice.DestroyTexture(Texture);
            Texture = {};
        }
    }

    void DestroyBloomChain(BloomChainTargets& Chain) {
        for (u32 Index = 0; Index < MaxBloomMips; ++Index) {
            UnregisterAndDestroyTexture(Chain.Down[Index], Chain.DownBindless[Index]);
            UnregisterAndDestroyTexture(Chain.Up[Index], Chain.UpBindless[Index]);
            Chain.DownStates[Index] = rhi::ResourceState::Undefined;
            Chain.UpStates[Index] = rhi::ResourceState::Undefined;
        }
        Chain.MipCount = 0;
    }

    void CreateBloomChain(BloomChainTargets& Chain, std::string_view DebugPrefix, u32 ViewWidth, u32 ViewHeight);

    void StoreBloomChainStates(BloomChainTargets& Chain, const BloomChainFrame& Frame) {
        for (u32 Level = 0; Level < Frame.LevelsUsed; ++Level) {
            Chain.DownStates[Level] = Graph.GetFinalTextureState(Frame.Down[Level]);
            Chain.UpStates[Level] = Graph.GetFinalTextureState(Frame.Up[Level]);
        }
    }

    [[nodiscard]] bool ReplaceLutTexture(
        rhi::TextureHandle& Texture,
        u32& BindlessSlot,
        u32 Width,
        u32 Height,
        const std::vector<u8>& PixelsRgba8,
        const char* DebugName
    );

    void UpdateToonRampAtlas(const RenderToonSettings& Toon);

    void EnsureToonMatCap();

    void EnsureTonyLut();

    [[nodiscard]] const CustomSurfacePipelineSet* ResolveCustomSurfacePipelines(std::string_view CustomShaderPath);
    void DestroyCustomSurfacePipelines();

    void UpdateColorLut(const RenderColorGradingSettings& Grading);

    [[nodiscard]] bool EnsureDebugLineBufferCapacity(usize NeededVertices);

    [[nodiscard]] bool EnsureOverlayBufferCapacity(usize NeededVertices, usize NeededIndices);

    [[nodiscard]] bool EnsureInstanceAndIndirectCapacity(usize NeededInstances);

    [[nodiscard]] bool EnsureBonePaletteCapacity(usize NeededMatrices);

    [[nodiscard]] bool EnsureActiveMorphCapacity(usize NeededChannels);

    [[nodiscard]] bool EnsureLocalShadowAtlas(u32 Resolution);

    [[nodiscard]] bool IsLightSphereInFrustum(u32 Index, const CameraData& Camera) const {
        const ViewShape Shape = Camera.ComputeViewShape();
        const f32 SecantX = std::sqrt(1.0f + (Shape.HalfSlope.x * Shape.HalfSlope.x));
        const f32 SecantY = std::sqrt(1.0f + (Shape.HalfSlope.y * Shape.HalfSlope.y));
        const LightClusterSphere& Sphere = LightClusters.CpuLightSpheres[Index];
        const f32 Depth = -Sphere.ViewCenter.z;
        const core::Vec2 Half = Shape.HalfExtentAt(Depth);
        return !(
            Depth + Sphere.Radius < Camera.NearPlane || Depth - Sphere.Radius > Camera.FarPlane ||
            std::abs(Sphere.ViewCenter.x) - Half.x > Sphere.Radius * SecantX ||
            std::abs(Sphere.ViewCenter.y) - Half.y > Sphere.Radius * SecantY
        );
    }

    void MarkBeamLights(const CameraData& Camera);

    [[nodiscard]] bool EnsureFogVolume(usize Cells);

    [[nodiscard]] f32 FogLightChange(const RenderVolumetricSettings& Fog);

    [[nodiscard]] bool PrepareVolumetrics(const CameraData& Camera, u32 RingSlot, u32 ViewW, u32 ViewH);

    [[nodiscard]] bool PrepareLocalShadows(const CameraData& Camera);

    [[nodiscard]] static core::Mat4 BuildLocalShadowViewProj(
        const RenderLocalLight& Light,
        const GpuLocalLight& Gpu,
        const LocalShadowTile& Tile
    );

    [[nodiscard]] bool PrepareLocalLights(const CameraData& Camera, u32 RingSlot, GpuSceneGlobals& Globals);
    [[nodiscard]] bool PrepareDecals(const CameraData& Camera, u32 RingSlot, GpuSceneGlobals& Globals);

    [[nodiscard]] bool PrepareParticles(const CameraData& Camera, u32 RingSlot);
    void ReadParticleLiveCounts(u32 RingSlot);
    [[nodiscard]] bool LayOutParticleSlots();
    [[nodiscard]] bool EnsureParticleBuffers(u32 SlotCapacity, u32 SortCount);
    [[nodiscard]] bool EnsureParticleRibbonBuffer();
    void BuildParticleEmitters(const CameraData& Camera, bool Simulate, u32 RingSlot);
    [[nodiscard]] u32 ResolveParticleTexture(const std::string& TexturePath);
    [[nodiscard]] core::Vec4 MakeCookieRightAndTexture(const RenderLocalLight& Light, const core::Vec3& Direction);
    [[nodiscard]] f32 ResolveLightTextureSlot(const std::string& TexturePath);

    [[nodiscard]] bool EnsureShadowMapArray(u32 DesiredResolution);

    void DestroyViewportTargets();
    void CreateViewportPrepassTargets(u32 NewViewW, u32 NewViewH);
    [[nodiscard]] bool RecreateViewportTargets(u32 NewViewW, u32 NewViewH);

    [[nodiscard]] bool RecreateRenderTargets(u32 NewWidth, u32 NewHeight);

    void BakeIblEnvironmentIfNeeded(const core::Vec3& SafeSunDirection, const RenderEnvironmentSettings& Environment);
    void DestroyReflectionProbeTextures();
    [[nodiscard]] bool EnsureReflectionProbeTargets(u32 Resolution);

    [[nodiscard]] bool EnsureReflectionProbeSlotTextures(ReflectionProbeSlot& Slot);

    void UpdateReflectionProbeContentRevision(const core::Vec3& SafeSun);

    void PrepareReflectionProbes(
        const CameraData& Camera,
        u32 RingSlot,
        const core::Vec3& SafeSun,
        GpuSceneGlobals& Globals
    );

    void PlanReflectionProbeCapture(const CameraData& Camera, u32 SlotIndex, const core::Vec3& Center);

    void UploadReflectionProbeFaceGlobals(u32 RingSlot, const GpuSceneGlobals& MainGlobals);

    [[nodiscard]] bool EnsureGpuStorageBuffer(
        rhi::BufferHandle& Buffer,
        u32& Bindless,
        usize SizeBytes,
        const char* Name
    );

    void AppendObjectInstances(
        FrameState& F,
        usize ObjectIndex,
        const core::WorldPosition64& EffectivePreviousCameraOrigin,
        const std::array<core::Vec4, 6>& PreparedFrustumPlanes,
        std::vector<GpuSubmeshDrawSlice>& SubmeshSlices
    );
    [[nodiscard]] bool ResolveObjectSlices(const RenderObject& Object, std::vector<GpuSubmeshDrawSlice>& SubmeshSlices);
    [[nodiscard]] ActiveMorphRange AppendObjectMorphChannels(
        FrameState& F,
        const RenderObject& Object,
        u32 MeshMorphTargetCount
    );
    void AppendSliceDrawItems(
        FrameState& F,
        const RenderObject& Object,
        const GpuSubmeshDrawSlice& Slice,
        const GpuInstanceData& Instance,
        u32 InstanceIndex,
        u64 TieKey,
        bool DrawSeeThrough,
        const std::array<core::Vec4, 6>& PreparedFrustumPlanes
    );
    void CreateSharedSamplers();
    [[nodiscard]] rhi::SamplerHandle EnsureMaterialSampler(u32 MaxAnisotropy);
    [[nodiscard]] bool CreateIblTextures();
    [[nodiscard]] bool CreateSkyCubes(const SkyCubeSizes& Sizes);
    [[nodiscard]] bool CreateFrameRingBuffers();
    [[nodiscard]] bool CreateAutoExposureBuffers();
    [[nodiscard]] bool EnsureCasterMap(CasterMap& Map, u32 Resolution);
    [[nodiscard]] bool NeedsLocalCasterMap() const;
    [[nodiscard]] core::Result<void> LoadShadersAndPipelines();

    void ResizeSwapchainTargetsIfNeeded();
    void ResizeViewportTargetsIfNeeded();
    void SetUpFrameView(FrameState& F);
    void BeginFrameGraph(FrameState& F);
    void AddFramePasses(FrameState& F);
    void StoreFinalResourceStates(const FrameState& F);

    [[nodiscard]] bool PreparePbrFrame(FrameState& F);
    [[nodiscard]] bool PrepareDebugLinesAndOverlay(FrameState& F);
    void UploadDebugLinesAndOverlay(FrameState& F);
    void UploadInstanceBuffers(const FrameState& F);
    void PopulateToonSceneGlobals(const FrameState& F, f32 PixelScale, GpuSceneGlobals& Globals) const;
    [[nodiscard]] bool UploadPbrFrameData(FrameState& F);
    void ImportPbrResources(FrameState& F);
    void AddCullPasses(FrameState& F);
    void AddShadowPasses(FrameState& F);

    void AddReflectionProbeCapturePasses(FrameState& F);

    void AddReflectionProbeFilterPasses(FrameState& F);

    void StoreReflectionProbeStates(const FrameState& F);

    void PrepareOcclusionCulling(FrameState& F);

    void AddOcclusionCullEarlyPass(FrameState& F);

    void AddOcclusionCullLatePasses(FrameState& F);
    void AddToonHairDepthPass(FrameState& F);
    void AddPrepassAndOcclusionPasses(FrameState& F);
    [[nodiscard]] PrepassPipelineSet SelectPrepassPipelines(const FrameState& F) const;
    void AddScreenReflectionPasses(FrameState& F);
    [[nodiscard]] bool EnsureScreenReflectionTargets(u32 Width, u32 Height);
    void DestroyScreenReflectionTargets();
    [[nodiscard]] bool PrepareRayScene(const FrameState& F);
    [[nodiscard]] bool EnsureRaySceneTopLevel(u32 InstanceCount);
    [[nodiscard]] rhi::AccelerationStructureHandle FindOrCreateBottomLevel(const RayMeshSlice& Slice);
    void ReleaseBottomLevels();
    void AddRayScenePass();
    [[nodiscard]] bool WantsProbeGi(const FrameState& F) const;
    [[nodiscard]] bool PrepareProbeGi(FrameState& F, GpuSceneGlobals& Globals);
    [[nodiscard]] bool EnsureProbeGiBuffer(ProbeGiBuffer& Target, usize SizeBytes, const char* Name);
    [[nodiscard]] bool EnsureProbeGiAtlas(
        ProbeGiAtlas& Atlas,
        u32 Rows,
        u32 TexelsPerProbe,
        rhi::Format PixelFormat,
        const char* Name
    );
    void AddProbeGiPasses(FrameState& F);
    void AddOpaquePass(FrameState& F);
    void DrawIndirectView(
        rhi::CommandList& PassCommand,
        const IndirectViewDraws& Draws,
        rhi::GraphicsPipelineHandle Pipeline,
        const PbrPushConstants& Push,
        u32 ViewSlot
    );
    void AddOutlineAndSeeThroughPasses(FrameState& F);
    void AddVolumetricFogPasses(FrameState& F);
    void OrderTransparentRuns(FrameState& F);
    void AddTransparentAndParticlePasses(FrameState& F);
    void AddParticleSimulatePass(FrameState& F);
    void AppendParticleMeshInstances(FrameState& F);
    void HideIdleParticleMeshInstances(FrameState& F);
    void AddParticleStepPasses(FrameState& F);
    [[nodiscard]] ParticleSimulatePushConstants MakeParticleSimulatePush(const FrameState& F) const;
    void AddTransparentSurfacePass(FrameState& F, const std::vector<TransparentDrawItem>& Draws);
    void AddParticleRefractionPass(FrameState& F);
    void AddParticleDrawPass(FrameState& F, u32 Run, bool FirstParticlePass);
    void AddTaaAndDofPasses(FrameState& F);
    void AddMotionBlurPass(FrameState& F);
    void AddLocalExposurePasses(FrameState& F);
    void AddExposureAndBloomPasses(FrameState& F);
    void AddBloomChainPasses(
        FrameState& F,
        const BloomChainTargets& Chain,
        BloomChainFrame& Frame,
        const BloomChainRun& Run
    );
    void AddToneMapPasses(FrameState& F);
    void AddSelectionOutlinePass(FrameState& F);
    void AddDebugLinePass(FrameState& F);
    void MergeUiDrawLayers();
    void AddOverlayCompositionPass(FrameState& F);
    void DrawUiCommands(
        rhi::CommandList& PassCommand,
        std::span<const core::UiDrawCommand> Commands,
        core::Vec2 DisplaySize,
        u32 OutW,
        u32 OutH,
        u64 UploadedIndexCount
    );
    void DeclarePbrGeometryReads(const FrameState& F, RenderGraph::PassBuilder& Builder) const;
    void ReadProbeGi(const FrameState& F, RenderGraph::PassBuilder& Builder) const;
};

}  // namespace plana::render
