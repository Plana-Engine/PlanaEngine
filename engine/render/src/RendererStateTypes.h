#pragma once

// The Renderer's resource and per-frame state types and sizes: the parts of Renderer::ImplState (RendererState.h),
// one struct per group of GPU resources.

#include "RendererPassHelpers.h"

namespace plana::render {

// Traced colour, traced hit distance, then the long and the recent history, each a pair that swaps every frame.
inline constexpr u32 TracedReflectionIndex = 0;
inline constexpr u32 ReflectionHitDistanceIndex = 1;
inline constexpr u32 FirstAccumulatedReflectionIndex = 2;
inline constexpr u32 FirstRecentReflectionIndex = 4;
inline constexpr u32 ScreenReflectionTargetCount = 6;

[[nodiscard]] constexpr u32 AccumulatedReflectionIndex(u64 FrameIndex) noexcept {
    return FirstAccumulatedReflectionIndex + static_cast<u32>(FrameIndex % 2ULL);
}

[[nodiscard]] constexpr u32 RecentReflectionIndex(u64 FrameIndex) noexcept {
    return FirstRecentReflectionIndex + static_cast<u32>(FrameIndex % 2ULL);
}

inline constexpr u32 FrameRingSlots = 2;
inline constexpr u32 MaxShadowCascades = 4;
inline constexpr u32 MaxBloomMips = 6;
inline constexpr u32 ToonRampAtlasWidth = 256;
inline constexpr u32 ToonRampAtlasHeight = ToonRampRowCount * 2u;
inline constexpr u32 ToonMatCapDimension = 128;
inline constexpr usize InitialMaxDebugLineVertices = 16384;
inline constexpr usize InitialMaxInstances = 4096;
inline constexpr usize InitialOverlayVertices = 16384;
inline constexpr usize InitialOverlayIndices = 32768;
inline constexpr u32 IrradianceCubeDimension = 32;
inline constexpr u32 PrefilterCubeMips = 5;
inline constexpr u32 BrdfLutDimension = 128;
inline constexpr u32 ProbeSourceMips = 4;
inline constexpr u32 ProbeQuietFramesBeforeCapture = 3;
inline constexpr u32 ProbeMaxFramesBetweenCaptures = 30;
inline constexpr u32 MaxDepthPyramidLevels = 16;

struct SkyCubeSizes {
    u32 SkyDimension = 0;
    u32 SkyMips = 0;
    u32 PrefilterDimension = 0;

    [[nodiscard]] bool operator==(const SkyCubeSizes&) const = default;
};

struct BloomChainTargets {
    std::array<GraphTexture, MaxBloomMips> Down{};
    std::array<GraphTexture, MaxBloomMips> Up{};
    std::array<core::Vec2, MaxBloomMips> MipSize{};
    u32 MipCount = 0;
};

struct BloomChainFrame {
    u32 LevelsUsed{0};
    GraphTexture* Result = nullptr;
};

struct BloomChainRun {
    std::string_view PassPrefix;
    f32 Threshold = 0.0f;
    f32 SoftKnee = 0.0f;
    f32 Scatter = 0.0f;
    u32 MipCount = 0;
};

struct ReflectionProbeSlot {
    GraphTexture Irradiance;
    GraphTexture Prefiltered;
    u64 CapturedKey = 0;
};

struct ReflectionProbeCapturePlan {
    bool Active = false;
    u32 SlotIndex = 0;
    core::Vec3 Center{0.0f, 0.0f, 0.0f};
    core::Vec3 NearFarTangent{0.05f, 100.0f, 1.0f};
    std::array<core::Mat4, ReflectionProbeFaceCount> FaceViewProj{};
    std::array<core::Mat4, ReflectionProbeFaceCount> FaceRotationViewProj{};
};

struct ReflectionProbeState {
    u32 Resolution = 0;
    std::array<ReflectionProbeSlot, MaxReflectionProbes> Slots{};
    std::array<u64, MaxReflectionProbes> SlotEntityIds{};
    GraphTexture FaceColor;
    GraphTexture FaceVelocity;
    GraphTexture FaceDepth;
    GraphTexture CaptureCube;
    GraphTexture SourceCube;
    std::array<RingStorageBuffer<FrameRingSlots>, ReflectionProbeFaceCount> FaceGlobals{};
    RingStorageBuffer<FrameRingSlots> ProbeRing;
    std::vector<GpuReflectionProbe> CpuProbes;
    u64 ContentRevision = 1;
    u64 ContentSignature = 0;
    u32 QuietFrames = 0;
    u32 FramesSinceCapture = 0;
    u32 CapturesDone = 0;
    ReflectionProbeCapturePlan Capture{};
};

struct OcclusionCullState {
    rhi::BufferHandle Visibility{};
    u32 VisibilityBindless = rhi::Device::InvalidBindlessIndex;
    u32 VisibilityCapacity = 0;
    bool VisibilityNeedsReset = true;
    rhi::BufferHandle DepthPyramid{};
    u32 DepthPyramidBindless = rhi::Device::InvalidBindlessIndex;
    usize DepthPyramidCapacityFloats = 0;
    RingStorageBuffer<FrameRingSlots> Params;
    RingStorageBuffer<FrameRingSlots> Stats;
    u32 LevelCount = 0;
    std::array<u32, MaxDepthPyramidLevels> LevelOffsets{};
    std::array<core::UVec2, MaxDepthPyramidLevels> LevelSizes{};
    u32 LastOccluded = 0;
    u32 LastLateDrawn = 0;
};

struct LocalShadowView {
    core::Mat4 ViewProj{1.0f};
    u32 X = 0;
    u32 Y = 0;
    u32 Size = 0;
};

struct ParticleSlotRange {
    u32 Offset = 0;
    u32 Capacity = 0;
    u32 NextParticle = 0;
    u32 EmitterIndex = 0;
    core::WorldPosition64 Anchor{0.0, 0.0, 0.0};
    core::WorldPosition64 LastSpawnOrigin{0.0, 0.0, 0.0};
    bool HasSpawned = false;
    bool Seen = false;
};

struct ParticleMeshInstanceRange {
    u32 First = 0;
    u32 PerParticle = 0;
    u32 Particles = 0;
};

struct ParticleGpuStep {
    f32 DeltaSec = 0.0f;
    u32 FirstSpawn = 0;
    u32 SpawnCount = 0;
    u32 MaxSpawnedByOne = 0;
};

struct ParticleGpuState {
    std::map<u64, ParticleSlotRange> Ranges;
    ParticleSlotAllocator Slots;
    std::vector<std::array<u32, 2>> PendingClears;
    rhi::BufferHandle StateBuffer{};
    u32 StateBindless = rhi::Device::InvalidBindlessIndex;
    rhi::ResourceState StateBufferState = rhi::ResourceState::Undefined;
    rhi::BufferHandle DrawBuffer{};
    u32 DrawBindless = rhi::Device::InvalidBindlessIndex;
    rhi::ResourceState DrawBufferState = rhi::ResourceState::Undefined;
    rhi::BufferHandle RibbonBuffer{};
    u32 RibbonBindless = rhi::Device::InvalidBindlessIndex;
    rhi::ResourceState RibbonBufferState = rhi::ResourceState::Undefined;
    u32 RibbonCapacity = 0;
    rhi::BufferHandle SortKeyBuffer{};
    u32 SortKeyBindless = rhi::Device::InvalidBindlessIndex;
    rhi::ResourceState SortKeyBufferState = rhi::ResourceState::Undefined;
    u32 SortCapacity = 0;
    RingStorageBuffer<FrameRingSlots> Emitters;
    RingStorageBuffer<FrameRingSlots> Spawns;
    RingStorageBuffer<FrameRingSlots> Stats;
    std::array<std::vector<u64>, FrameRingSlots> StatsKeys{};
    std::vector<RenderParticleLiveCount> LiveCounts;
    std::vector<GpuParticleEmitter> CpuEmitters;
    std::vector<GpuParticleSpawn> CpuSpawns;
    std::vector<ParticleGpuStep> FrameSteps;
    u64 LastSimulatedFrame = ~0ULL;
    u32 FrameEmitterCount = 0;
    u32 FrameMaxCapacity = 0;
    u32 FrameSlotCount = 0;
    u32 FrameSortCount = 0;
    bool FrameHasRibbons = false;
    bool FrameHasMeshes = false;
    bool FrameHasRefraction = false;
    std::vector<ParticleMeshInstanceRange> MeshInstances;
    core::Vec3 FrameCameraMove{0.0f, 0.0f, 0.0f};
    std::vector<u32> EmitterRuns;
    std::vector<u32> RunSlotCounts;
};

struct RenderTargetState {
    GraphTexture SceneColor;
    GraphTexture SceneDepth;
    rhi::BufferHandle ReadbackBuffer{};
    GraphTexture ViewportColor;
    GraphTexture ViewportDepth;
    GraphTexture HdrSceneColor;
    GraphTexture Velocity;
    GraphTexture LdrPostTemporary;
    GraphTexture SelectionMask;
    GraphTexture ParticleReactive;
    GraphTexture ParticleRefractionShift;
    GraphTexture RefractedHdrColor;
    std::array<GraphTexture, 2> TaaHistory{};
    bool TaaHistoryValid = false;
    GraphTexture PrepassDepth;
    GraphTexture PrepassNormalRoughness;
    GraphTexture ToonHairDepth;
    std::array<GraphTexture, 2> ScreenOcclusion{};
    std::array<GraphTexture, ScreenReflectionTargetCount> ScreenReflection{};
    u32 ScreenReflectionWidth = 0;
    u32 ScreenReflectionHeight = 0;
    std::optional<u64> ScreenReflectionAccumulatedFrame;
    GraphTexture DofColor;
    GraphTexture MotionBlurColor;
    BloomChainTargets BloomChain{};
    BloomChainTargets DiffusionChain{};
};

struct LookTextureState {
    rhi::TextureHandle ToonRampAtlasTexture{};
    rhi::TextureHandle ToonMatCapTexture{};
    rhi::TextureHandle ColorLutTexture{};
    u32 ToonRampAtlasBindless = rhi::Device::InvalidBindlessIndex;
    u32 ToonMatCapBindless = rhi::Device::InvalidBindlessIndex;
    u32 ColorLutBindless = rhi::Device::InvalidBindlessIndex;
    std::array<RenderToonRampRow, ToonRampRowCount> BakedToonRampRows{};
    core::Vec3 BakedToonCoolTint{0.78f, 0.84f, 1.0f};
    f32 BakedToonCoolBlend = 0.0f;
    u64 ToonRampBakeCount = 0;
    u64 UploadedLutRevision = 0;
    u32 UploadedLutSize = 0;
    rhi::TextureHandle TonyLutTexture{};
    u32 TonyLutBindless = rhi::Device::InvalidBindlessIndex;
    bool TonyLutAttempted = false;
};

struct IblState {
    rhi::TextureHandle SkyCubeTexture{};
    rhi::TextureHandle IrradianceCubeTexture{};
    rhi::TextureHandle PrefilteredCubeTexture{};
    rhi::TextureHandle BrdfLutTexture{};
    u32 SkyCubeBindless = rhi::Device::InvalidBindlessIndex;
    u32 IrradianceCubeBindless = rhi::Device::InvalidBindlessIndex;
    u32 PrefilteredCubeBindless = rhi::Device::InvalidBindlessIndex;
    u32 BrdfLutBindless = rhi::Device::InvalidBindlessIndex;
    bool BrdfLutBaked = false;
    bool IblDirty = true;
    core::Vec3 BakedSunDirection = core::Axis::Up;
    bool BakedSunLit = false;
    core::Vec3 BakedZenith{-1.0f, -1.0f, -1.0f};
    core::Vec3 BakedHorizon{-1.0f, -1.0f, -1.0f};
    core::Vec3 BakedGround{-1.0f, -1.0f, -1.0f};
    u32 BakedSkyTexture = rhi::Device::InvalidBindlessIndex;
    f32 BakedSkyYawRadians = 0.0f;
    u32 BakedSampleCount = 0;
    SkyCubeSizes CubeSizes{};
};

struct CasterMap {
    GraphTexture Texture;
    u32 Resolution = 0;
};

struct ShadowState {
    std::array<CasterMap, MaxShadowCascades> CascadeCasterMaps{};
    CasterMap LocalCasterMap{};
    u32 ShadowMapResolution = 2048;
    GraphTexture ShadowArray;
    std::array<f32, 4> LastCascadeSplits{12.0f, 28.0f, 55.0f, 85.0f};
    GraphTexture LocalShadowAtlas;
    u32 LocalShadowAtlasResolution = 0;
    RingStorageBuffer<FrameRingSlots> LocalShadowRing;
    std::vector<LocalShadowCandidate> ShadowCandidates;
    std::vector<LocalShadowTile> ShadowTiles;
    std::vector<GpuLocalShadow> CpuLocalShadows;
    std::vector<LocalShadowView> LocalShadowViews;
};

struct FrameBufferState {
    std::array<rhi::BufferHandle, FrameRingSlots> GlobalsBuffers{};
    std::array<u32, FrameRingSlots> GlobalsBindless{
        rhi::Device::InvalidBindlessIndex,
        rhi::Device::InvalidBindlessIndex,
    };
    std::array<rhi::BufferHandle, FrameRingSlots> InstanceBuffers{};
    std::array<u32, FrameRingSlots> InstanceBindless{
        rhi::Device::InvalidBindlessIndex,
        rhi::Device::InvalidBindlessIndex,
    };
    std::array<rhi::BufferHandle, FrameRingSlots> IndirectBuffers{};
    std::array<u32, FrameRingSlots> IndirectBindless{
        rhi::Device::InvalidBindlessIndex,
        rhi::Device::InvalidBindlessIndex,
    };
    std::array<rhi::BufferHandle, FrameRingSlots> DrawCountBuffers{};
    std::array<u32, FrameRingSlots> DrawCountBindless{
        rhi::Device::InvalidBindlessIndex,
        rhi::Device::InvalidBindlessIndex,
    };
    std::array<rhi::BufferHandle, FrameRingSlots> BonePaletteBuffers{};
    std::array<u32, FrameRingSlots> BonePaletteBindless{
        rhi::Device::InvalidBindlessIndex,
        rhi::Device::InvalidBindlessIndex,
    };
    std::array<rhi::BufferHandle, FrameRingSlots> ActiveMorphBuffers{};
    std::array<u32, FrameRingSlots> ActiveMorphBindless{
        rhi::Device::InvalidBindlessIndex,
        rhi::Device::InvalidBindlessIndex,
    };
    usize InstanceCapacity = 0;
    usize BonePaletteCapacity = 0;
    usize ActiveMorphCapacity = 0;
    RingStorageBuffer<FrameRingSlots> ToneCurveRing;
};

struct LightClusterState {
    LightClusterGrid ClusterGrid{};
    LightClusterResult ClusterScratch{};
    std::vector<GpuLocalLight> CpuLocalLights;
    std::vector<LightClusterSphere> CpuLightSpheres;
    RingStorageBuffer<FrameRingSlots> LocalLightRing;
    RingStorageBuffer<FrameRingSlots> ClusterGridRing;
    RingStorageBuffer<FrameRingSlots> ClusterIndexRing;
    LightClusterStats LastClusterStats{};
    u32 LastToonKeyLightIndex = 0xFFFFFFFFu;
};

struct DecalState {
    LightClusterResult ClusterScratch{};
    std::vector<GpuDecal> CpuDecals;
    std::vector<LightClusterSphere> CpuSpheres;
    RingStorageBuffer<FrameRingSlots> DecalRing;
    RingStorageBuffer<FrameRingSlots> ClusterGridRing;
    RingStorageBuffer<FrameRingSlots> ClusterIndexRing;
};

struct VolumetricFogState {
    std::array<rhi::BufferHandle, 2> FogScatter{};
    std::array<u32, 2> FogScatterBindless{rhi::Device::InvalidBindlessIndex, rhi::Device::InvalidBindlessIndex};
    std::array<rhi::ResourceState, 2> FogScatterStates{rhi::ResourceState::Undefined, rhi::ResourceState::Undefined};
    rhi::BufferHandle FogIntegrated{};
    u32 FogIntegratedBindless = rhi::Device::InvalidBindlessIndex;
    rhi::ResourceState FogIntegratedState = rhi::ResourceState::Undefined;
    rhi::BufferHandle FogRaw{};
    u32 FogRawBindless = rhi::Device::InvalidBindlessIndex;
    rhi::ResourceState FogRawState = rhi::ResourceState::Undefined;
    usize FogVolumeCells = 0;
    RingStorageBuffer<FrameRingSlots> FogParamsRing;
    GpuFogParams CpuFogParams{};
    std::vector<LocalShadowCandidate> BeamCandidates;
    u32 FogCurrentIndex = 0;
    bool FogActive = false;
    bool FogHistoryValid = false;
    std::vector<f32> FogLightSignature;
    core::Vec4 FogHistoryDepthParams{0.0f, 0.0f, 0.0f, 0.0f};
    std::array<u32, 3> FogHistoryGrid{0u, 0u, 0u};
};

struct ProbeGiBuffer {
    rhi::BufferHandle Buffer{};
    u32 Bindless = rhi::Device::InvalidBindlessIndex;
    rhi::ResourceState State = rhi::ResourceState::Undefined;
    usize SizeBytes = 0;
};

struct RayMeshSlice {
    u32 FirstIndex = 0;
    u32 IndexCount = 0;
    i32 BaseVertex = 0;
    bool AlphaMask = false;

    auto operator<=>(const RayMeshSlice&) const = default;
};

struct GiVolumeKey {
    u64 EntityId = 0;
    std::array<f64, 3> WorldPosition{};
    core::Vec3 HalfExtentsM{0.0f};
    f32 ProbeSpacingM = 0.0f;

    bool operator==(const GiVolumeKey&) const = default;
};

struct ProbeGiAtlas {
    GraphTexture Texture;
    u32 Rows = 0;
};

struct ProbeGiState {
    ProbeGiAtlas IrradianceAtlas{};
    ProbeGiAtlas DistanceAtlas{};
    ProbeGiBuffer Irradiance{};
    ProbeGiBuffer Distance{};
    ProbeGiBuffer ProbeStates{};
    ProbeGiBuffer Rays{};
    RingStorageBuffer<FrameRingSlots> VolumeRing;
    std::vector<GpuGiVolume> CpuVolumes;
    std::vector<GiVolumeKey> LayoutKeys;
    bool ResetProbes = false;
    u32 TotalProbes = 0;
    GiProbeUpdateRange Update{};
    u32 RaysPerProbe = 0;
    bool Active = false;
};

struct RayMesh {
    rhi::AccelerationStructureHandle BottomLevel{};
    u64 LastUsedFrame = 0;
};

// The meshes rays can hit. Probe GI and reflections trace it, and it is built when either of them runs.
struct RaySceneState {
    bool Active = false;
    std::map<std::vector<RayMeshSlice>, RayMesh> Meshes;
    std::vector<rhi::BottomLevelBuild> Builds;
    rhi::BufferHandle VertexBuffer{};
    u64 GeometryRevision = 0;
    rhi::AccelerationStructureHandle TopLevel{};
    u32 TopLevelCapacity = 0;
    std::vector<rhi::AccelerationStructureInstance> Instances;
};

struct DeformState {
    rhi::BufferHandle DeformedVertexBuffer{};
    u32 DeformedVertexBindless = rhi::Device::InvalidBindlessIndex;
    u32 DeformedVertexCapacity = 0;
};

struct AutoExposureState {
    rhi::BufferHandle LuminanceHistogramBuffer{};
    rhi::BufferHandle ExposureStateBuffer{};
    rhi::BufferHandle LuminanceGridBuffer{};
    rhi::BufferHandle ExposureOffsetGridBuffer{};
    u32 HistogramBindless = rhi::Device::InvalidBindlessIndex;
    u32 ExposureBindless = rhi::Device::InvalidBindlessIndex;
    u32 LuminanceGridBindless = rhi::Device::InvalidBindlessIndex;
    u32 ExposureOffsetGridBindless = rhi::Device::InvalidBindlessIndex;
    bool ExposureInitialized = false;
};

struct OverlayState {
    std::array<rhi::BufferHandle, FrameRingSlots> DebugLineBuffers{};
    usize DebugLineVertexCapacity = InitialMaxDebugLineVertices;
    std::array<rhi::BufferHandle, FrameRingSlots> OverlayVertexBuffers{};
    std::array<rhi::BufferHandle, FrameRingSlots> OverlayIndexBuffers{};
    usize OverlayVertexCapacity = 0;
    usize OverlayIndexCapacity = 0;
    std::array<core::UiDrawList, 2> PendingLayers{};
    core::UiDrawList PendingOverlay{};
    usize PendingGameCommandCount = 0;
    std::array<core::Vec2, 2> PendingDisplaySizes{};
    std::vector<core::UiDrawCommand> ActiveOverlayCommands;
    usize ActiveGameCommandCount = 0;
    std::array<core::Vec2, 2> ActiveDisplaySizes{};
    struct UiTexture {
        rhi::TextureHandle Texture{};
        u32 BindlessIndex = rhi::Device::InvalidBindlessIndex;
        usize SizeBytes = 0;
    };
    std::vector<UiTexture> UiTextures;
    struct UiImage {
        asset::TextureLease Lease{};
        std::optional<UiImageTextureInfo> Info;
        bool Failed = false;
    };
    std::map<std::string, UiImage, std::less<>> UiImages;
};

struct CameraHistoryState {
    core::WorldPosition64 PreviousCameraOrigin{0.0, 1.6, 3.6};
    core::Mat4 PreviousUnjitteredViewProj{1.0f};
    bool HasPreviousCamera = false;
    u64 LastCameraCutKey = 0;
    u64 TemporalSequenceStart = 0;
    u64 CameraCuts = 0;
};

struct FrameState {
    bool DoCapture{false};
    bool CaptureViewport{false};
    u32 DepthLineVertexCount{0};
    u32 OverlayLineVertexCount{0};
    std::vector<DebugLineGpuVertex> DepthVertices{};
    std::vector<DebugLineGpuVertex> OverlayVertices{};
    bool HasDebugLines{false};
    bool HasOverlay{false};
    core::Vec3 SafeSun = core::Axis::Up;
    u32 PbrInstanceCount{0};
    u32 TotalPbrTriangles{0};
    std::array<bool, interop::MainViewCount> MainViewHasInstances{};
    std::vector<GpuInstanceData> CpuInstances{};
    std::vector<GpuActiveMorphChannel> CpuActiveMorphs{};
    std::vector<DeformPushConstants> DeformJobs{};
    u32 DeformedVertexCount = 0;
    std::vector<TransparentDrawItem> TransparentDraws{};
    std::vector<CustomOpaqueDrawItem> CustomOpaqueDraws{};
    std::vector<TransparentRun> TransparentRuns{};
    std::vector<TransparentDrawItem> SeeThroughDraws{};
    std::vector<SelectedOutlineDrawItem> SelectedDraws{};
    u32 ToonInstanceCount{0};
    u32 ShadowCharacterCount{0};
    std::unordered_map<u64, u32> ShadowCharacterIds;
    u32 OutlineInstanceCount{0};
    u32 HairStencilInstanceCount{0};
    bool RunDepthPrepass{false};
    bool RunHairDepth{false};
    bool RunOcclusionCulling{false};
    bool RunSeeThrough{false};
    bool RunScreenOcclusion{false};
    bool RunScreenReflections{false};
    core::Vec2 ScreenJitterNdc{0.0f, 0.0f};
    RenderToonSettings ToonConfig{};
    u32 RingSlot{0};
    u32 ViewW{0};
    u32 ViewH{0};
    CameraData Camera{};
    rhi::BufferHandle ActiveLineBuffer{};
    rhi::BufferHandle ActiveOverlayVb{};
    rhi::BufferHandle ActiveOverlayIb{};
    u32 ActiveCascadeCount{0};
    std::array<core::Mat4, 4> CascadeMatrices{};
    core::Mat4 UnjitteredViewProj{1.0f};
    RenderGraphBufferHandle RenderGraphReadback{};
    GraphTexture* ViewportColor = nullptr;
    GraphTexture* ViewportDepth = nullptr;
    bool HasSelectionOutline{false};
    RenderGraphBufferHandle RenderGraphGlobals{};
    RenderGraphBufferHandle RenderGraphParticleState{};
    RenderGraphBufferHandle RenderGraphParticleEmitters{};
    RenderGraphBufferHandle RenderGraphParticleSpawns{};
    RenderGraphBufferHandle RenderGraphParticleSprites{};
    RenderGraphBufferHandle RenderGraphParticleSortPairs{};
    RenderGraphBufferHandle RenderGraphParticleRibbons{};
    RenderGraphBufferHandle RenderGraphParticleStats{};
    RenderGraphBufferHandle RenderGraphInstances{};
    RenderGraphBufferHandle RenderGraphMaterials{};
    RenderGraphBufferHandle RenderGraphVertices{};
    RenderGraphBufferHandle RenderGraphDeformedVertices{};
    GraphTexture* LocalShadowAtlas = nullptr;
    GraphTexture* ParticleReactive = nullptr;
    GraphTexture* PrepassDepth = nullptr;
    BloomChainFrame BloomFrame{};
    BloomChainFrame DiffusionFrame{};
    RenderGraphBufferHandle RenderGraphIndirect{};
    RenderGraphBufferHandle RenderGraphCounts{};
    RenderGraphBufferHandle RenderGraphExtraVertex{};
    RenderGraphBufferHandle RenderGraphHistogram{};
    RenderGraphBufferHandle RenderGraphExposure{};
    RenderGraphBufferHandle RenderGraphExposureOffsets{};
    u32 IndirectSliceCapacity{0};
    std::vector<LocalShadowView> FrameLocalShadowViews{};
    bool GpuCullOn{false};
    GraphTexture* ResolvedHdr = nullptr;
    AntiAliasingMode AaMode{};
    RenderPostProcessSettings PostConfig{};
    bool RawVisualizationMode{false};
    RenderGraphBufferHandle RenderGraphOcclusionVisibility{};
    RenderGraphBufferHandle RenderGraphDepthPyramid{};
    RenderGraphBufferHandle RenderGraphGiIrradiance{};
    RenderGraphBufferHandle RenderGraphGiDistance{};
    RenderGraphBufferHandle RenderGraphGiProbeStates{};
    RenderGraphBufferHandle RenderGraphGiRays{};
    RenderGraphBufferHandle RenderGraphGiVolumes{};
};

struct ActiveMorphRange {
    u32 Offset = 0u;
    u32 Count = 0u;
};

struct IndirectViewDraws {
    u32 RingSlot = 0u;
    u32 InstanceCount = 0u;
    u32 SliceCapacity = 1u;
};

struct PrepassPipelineSet {
    rhi::GraphicsPipelineHandle SingleSided{};
    rhi::GraphicsPipelineHandle DoubleSided{};
    rhi::GraphicsPipelineHandle HairStencil{};
};

}  // namespace plana::render
