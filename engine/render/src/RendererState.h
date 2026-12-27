#pragma once

#include <utility>

#include "RendererStateTypes.h"

namespace plana::render {

struct Renderer::ImplState {
    explicit ImplState(RendererConfig InConfig)
        : Config(std::move(InConfig)) {}

    const RendererConfig Config;
    asset::AssetManager* const Assets = Config.Assets;
    rhi::Device RhiDevice;
    ShaderLoader ShaderFiles;
    PipelineRegistry PipelineRecipes;
    RendererShaders Shaders;
    RendererPipelines Pipelines;
    // Only the surface pipelines, made when a debug view is first shown.
    RendererPipelines DebugViewPipelines;
    // Unset until then; false when they could not be made.
    std::optional<bool> DebugViewPipelinesReady;
    // By whether they have the debug views.
    std::array<CustomSurfacePipelineSets, 2> CustomSurfacePipelines;
    std::unique_ptr<CustomSurfaceLoad> CustomSurfacesInWork;
    // Its one thread lives as long as the renderer: a thread that has run Slang takes 20-40 ms to end.
    core::JobPool CustomSurfaceLoader;
    u64 ShaderReloadAttempts = 0;
    u64 ShaderReloadsApplied = 0;
    core::Result<void> LastShaderReload;
    u32 LastShaderReloadPipelinesMade = 0;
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

    std::vector<u64> SelectedEntityIds;

    OcclusionCullState Occlusion{};

    ParticleGpuState Particles{};

    WaterRippleState Ripples{};
    WindState Wind{};

    WeatherState Weather{};

    SeaState Sea{};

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

    DeformState Deform{};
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
        CutCamera();
    }

    void CutCamera() {
        if (RenderedFrames > 0) {
            ++CameraHistory.CameraCuts;
        }
        CameraHistory.HasPreviousCamera = false;
        Targets.TaaHistoryFrames = 0;
        VolumetricFog.FogHistoryValid = false;
        AutoExposure.ExposureInitialized = false;
        CameraHistory.TemporalSequenceStart = RenderedFrames;
    }

    RenderScene ActiveScene{};
    RenderFrameStats LastStats{};
    u64 RenderedFrames = 0;
    bool LastFrameCaptured = false;
    bool DrawsOnlyLight = false;
    u32 CapturedWidth = 0;
    u32 CapturedHeight = 0;
    bool Initialized = false;

    void DestroyBloomChain(BloomChainTargets& Chain) {
        for (u32 Index = 0; Index < MaxBloomMips; ++Index) {
            Chain.Down[Index].Destroy(RhiDevice);
            Chain.Up[Index].Destroy(RhiDevice);
        }
        Chain.MipCount = 0;
    }

    void CreateBloomChain(BloomChainTargets& Chain, std::string_view DebugPrefix, u32 ViewWidth, u32 ViewHeight);

    [[nodiscard]] bool ReplaceLookTexture(
        SampledTexture& Texture,
        core::UVec2 Size,
        const std::vector<u8>& PixelsRgba8,
        const char* DebugName
    );

    void UpdateToonRampAtlas(const RenderToonSettings& Toon);

    void EnsureToonMatCap();

    void EnsureTonyLut();
    [[nodiscard]] core::Result<SampledTexture> LoadTonyLut();
    [[nodiscard]] bool EnsureAreaLightTable();

    // The pipelines that draw surfaces in the visualization mode of the scene.
    [[nodiscard]] const RendererPipelines& SelectSurfacePipelines();
    const CustomSurfacePipelineSet* ResolveCustomSurfacePipelines(std::string_view ShaderPath);
    [[nodiscard]] bool ShowsDebugViews() const noexcept;
    // Starts those that have no pipelines yet. The ones started before have to be finished.
    void StartCustomSurfaces(std::span<const std::string> ShaderPaths);
    // Takes them as far as it goes without waiting. True once none is in work.
    [[nodiscard]] bool AdvanceCustomSurfaces();
    // Waits for them.
    void FinishCustomSurfaces();
    // Starts it, once the shaders are loaded.
    [[nodiscard]] CustomSurfacePipelineBuild& PipelineBuildOf(CustomSurfaceLoad& Load);
    void AddCustomSurface(
        CustomSurfacePipelineRequest& Request,
        const std::string& ShaderPath,
        bool HasDebugViews,
        std::span<const core::Result<LoadedShader>> Loaded
    );
    [[nodiscard]] CustomSurfacePipelineBuild StartCustomSurfacePipelines(CustomSurfacePipelineRequest Request);
    [[nodiscard]] CustomSurfacePipelineSets FinishCustomSurfacePipelines(CustomSurfacePipelineBuild Build);
    // Returns why shaders could not be reloaded; their previous pipelines go on drawing.
    [[nodiscard]] core::Result<void> ReloadCustomSurfacePipelines();
    void DestroyCustomSurfacePipelines(const CustomSurfacePipelineSet& Set);
    [[nodiscard]] rhi::GraphicsPipelineHandle OpaquePipelineOf(const FrameState& F, const ExplicitDraw& Draw);
    [[nodiscard]] rhi::GraphicsPipelineHandle TransparentPipelineOf(const FrameState& F, const ExplicitDraw& Draw);
    [[nodiscard]] rhi::GraphicsPipelineHandle GlassNormalRoughnessPipelineOf(const ExplicitDraw& Draw);

    void UpdateColorLut(const RenderColorGradingSettings& Grading);

    [[nodiscard]] bool EnsureInstanceAndIndirectCapacity(usize NeededInstances);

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

    void AppendProbeShadowTiles(const CameraData& Camera);

    void PlaceShadowViews(std::span<const LocalShadowTile> Tiles, std::vector<GpuLocalLight>& GpuLights);

    [[nodiscard]] static core::Mat4 BuildLocalShadowViewProj(
        const RenderLocalLight& Light,
        const GpuLocalLight& Gpu,
        const LocalShadowTile& Tile
    );

    void AppendLocalLight(const RenderLocalLight& Light, const CameraData& Camera, const core::Mat4& View);
    [[nodiscard]] bool UploadLocalShadows(u32 RingSlot, GpuSceneGlobals& Globals);
    [[nodiscard]] bool PlaceLocalLights(const CameraData& Camera);
    [[nodiscard]] bool PrepareLocalLights(const CameraData& Camera, u32 RingSlot, GpuSceneGlobals& Globals);
    // Uploads the banks of the rivers in the scene and forgets those of others.
    void UpdateRiverBanks();
    [[nodiscard]] bool PrepareDecals(const CameraData& Camera, u32 RingSlot, GpuSceneGlobals& Globals);

    [[nodiscard]] bool PrepareParticles(const CameraData& Camera, u32 RingSlot);
    void ReadParticleLiveCounts(u32 RingSlot);
    [[nodiscard]] bool LayOutParticleSlots();
    [[nodiscard]] bool EnsureParticleFrameBuffers();
    void BuildParticleEmitters(const CameraData& Camera, u32 RingSlot);
    void BuildParticleSteps(bool Simulate);
    [[nodiscard]] u32 ResolveParticleTexture(const std::string& TexturePath);
    [[nodiscard]] core::Vec4 MakeCookieRightAndTexture(const RenderLocalLight& Light, const core::Vec3& Direction);
    // One more than the bindless index, and 0 for no texture.
    [[nodiscard]] f32 ResolveTextureSlot(const std::string& TexturePath);

    [[nodiscard]] bool EnsureShadowMapArray(u32 DesiredResolution);

    [[nodiscard]] bool RecreateViewportTargets(u32 NewViewW, u32 NewViewH);

    [[nodiscard]] bool RecreateRenderTargets(u32 NewWidth, u32 NewHeight);

    [[nodiscard]] bool RecreateBakedTexture(SampledTexture& Texture, const rhi::TextureDescription& Description);
    [[nodiscard]] IblBakeInputs GatherIblBakeInputs(const core::Vec3& SafeSunDirection);
    // Draws the light of a changed sky a step per frame, or at once when no older sky is on the screen.
    void RefreshSkyLight(const core::Vec3& SafeSunDirection);
    [[nodiscard]] bool EnsureSkyCubes(SkyCubes& Cubes, const SkyCubeSizes& Sizes);
    void DrawSkyRefreshStep(rhi::CommandList& Command, const SkyCubes& Cubes, const SkyRefresh& Refresh);
    [[nodiscard]] bool IsAirVisible(const CameraData& Camera) const;
    [[nodiscard]] GpuClouds MakeClouds(
        const RenderEnvironmentSettings& Environment,
        const core::Vec3& DirectionToSun,
        u32 TowersBindless
    ) const;
    void BakeCloudNoiseIfNeeded(rhi::CommandList& Command);
    void BakeSkyTables(
        rhi::CommandList& Command,
        const IblBakeInputs& Inputs,
        const RenderSkyAtmosphereSettings& Atmosphere
    );
    void BakeSkyCube(rhi::CommandList& Command, const SkyCubes& Cubes, const IblBakeInputs& Inputs);
    void BakeIrradiance(rhi::CommandList& Command, const SkyCubes& Cubes, const IblBakeInputs& Inputs);
    void BakePrefilteredMip(rhi::CommandList& Command, const SkyCubes& Cubes, const IblBakeInputs& Inputs, u32 Mip);
    void BakeBrdfLut(rhi::CommandList& Command);

    void DestroyReflectionProbeTextures();
    [[nodiscard]] bool EnsureReflectionProbeTargets(u32 Resolution);

    [[nodiscard]] bool EnsureReflectionProbeSlotTextures(ReflectionProbeSlot& Slot);

    void UpdateReflectionProbeContentRevision(const core::Vec3& DirectionToSun);

    void PrepareReflectionProbes(
        const CameraData& Camera,
        u32 RingSlot,
        const core::Vec3& DirectionToSun,
        GpuSceneGlobals& Globals
    );

    [[nodiscard]] u32 ComputeGiSettleStep(u32 QuietFrames) const;

    void ReportProbesWithoutRoom();

    // The probe that the frame before has chosen, unless the scene no longer has it.
    [[nodiscard]] const RenderReflectionProbe* FindProbeToCapture() const;

    void CaptureChosenProbe(const CameraData& Camera, u32 RingSlot, const GpuSceneGlobals& Globals);

    void ChooseMostOutdatedProbe(std::span<const u32> Order, std::span<const u32> SlotOfOrder);

    void PlanReflectionProbeCapture(const CameraData& Camera, u32 SlotIndex, const core::Vec3& Center);

    [[nodiscard]] bool UploadReflectionProbeFaceGlobals(u32 RingSlot, const GpuSceneGlobals& MainGlobals);

    // Loses the contents when the buffer is too small.
    [[nodiscard]] bool EnsureStorageBuffer(
        GraphBuffer& Buffer,
        usize SizeBytes,
        const char* Name,
        rhi::MemoryUsage Memory = rhi::MemoryUsage::GpuOnly
    );
    // For counters the GPU writes and the CPU reads a few frames later.
    [[nodiscard]] bool ClearStatsBuffer(GraphBuffer& Buffer, usize WordCount, const char* Name);

    struct PreparedObject;
    struct DrawnCopies;
    void AppendObjectInstances(FrameState& F, usize ObjectIndex);
    void AppendObjectSlices(FrameState& F, PreparedObject& Prepared, std::span<const GpuSubmeshDrawSlice> Slices);
    void AppendSliceInstance(
        FrameState& F,
        PreparedObject& Prepared,
        const GpuSubmeshDrawSlice& Slice,
        usize SliceIndex,
        const DrawnCopies& Drawn
    );
    void AppendExplicitDraw(FrameState& F, const ExplicitDraw& Draw) const;
    [[nodiscard]] GpuSubmeshDrawSlice ResolveProceduralSlice(
        RenderMeshKind Mesh,
        bool Checker,
        std::string_view MaterialPath,
        MeshWinding Winding,
        bool WaitForAssets
    );
    void ResolveSceneAssets(const RenderScene& Scene);
    void AppendDeformJob(
        FrameState& F,
        const GpuSubmeshDrawSlice& Slice,
        u32 Lod,
        const RenderObject* Posed,  // null when only morph targets move the mesh
        const ActiveMorphRange& Morphs
    ) const;
    [[nodiscard]] bool NeedsDeform(const FrameState& F, const core::Vec4& Sphere, bool CastsShadow) const;
    [[nodiscard]] bool EnsureRoomToGrow(
        GraphBuffer& Buffer,
        usize SizeBytes,
        const char* Name,
        rhi::MemoryUsage Memory = rhi::MemoryUsage::GpuOnly
    );
    [[nodiscard]] bool PlaceDeformedVertices(FrameState& F);
    [[nodiscard]] bool UploadDeformJobs(FrameState& F);
    [[nodiscard]] bool UploadPoses(const RenderPoses& Poses, u32 RingSlot);
    [[nodiscard]] GraphBuffer& GetTickPalette(const std::shared_ptr<const BonePaletteList>& Palettes);
    void AddBlendPosesPass(const RenderPoses& Poses, u32 OutputBase);
    void AddDeformPass(const FrameState& F);
    [[nodiscard]] ActiveMorphRange AppendObjectMorphChannels(
        FrameState& F,
        const RenderObject& Object,
        u32 MeshMorphTargetCount
    );
    void CreateSharedSamplers();
    [[nodiscard]] rhi::SamplerHandle EnsureMaterialSampler(u32 MaxAnisotropy);
    [[nodiscard]] bool CreateIblTextures();
    [[nodiscard]] bool CreateInitialGpuResources(core::UVec2 TargetSize);
    [[nodiscard]] bool CreateDrawCountBuffers();
    [[nodiscard]] bool CreateAutoExposureBuffers();
    [[nodiscard]] bool EnsureCasterMap(CasterCharacterMap& Map, u32 Resolution);
    [[nodiscard]] bool NeedsLocalCasterMap() const;

    void ResizeSwapchainTargetsIfNeeded();
    void ResizeViewportTargetsIfNeeded();
    void SetUpFrameView(FrameState& F);
    void BeginFrameGraph(FrameState& F);
    void AddFramePasses(FrameState& F);
    void AddImagePasses(FrameState& F);

    [[nodiscard]] bool PreparePbrFrame(FrameState& F);
    [[nodiscard]] bool WantsScreenReflections() const;
    void ChooseDepthPasses(FrameState& F) const;
    [[nodiscard]] bool UploadDebugLines(FrameState& F);
    [[nodiscard]] bool UploadUiDrawLists(FrameState& F);
    [[nodiscard]] bool UploadInstances(FrameState& F);
    [[nodiscard]] core::Mat4 MakeJitteredViewProj(FrameState& F) const;
    void FillCameraGlobals(FrameState& F, GpuSceneGlobals& Globals) const;
    void BlowWind(GpuSceneGlobals& Globals);
    void FillEnvironmentGlobals(const FrameState& F, GpuSceneGlobals& Globals) const;
    void FillGeometryGlobals(const FrameState& F, GpuSceneGlobals& Globals);
    void FillScreenTextureGlobals(const FrameState& F, GpuSceneGlobals& Globals) const;
    void FillToonGlobals(const FrameState& F, GpuSceneGlobals& Globals) const;
    [[nodiscard]] bool PrepareFrameGpuData(FrameState& F);
    void AddCullPasses(FrameState& F);
    void RecordViewCulling(rhi::CommandList& PassCommand, const FrameState& F, CullPushConstants Push);
    void AddShadowPasses(FrameState& F);

    void AddReflectionProbeCapturePasses(FrameState& F);

    void AddReflectionProbeFilterPasses();

    void LayOutDepthPyramid(core::UVec2 ViewSize);
    [[nodiscard]] bool PrepareOcclusionCulling(const FrameState& F);

    void AddOcclusionCullEarlyPass(FrameState& F);

    void AddOcclusionCullLatePasses(FrameState& F);
    void AddToonHairDepthPass(FrameState& F);
    void AddToonFaceDepthPass(
        FrameState& F,
        const char* Name,
        GraphTexture& Target,
        const std::vector<ExplicitDraw>& Draws
    );
    [[nodiscard]] PbrPushConstants ReadDepthOnlyGeometry(const FrameState& F, RenderGraph::PassBuilder& Builder);
    void DrawPrepassViews(
        rhi::CommandList& PassCommand,
        const FrameState& F,
        const PbrPushConstants& Push,
        const PrepassPipelineSet& Solid,
        const PrepassPipelineSet& Masked,
        u32 FirstView
    );
    void DrawPrepassHairStencil(
        rhi::CommandList& PassCommand,
        const FrameState& F,
        const PbrPushConstants& Push,
        rhi::GraphicsPipelineHandle Pipeline
    );
    void AddDepthPrepass(FrameState& F);
    void AddNormalRoughnessPass(FrameState& F);
    void AddPrepassAndOcclusionPasses(FrameState& F);
    void DrawPrepassCustomSurfaces(
        rhi::CommandList& PassCommand,
        const FrameState& F,
        const PbrPushConstants& Push,
        CustomSurfacePassPipelines CustomSurfacePipelineSet::* Pass,
        const PrepassPipelineSet& Default
    );
    [[nodiscard]] ScreenOcclusionPushConstants MakeScreenOcclusionSettings(const FrameState& F) const;
    void AddScreenOcclusionPasses(FrameState& F);
    [[nodiscard]] bool WantsTracedShadows() const;
    [[nodiscard]] bool WantsTracedRectLightShadows() const;
    [[nodiscard]] bool WantsRaysToHitCharacters() const;
    void AddSunVisibilityPasses(const FrameState& F);
    void AddRectLightVisibilityPasses(const FrameState& F);
    void AddGiLookupPass(const FrameState& F);
    [[nodiscard]] ScreenReflectionPushConstants MakeScreenReflectionSettings(const FrameState& F) const;
    void AddGlassReflectorPasses(const FrameState& F);
    void AddScreenReflectionPasses(FrameState& F);
    [[nodiscard]] bool EnsureScreenReflectionTargets(core::UVec2 ViewSize);
    void DestroyScreenReflectionTargets();
    [[nodiscard]] std::vector<RayMeshSlice> MakeRaySlices(std::span<const GpuInstanceData> Submeshes) const;
    void AppendRayParticles(const FrameState& F);
    [[nodiscard]] bool PrepareRayScene(const FrameState& F);
    void AppendRaySceneInstance(std::span<const GpuInstanceData> Submeshes, u32 FirstInstance);
    [[nodiscard]] bool EnsureRaySceneTopLevel(u32 InstanceCount);
    [[nodiscard]] rhi::AccelerationStructureHandle FindOrBuildRayMesh(std::span<const GpuInstanceData> Submeshes);
    void ReleaseRayMeshes(u64 LastUsedBefore);
    void AddRayScenePass();
    [[nodiscard]] bool WantsProbeGi() const;
    [[nodiscard]] ProbeGiLightInputs GatherProbeGiLightInputs() const;
    [[nodiscard]] u32 CountGiFramesToSettle() const noexcept;
    void CountSettledGiFrame();
    void ReportUnlitGiVolumes(std::span<const u32> Selected);
    [[nodiscard]] std::vector<GiVolumeKey> LayOutGiVolumes(const CameraData& Camera);
    [[nodiscard]] bool EnsureProbeGiResources(u32 AtlasRows);
    [[nodiscard]] bool IsProbeGiMemoryNew() const;
    [[nodiscard]] bool PrepareProbeGi(FrameState& F, GpuSceneGlobals& Globals);
    [[nodiscard]] bool EnsureProbeGiAtlas(
        ProbeGiAtlas& Atlas,
        u32 Rows,
        u32 TexelsPerProbe,
        rhi::Format PixelFormat,
        const char* Name
    );
    void AddProbeGiPasses(FrameState& F);
    void AddDepthCopyPass(const FrameState& F, std::string Name, GraphTexture& Source, GraphTexture& Target);
    void AddOpaquePass(FrameState& F);
    void DrawOpaqueViews(rhi::CommandList& PassCommand, const FrameState& F, const PbrPushConstants& Push);
    void DrawExplicitInstance(
        rhi::CommandList& PassCommand,
        const FrameState& F,
        rhi::GraphicsPipelineHandle Pipeline,
        PbrPushConstants Push,
        u32 InstanceIndex
    );
    void AddCharacterOutlinePass(FrameState& F);
    void AddToonSeeThroughPass(FrameState& F);
    void AddVolumetricFogPasses(FrameState& F);
    void AddFogAndAirPass(FrameState& F);
    void OrderTransparentRuns(FrameState& F);
    void AddTransparentAndParticlePasses(FrameState& F);
    void AddParticleSimulatePass(FrameState& F);
    std::vector<GpuSubmeshDrawSlice> ResolveParticleMeshSlices(const RenderParticleEmitter& Emitter);
    [[nodiscard]] GpuInstanceData MakeParticleMeshInstance(const GpuSubmeshDrawSlice& Slice) const;
    void AppendParticleMeshInstances(FrameState& F);
    void HideIdleParticleMeshInstances(FrameState& F);
    void AddParticleStepPasses(FrameState& F);
    [[nodiscard]] OcclusionCullPushConstants UseOcclusionCullBuffers(
        const FrameState& F,
        RenderGraph::PassBuilder& Builder
    );
    [[nodiscard]] ParticleSimulatePushConstants UseParticleStepBuffers(
        const FrameState& F,
        RenderGraph::PassBuilder& Builder
    );
    void RecordParticleSteps(
        rhi::CommandList& PassCommand,
        ParticleSimulatePushConstants Push,
        rhi::ComputePipelineHandle UpdatePipeline
    ) const;
    void RecordParticleSort(rhi::CommandList& PassCommand, ParticleSimulatePushConstants Push) const;
    void WriteReactive(FrameState& F, RenderGraph::PassBuilder& Builder);
    void AddSceneBehindCopyPass(FrameState& F);
    void AddTransparentSurfacePass(FrameState& F, std::vector<ExplicitDraw> Draws);
    [[nodiscard]] bool PrepareWaterRipples(const FrameState& F, GpuSceneGlobals& Globals);
    [[nodiscard]] bool CreateWaterRippleTargets();
    [[nodiscard]] bool UploadWaterContacts(std::span<const RenderWaterStep> Steps, u32 RingSlot);
    void MoveWaterRippleWindow(const core::WorldPosition64& Center);
    void AddWaterRipplePasses(const FrameState& F);

    [[nodiscard]] GpuSubmeshDrawSlice MakeSeaSlice(const RenderObject& Object);
    [[nodiscard]] bool PrepareSea(const FrameState& F, GpuSceneGlobals& Globals);
    [[nodiscard]] bool UploadSeaWaves(const RenderSea& Drawn, u32 RingSlot);
    [[nodiscard]] bool UploadSeaShore(const RenderSea& Drawn);
    [[nodiscard]] GpuSeaShore MakeSeaShore(const RenderSea& Drawn, const RenderObject& Water) const;
    void AddSeaMeshPass(const FrameState& F);
    [[nodiscard]] bool PrepareWeather(const FrameState& F, GpuSceneGlobals& Globals);
    [[nodiscard]] bool PrepareSkyCover(const FrameState& F, GpuSceneGlobals& Globals);
    void AddSkyCoverPass(const FrameState& F);
    void AddPrecipitationPasses(FrameState& F);
    void AddPrecipitationPass(
        FrameState& F,
        const char* PassName,
        const PrecipitationPushConstants& Settings,
        u32 DropCount
    );
    void ReadSkyCover(RenderGraph::PassBuilder& Builder);
    void AddParticleRefractionPass(FrameState& F);
    void AddParticleDrawPass(FrameState& F, u32 Run, bool FirstParticlePass);
    void AddTaaPass(FrameState& F);
    void AddDepthOfFieldPass(FrameState& F);
    void AddMotionBlurPass(FrameState& F);
    void AddLocalExposurePasses(FrameState& F);
    void AddExposurePasses(FrameState& F);
    void AddBloomPasses(FrameState& F);
    void AddBloomChainPasses(FrameState& F, BloomChainTargets& Chain, BloomChainFrame& Frame, const BloomChainRun& Run);
    void AddToneMapPasses(FrameState& F);
    void AddSelectionOutlinePass(FrameState& F);
    void AddDebugLinePass(FrameState& F);
    [[nodiscard]] std::optional<u32> AddUiTexture(
        core::UVec2 Size,
        rhi::Format Format,
        std::span<const std::byte> Pixels,
        std::string DebugName
    );
    [[nodiscard]] const UiTexture* FindUiTexture(u32 BindlessIndex) const;
    [[nodiscard]] core::Result<UiImageTextureInfo> LoadUiImage(const std::string& CookedTextureKey, UiImage& Image);
    void AddUiPasses(FrameState& F);
    void DrawUiLayer(rhi::CommandList& PassCommand, const FrameState& F, const UiLayerDraws& Layer, u32 OutW, u32 OutH);
    void AddOutputPasses(const FrameState& F);

    // DeclareInputs names what the pass reads and writes, and returns the push constants.
    template <typename DeclareType>
    void AddFullscreenPass(
        std::string Name,
        rhi::GraphicsPipelineHandle Pipeline,
        u32 Width,
        u32 Height,
        DeclareType DeclareInputs
    ) {
        Graph.AddPass(
            std::move(Name),
            DeclareInputs,
            [this, Pipeline, Width, Height](rhi::CommandList& PassCommand, const auto& Push) {
                DrawFullscreen(PassCommand, Pipeline, Width, Height, Push);
                ++LastStats.DrawCalls;
            }
        );
    }
    template <typename DeclareType>
    void AddComputePass(
        std::string Name,
        rhi::ComputePipelineHandle Pipeline,
        core::UVec3 Groups,
        DeclareType DeclareInputs
    ) {
        Graph.AddPass(
            std::move(Name),
            DeclareInputs,
            [Pipeline, Groups](rhi::CommandList& PassCommand, const auto& Push) {
                DispatchCompute(PassCommand, Pipeline, Groups, Push);
            }
        );
    }

    void BindMeshBuffers(rhi::CommandList& PassCommand) {
        PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer().GetHandle());
        PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer().GetHandle());
    }
    // Draws the instances that the GPU culling left in one view.
    template <typename PushType>
    void DrawIndirectBucket(
        rhi::CommandList& PassCommand,
        const FrameState& F,
        rhi::GraphicsPipelineHandle Pipeline,
        const PushType& Push,
        u32 BucketIndex
    ) {
        if (F.PbrInstanceCount == 0u) {
            return;
        }
        BindMeshBuffers(PassCommand);
        PassCommand.BindGraphicsPipeline(Pipeline);
        PassCommand.PushConstants(Pipeline, &Push, sizeof(Push), 0);
        PassCommand.DrawIndexedIndirectCount(
            FrameBuffers.IndirectBuffers[F.RingSlot].GetHandle(),
            static_cast<u64>(BucketIndex) * F.PbrInstanceCount * sizeof(rhi::DrawIndexedIndirectCommand),
            FrameBuffers.DrawCountBuffers[F.RingSlot].GetHandle(),
            BucketIndex * sizeof(u32),
            F.PbrInstanceCount
        );
        ++LastStats.DrawCalls;
        LastStats.IndirectDrawMaxCount += F.PbrInstanceCount;
    }

    void ReadShadowMaps(const FrameState& F, RenderGraph::PassBuilder& Builder);
    // Declares everything a pass that draws or shades the scene's meshes reads.
    PbrPushConstants ReadPbrGeometry(const FrameState& F, RenderGraph::PassBuilder& Builder);
    [[nodiscard]] ShadowPushConstants ReadShadowGeometry(const FrameState& F, RenderGraph::PassBuilder& Builder);
    void ReadRayHitGeometry(const FrameState& F, RenderGraph::PassBuilder& Builder);
    void ReadIndirectDraws(const FrameState& F, RenderGraph::PassBuilder& Builder);
    void ReadProbeGi(RenderGraph::PassBuilder& Builder);
};

}  // namespace plana::render
