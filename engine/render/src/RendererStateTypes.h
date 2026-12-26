#pragma once

// The Renderer's resource and per-frame state types and sizes: the parts of Renderer::ImplState (RendererState.h),
// one struct per group of GPU resources.

#include <bit>
#include <memory>

#include "FrameRingBuffer.h"
#include "GpuArena.h"
#include "RendererPassHelpers.h"
#include "SampledTexture.h"
#include "plana/core/JobSystem.h"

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

// Custom surface shaders on their way to the first draw: another thread loads them, then their pipelines are made.
struct CustomSurfaceLoad {
    bool HasDebugViews = false;
    std::vector<std::string> ShaderPaths;
    LoadedCustomSurfaces Loaded;
    // Unset while the shaders are loaded.
    std::optional<CustomSurfacePipelineBuild> Build;
    core::JobHandle Loading;
};

inline constexpr u32 MaxShadowCascades = 4;
inline constexpr u32 MaxBloomMips = 6;
inline constexpr u32 ToonRampAtlasWidth = 256;
inline constexpr u32 ToonRampAtlasHeight = ToonRampRowCount * 2u;
inline constexpr u32 ToonMatCapDimension = 128;
inline constexpr usize InitialMaxInstances = 4096;
inline constexpr u32 IrradianceCubeDimension = 32;
inline constexpr u32 PrefilterCubeMips = 5;
inline constexpr u32 BrdfLutDimension = 128;
inline constexpr u32 ProbeQuietFramesBeforeCapture = 3;
inline constexpr u32 ProbeMaxFramesBetweenCaptures = 30;
inline constexpr u32 MaxDepthPyramidLevels = 16;

// Mips of a cube that light is gathered from, down to the 8 texels per face that IntegrateIrradiance (IblBake.slang)
// sums.
constexpr u32 LightSourceCubeMips(u32 Dimension) {
    return static_cast<u32>(std::bit_width(Dimension / 8u));
}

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
    u64 CapturedEntityId = 0;
    // The number of its last capture, counted over all slots.
    u32 CapturedAt = 0;
    f32 CapturedEv100 = 0.0f;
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
    std::array<FrameRingBuffer, ReflectionProbeFaceCount> FaceGlobals{};
    FrameRingBuffer ProbeRing{"ReflectionProbes"};
    std::vector<GpuReflectionProbe> CpuProbes;
    u64 ContentRevision = 1;
    u64 ContentSignature = 0;
    u32 QuietFrames = 0;
    u32 GiSettleStep = 0;
    u32 FramesSinceCapture = 0;
    u32 CapturesDone = 0;
    ReflectionProbeCapturePlan Capture{};
    std::optional<u64> EntityIdToCapture;
    // The lights as a capture sees them: with the shadows of the lamps around the probe.
    std::vector<GpuLocalLight> CpuLocalLights;
    FrameRingBuffer LocalLightRing{"ReflectionProbeLocalLights"};
};

struct OcclusionCullState {
    GraphBuffer Visibility;
    GraphBuffer DepthPyramid;
    FrameRingBuffer Params{"OcclusionCullParams"};
    std::array<GraphBuffer, FrameRingSlots> Stats{};
    u32 LevelCount = 0;
    u32 DepthPyramidTexels = 0;
    std::array<u32, MaxDepthPyramidLevels> LevelOffsets{};
    std::array<core::UVec2, MaxDepthPyramidLevels> LevelSizes{};
    u32 LastOccluded = 0;
    u32 LastLateDrawn = 0;
};

struct LocalShadowView {
    core::Mat4 ViewProj{1.0f};
    std::array<core::Vec4, 6> Planes{};
    u32 X = 0;
    u32 Y = 0;
    u32 Size = 0;
    bool SkipLightSources = false;
};

struct ParticleSlotRange {
    ArenaRange Slots;
    u32 NextParticle = 0;
    u32 EmitterIndex = 0;
    core::WorldPosition64 Anchor{0.0, 0.0, 0.0};
    core::WorldPosition64 LastSpawnOrigin{0.0, 0.0, 0.0};
    bool HasSpawned = false;
};

struct ParticleMeshInstanceRange {
    // The place of its first particle among the instances of the ray scene, which start with all mesh particles.
    u32 FirstRayInstance = 0;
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
    // The state of every living particle, so growing must keep it.
    GpuArena StateArena{ArenaDescription{
        .InitialCapacity = 16384,
        .ElementBytes = sizeof(GpuParticleState),
        .Usage =
            rhi::BufferUsage::Storage | rhi::BufferUsage::StagingDestination | rhi::BufferUsage::ShaderDeviceAddress,
        .LimitToStorageRange = true,
        .DebugName = "ParticleState",
    }};
    std::vector<ArenaRange> PendingClears;
    GraphBuffer DrawBuffer;
    GraphBuffer PuffBuffer;
    GraphBuffer RibbonBuffer;
    GraphBuffer SortKeyBuffer;
    FrameRingBuffer Emitters{"ParticleEmitters"};
    FrameRingBuffer Spawns{"ParticleSpawns"};
    std::array<GraphBuffer, FrameRingSlots> Stats{};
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
    bool FrameHasSixWayLight = false;
    std::vector<ParticleMeshInstanceRange> MeshInstances;
    core::Vec3 FrameCameraMove{0.0f, 0.0f, 0.0f};
    std::vector<u32> EmitterRuns;
    std::vector<u32> RunSlotCounts;
};

inline constexpr f32 WaterRippleLifeSec = 12.0f;

struct WaterRippleStep {
    f32 DeltaSec = 0.0f;
    u32 FirstContact = 0;
    u32 ContactCount = 0;
};

struct WaterRippleState {
    std::array<GraphTexture, 2> Heights{};
    u32 Newest = 0;
    f32 LifeLeftSec = 0.0f;  // the surface is still once it runs out
    bool StartsStill = true;
    core::WorldPosition64 Corner{};
    core::IVec2 WindowMoveCells{0, 0};
    FrameRingBuffer Contacts{"WaterContactBuffer"};
    std::vector<WaterRippleStep> FrameSteps;
    u64 LastTick = 0;
};

struct WeatherState {
    GraphTexture SkyCover;
    bool SkyCoverDrawn = false;
    bool DrawsSkyCover = false;
    u64 SkyCoverFrame = 0;
    core::WorldPosition64 SkyCoverCenter{};
    core::Vec3 SkyCoverFall = -core::Axis::Up;
    core::Mat4 SkyCoverViewProj{1.0f};
};

struct SeaState {
    std::optional<u32> GridFirstIndex;
    // Slope along x and z, foam, and the mean square of the slopes; mips keep all of them right in the distance.
    std::array<std::array<SampledTexture, SeaPatchCount>, FrameRingSlots> Waves{};
    FrameRingBuffer Points{"SeaPoints"};
    // The beach on the GPU: the height of its ground, then the arrivals at each baked level.
    std::shared_ptr<const asset::SeaShoreMap> Shore;
    std::vector<SampledTexture> ShoreTextures;
    u32 DeformedVertexBase = 0;
    u32 OutputVertexBase = 0;
    f64 LastTimeSec = 0.0;
    SeaMeshPushConstants FrameMesh{};
};

struct RenderTargetState {
    GraphTexture WindowColor;
    GraphTexture WindowDepth;
    GraphBuffer ReadbackBuffer;
    GraphTexture ViewportColor;
    GraphTexture ViewportDepth;
    GraphTexture HdrSceneColor;
    GraphTexture Velocity;
    GraphTexture ToneMappedColor;
    GraphTexture SelectionMask;
    GraphTexture ParticleReactive;
    GraphTexture ParticleRefractionShift;
    GraphTexture RefractedHdrColor;
    std::array<GraphTexture, 2> TaaHistory{};
    u32 TaaHistoryFrames = 0;
    GraphTexture PrepassDepth;
    GraphTexture PrepassNormalRoughness;
    GraphTexture ReflectionDepth;
    GraphTexture ToonHairDepth;
    GraphTexture ToonFaceDepth;
    std::array<GraphTexture, 2> ScreenOcclusion{};
    GraphTexture TracedSunVisibility;
    GraphTexture SunVisibility;
    // What surfaces scatter and what they reflect, in this order.
    std::array<GraphTexture, 2> TracedPanelBlocked{};
    std::array<GraphTexture, 2> PanelVisibility{};
    GraphTexture GiLookup;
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
    SampledTexture ToonRampAtlas;
    SampledTexture ToonMatCap;
    SampledTexture ColorLut;
    SampledTexture TonyLut;
    SampledTexture AreaLightTable;
    std::array<RenderToonRampRow, ToonRampRowCount> BakedToonRampRows{};
    core::Vec3 BakedToonCoolTint{0.78f, 0.84f, 1.0f};
    f32 BakedToonCoolBlend = 0.0f;
    u64 ToonRampBakeCount = 0;
    u64 UploadedLutRevision = 0;
    u32 UploadedLutSize = 0;
    bool ToonMatCapBaked = false;
    bool TonyLutAttempted = false;
};

// Everything the image-based lighting cubemaps are baked from.
struct IblBakeInputs {
    core::Vec3 SunDirection = core::Axis::Up;
    bool SunLit = false;
    core::Vec3 SkyZenithColor{0.0f};
    core::Vec3 SkyHorizonColor{0.0f};
    core::Vec3 GroundColor{0.0f};
    u32 SkyTextureBindless = rhi::Device::InvalidBindlessIndex;
    f32 SkyYawRadians = 0.0f;
    u32 SampleCount = 0;
    std::optional<RenderSkyAtmosphereSettings> SkyAtmosphere;
    f32 CameraRadiusKm = 0.0f;
    GpuClouds Clouds;
    SkyCubeSizes CubeSizes{};

    [[nodiscard]] bool HasSkyTexture() const noexcept {
        return SkyTextureBindless != rhi::Device::InvalidBindlessIndex;
    }
};

struct SkyCubes {
    SampledTexture Sky;
    SampledTexture Irradiance;
    SampledTexture Prefiltered;
    // What Sky and Prefiltered were created with.
    SkyCubeSizes Sizes{};
};

struct SkyRefresh {
    IblBakeInputs Inputs;
    u32 Step = 0;
};

struct IblState {
    // One set is shown while a refresh draws the other. The second one exists from the first change of the sky on.
    std::array<SkyCubes, 2> Cubes{};
    u32 ShownCubes = 0;
    SampledTexture BrdfLut;
    SampledTexture SkyTransmittance;
    SampledTexture SkyMultiScattering;
    SampledTexture SkyTable;
    SampledTexture AirTable;
    // Exists from the first scene with clouds on.
    SampledTexture CloudNoise;
    // The camera's distance from the planet's center that the tables were drawn for. None without an atmosphere.
    std::optional<f32> TablesRadiusKm;
    bool BrdfLutBaked = false;
    std::optional<IblBakeInputs> BakedFrom;
    std::optional<SkyRefresh> Refresh;
    u32 FinishedRefreshes = 0;

    [[nodiscard]] bool HasSkyTexture() const noexcept {
        return BakedFrom.has_value() && BakedFrom->HasSkyTexture();
    }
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
    core::Vec4 LastCascadeSplits{0.0f};
    GraphTexture LocalShadowAtlas;
    u32 LocalShadowAtlasResolution = 0;
    FrameRingBuffer LocalShadowRing{"LocalShadows"};
    std::vector<LocalShadowCandidate> ShadowCandidates;
    std::vector<LocalShadowTile> ShadowTiles;
    std::vector<GpuLocalShadow> CpuLocalShadows;
    std::vector<LocalShadowView> LocalShadowViews;
};

struct FrameBufferState {
    FrameRingBuffer Globals{"SceneGlobals"};
    FrameRingBuffer ActiveMorphs{"ActiveMorphs"};
    FrameRingBuffer ToneCurve{"ToneCurve"};
    std::array<GraphBuffer, FrameRingSlots> InstanceBuffers{};
    std::array<GraphBuffer, FrameRingSlots> IndirectBuffers{};
    std::array<GraphBuffer, FrameRingSlots> DrawCountBuffers{};
    usize InstanceCapacity = 0;
};

// Which lights or decals touch each cluster of the view, as the shaders read it.
struct ClusterRings {
    FrameRingBuffer Grid;
    FrameRingBuffer Indices;

    ClusterRings(const char* GridName, const char* IndicesName)
        : Grid(GridName)
        , Indices(IndicesName) {}

    [[nodiscard]] bool Upload(rhi::Device& Device, u32 RingSlot, const LightClusterResult& Clusters) {
        return Grid.Upload(Device, RingSlot, std::as_bytes(std::span(Clusters.ClusterOffsetCount))) &&
            Indices.Upload(Device, RingSlot, std::as_bytes(std::span(Clusters.LightIndices)));
    }
};

[[nodiscard]] inline LightClusterView ClusterViewOf(const CameraData& Camera) {
    return LightClusterView{
        .Shape = Camera.ComputeViewShape(),
        .NearPlane = Camera.NearPlane,
        .FarPlane = Camera.FarPlane,
    };
}

inline constexpr u32 NoToonKeyLight = 0xFFFFFFFFu;

struct LightClusterState {
    LightClusterGrid ClusterGrid{};
    LightClusterResult ClusterScratch{};
    std::vector<GpuLocalLight> CpuLocalLights;
    std::vector<LightClusterSphere> CpuLightSpheres;
    FrameRingBuffer LocalLightRing{"LocalLights"};
    ClusterRings Clusters{"LightClusterGrid", "LightClusterIndices"};
    LightClusterStats LastClusterStats{};
    u32 LastToonKeyLightIndex = NoToonKeyLight;
};

struct DecalState {
    struct BanksTexture {
        std::shared_ptr<const asset::RiverBanks> Banks;
        SampledTexture WetHeights;
    };

    std::vector<BanksTexture> Banks;
    LightClusterResult ClusterScratch{};
    std::vector<GpuDecal> CpuDecals;
    std::vector<LightClusterBox> CpuBoxes;
    FrameRingBuffer DecalRing{"Decals"};
    ClusterRings Clusters{"DecalClusterGrid", "DecalClusterIndices"};
};

struct VolumetricFogState {
    std::array<GraphBuffer, 2> FogScatter{};
    GraphBuffer FogIntegrated;
    GraphBuffer FogRaw;
    FrameRingBuffer FogParamsRing{"FogParams"};
    GpuFogParams CpuFogParams{};
    std::vector<LocalShadowCandidate> BeamCandidates;
    u32 FogCurrentIndex = 0;
    bool FogActive = false;
    bool FogHistoryValid = false;
    std::vector<f32> FogLightSignature;
    core::Vec4 FogHistoryDepthParams{0.0f, 0.0f, 0.0f, 0.0f};
    std::array<u32, 3> FogHistoryGrid{0u, 0u, 0u};
};

struct RayMeshSlice {
    u32 FirstIndex = 0;
    u32 IndexCount = 0;
    bool AlphaMask = false;
    bool Deformed = false;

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

// What decides the light the probes gather. Never the view: the probes keep their light when only the camera moves.
struct ProbeGiLightInputs {
    core::Vec3 SunDirection{0.0f};
    f32 CameraExposure = 0.0f;
    f32 CameraExposureEv100 = 0.0f;
    RenderEnvironmentSettings Environment{};
    f32 LightningIlluminance = 0.0f;
    core::Vec3 LightningDirection{0.0f};
    RenderGiSettings Gi{};
    RenderAdvancedSettings Advanced{};
    std::vector<RenderObject> Objects;
    std::vector<RenderLocalLight> LocalLights;
    std::vector<RenderReflectionProbe> ReflectionProbes;
    // Index and mask of the instances that probe rays can hit.
    std::vector<std::pair<u32, u8>> RayInstances;
    u64 AssetContentRevision = 0;

    [[nodiscard]] bool operator==(const ProbeGiLightInputs&) const = default;
};

struct ProbeGiState {
    ProbeGiAtlas IrradianceAtlas{};
    ProbeGiAtlas DistanceAtlas{};
    GraphBuffer Irradiance;
    GraphBuffer Distance;
    GraphBuffer ProbeStates;
    GraphBuffer Rays;
    FrameRingBuffer VolumeRing{"GiVolumes"};
    std::vector<GpuGiVolume> CpuVolumes;
    std::vector<GiVolumeKey> LayoutKeys;
    std::vector<GiVolumeKey> UnlitVolumes;
    f32 AtlasExposure = 1.0f;
    bool ResetProbes = false;
    // Kept from the last settled image until a frame has other light, so that the next one need not wait again.
    std::optional<ProbeGiLightInputs> SettledLight;
    u32 SettledFrames = 0;
    u32 TotalProbes = 0;
    GiProbeUpdateRange Update{};
    u32 RaysPerProbe = 0;
    bool Active = false;

    void ForgetSettledLight() noexcept {
        SettledLight.reset();
        SettledFrames = 0;
    }
};

struct RayMesh {
    rhi::AccelerationStructureHandle BottomLevel{};
    u64 LastUsedFrame = 0;
};

// All instances of a mesh share its first structure. Characters differ in their poses, so each takes the next one, no
// matter which of them had it in the last frame: a character that comes or goes makes no other build its own again.
struct RayMeshSet {
    std::vector<RayMesh> Meshes;
    usize TakenByCharacters = 0;
};

// The meshes rays can hit. Probe GI and reflections trace it, and it is built when either of them runs.
struct RaySceneState {
    bool Active = false;
    std::map<std::vector<RayMeshSlice>, RayMeshSet> Meshes;
    std::vector<rhi::BottomLevelBuild> Builds;
    u64 GeometryRevision = 0;
    rhi::AccelerationStructureHandle TopLevel{};
    u32 TopLevelCapacity = 0;
    std::vector<rhi::AccelerationStructureInstance> Instances;
};

// The bones of one tick on the GPU.
struct TickPaletteBuffer {
    std::shared_ptr<const BonePaletteList> Palettes;
    GraphBuffer Matrices;
    // The CPU writes into the memory the GPU reads, so nothing new is written while a frame may still read it.
    std::optional<u32> ReadByRingSlot;  // the last frame that read them, until it is finished
};

struct DeformState {
    // A frame blends between two ticks, and so did the frame before it.
    static constexpr usize PalettesPerFrame = 4;
    std::array<TickPaletteBuffer, PalettesPerFrame * FrameRingSlots> TickPalettes;
    GraphBuffer BonePalette;  // blended: the current poses, then the previous ones
    FrameRingBuffer Jobs{"DeformJobs"};
    GraphBuffer DeformedVertexBuffer;
};

struct AutoExposureState {
    GraphBuffer LuminanceHistogramBuffer;
    GraphBuffer ExposureStateBuffer;
    GraphBuffer LuminanceGridBuffer;
    GraphBuffer ExposureOffsetGridBuffer;
    bool ExposureInitialized = false;
};

struct UiTexture {
    SampledTexture Gpu{};
    usize SizeBytes = 0;
};

struct UiImage {
    asset::TextureLease Lease{};
    std::optional<UiImageTextureInfo> Info;
    bool Failed = false;
};

inline constexpr usize UiDrawLayerCount = 2;

struct OverlayState {
    FrameRingBuffer DebugLines{"DebugLineVertices", rhi::BufferUsage::Vertex};
    FrameRingBuffer UiVertices{"UiVertices", rhi::BufferUsage::Vertex};
    FrameRingBuffer UiIndices{"UiIndices", rhi::BufferUsage::Index};
    // What SetUiDrawList gave for the next frame, by UiDrawLayer.
    std::array<core::UiDrawList, UiDrawLayerCount> NextLists{};
    std::vector<UiTexture> UiTextures;
    std::map<std::string, UiImage, std::less<>> UiImages;
};

// Where the draws of one UI layer are in the frame's vertex and index buffer.
struct UiLayerDraws {
    std::vector<core::UiDrawCommand> Commands;
    core::Vec2 DisplaySize{0.0f, 0.0f};
    i32 FirstVertex = 0;
    u32 FirstIndex = 0;
    u32 IndexCount = 0;
};

struct WindState {
    core::Vec2 TravelM{0.0f, 0.0f};
    f32 TimeSec = 0.0f;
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
    // The depth-tested lines come first in the debug line buffer.
    u32 DepthTestedLineVertices{0};
    u32 LineVertices{0};
    std::array<UiLayerDraws, UiDrawLayerCount> UiLayers{};
    core::Vec3 SafeSun = core::Axis::Up;
    u32 PbrInstanceCount{0};
    u32 TotalPbrTriangles{0};
    u32 MeshCopiesDrawn{0};
    bool CopiesCastShadows{false};
    std::array<bool, interop::MainViewCount> MainViewHasInstances{};
    std::vector<GpuInstanceData> CpuInstances{};
    std::vector<GpuActiveMorphChannel> CpuActiveMorphs{};
    std::vector<GpuDeformJob> DeformJobs{};
    u32 DeformedVertexCount = 0;
    bool RaysHitCharacters = false;
    std::vector<ExplicitDraw> TransparentDraws{};
    std::vector<ExplicitDraw> CustomOpaqueDraws{};
    std::vector<TransparentRun> TransparentRuns{};
    std::vector<ExplicitDraw> SeeThroughDraws{};
    std::vector<ExplicitDraw> FaceDepthDraws{};
    std::vector<SelectedOutlineDrawItem> SelectedDraws{};
    u32 ToonInstanceCount{0};
    u32 ShadowCharacterCount{0};
    std::unordered_map<u64, u32> ShadowCharacterIds;
    u32 OutlineInstanceCount{0};
    u32 HairStencilInstanceCount{0};
    bool RunSceneBehindCopy{false};
    bool RunHairDepth{false};
    bool RunOcclusionCulling{false};
    bool RunSeeThrough{false};
    bool RunFaceDepth{false};
    bool RunScreenOcclusion{false};
    bool RunScreenReflections{false};
    bool RunSunVisibility{false};
    bool RunPanelVisibility{false};
    bool RunGiLookup{false};
    core::Vec2 ScreenJitterNdc{0.0f, 0.0f};
    const RendererPipelines* SurfacePipelines = nullptr;
    RenderToonSettings ToonConfig{};
    u32 RingSlot{0};
    u32 ViewW{0};
    u32 ViewH{0};
    core::Vec2 ViewSize{1.0f, 1.0f};
    core::Vec2 InverseViewSize{1.0f, 1.0f};
    CameraData Camera{};
    u32 ActiveCascadeCount{0};
    std::array<core::Mat4, 4> CascadeMatrices{};
    core::Vec4 CascadeSplits{0.0f};
    core::Mat4 UnjitteredViewProj{1.0f};
    std::array<core::Vec4, 6> CameraPlanes{};
    core::WorldPosition64 PreviousCameraOrigin{0.0, 0.0, 0.0};
    GraphTexture* ViewportColor = nullptr;
    GraphTexture* ViewportDepth = nullptr;
    GraphTexture* LocalShadowAtlas = nullptr;
    GraphTexture* ParticleReactive = nullptr;
    GraphTexture* ReflectionDepth = nullptr;
    BloomChainFrame BloomFrame{};
    BloomChainFrame DiffusionFrame{};
    GraphTexture* ResolvedHdr = nullptr;
    RenderPostProcessSettings PostConfig{};
    bool RawVisualizationMode{false};
    bool RunLocalExposure{false};

    // Whether the depth prepass also writes the normal and the roughness of each surface.
    [[nodiscard]] bool NeedsNormalRoughness() const noexcept {
        // Custom surfaces enter the prepass with the shader that writes it.
        return RunScreenReflections || RunPanelVisibility || RunGiLookup || !CustomOpaqueDraws.empty();
    }
};

// What ScreenSpace.slang needs from the push constants of a pass to turn the depth image into positions.
template <typename PushType>
void SetViewShape(PushType& Push, const FrameState& F) {
    const ViewShape View = F.Camera.ComputeViewShape();
    Push.DepthInverseResolution = F.InverseViewSize;
    Push.JitterNdc = F.ScreenJitterNdc;
    Push.NearPlane = F.Camera.NearPlane;
    Push.FarPlane = F.Camera.FarPlane;
    Push.HalfSlopeX = View.HalfSlope.x;
    Push.HalfSlopeY = View.HalfSlope.y;
    Push.HalfOffsetX = View.HalfOffset.x;
    Push.HalfOffsetY = View.HalfOffset.y;
    Push.Orthographic = F.Camera.Orthographic ? 1u : 0u;
}

struct ActiveMorphRange {
    u32 Offset = 0u;
    u32 Count = 0u;
};

struct PrepassPipelineSet {
    rhi::GraphicsPipelineHandle SingleSided{};
    rhi::GraphicsPipelineHandle DoubleSided{};
    rhi::GraphicsPipelineHandle HairStencil{};
};

}  // namespace plana::render
