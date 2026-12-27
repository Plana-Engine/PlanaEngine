// Every struct and constant the renderer shares with its shaders, written once: C++ includes this file and Slang
// imports it as a module, so the two sides cannot disagree. Shader buffers use scalar layout, which places these member
// types as C++ does.
#include "RenderModes.slang"

#ifdef __cplusplus
#pragma once

#include <array>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::render {

using core::Mat4;
using core::IVec2;
using core::UVec2;
using core::UVec4;
using core::Vec2;
using core::Vec3;
using core::Vec4;
template <typename ElementType, usize Count>
using Array = std::array<ElementType, Count>;
#else
typealias u32 = uint;
typealias i32 = int;
typealias f32 = float;
typealias Mat4 = float4x4;
typealias IVec2 = int2;
typealias UVec2 = uint2;
typealias UVec4 = uint4;
typealias Vec2 = float2;
typealias Vec3 = float3;
typealias Vec4 = float4;
#endif

static const u32 InvalidBindlessIndex = 0xFFFFFFFFu;

// Texels around the 90 degrees of a point light's shadow face: 2.5 of normal offset and 2.5 of filter.
static const f32 PointShadowGuardTexels = 5.0f;

// The air of the Earth (S. Hillaire, EGSR 2020), in kilometers. The colors of the Rayleigh scattering and the ozone
// are averages over the wavelengths that each channel sees. The usual values are those of 680, 550 and 440 nm, which
// make the light after sunset twice as red as a sum over the whole spectrum does.
static const f32 GroundRadiusKm = 6360.0f;
static const f32 AtmosphereRadiusKm = 6460.0f;
inline Vec3 RayleighScatteringPerKm() {
    return {0.007246f, 0.013763f, 0.032528f};
}
static const f32 RayleighHeightKm = 8.0f;
static const f32 MieScatteringPerKm = 0.003996f;
static const f32 MieExtinctionPerKm = 0.00444f;
static const f32 MieHeightKm = 1.2f;
inline Vec3 OzoneAbsorptionPerKm() {
    return {0.002452f, 0.001787f, 0.0f};
}
static const f32 OzoneCenterKm = 25.0f;
static const f32 OzoneHalfWidthKm = 15.0f;
// The tables and the sky cube hold the light of a sun this strong. Half floats would show steps in the light after
// sunset for a sun of 1.
static const f32 SkyTableLight = 1024.0f;
static const u32 SkyTableWidth = 200u;
static const u32 SkyTableHeight = 100u;
// The air in front of things: directions like in the sky table, once per distance, side by side.
static const u32 AirTableWidth = 32u;
static const u32 AirTableHeight = 48u;
static const u32 AirTableSlices = 32u;
static const f32 AirTableReachKm = 32.0f;
// The high clouds are flat: a repeating pattern on a shell around the planet.
static const f32 CloudHeightKm = 8.0f;
static const u32 CloudNoiseDimension = 512u;
static const u32 CloudNoiseMips = 6u;
// Clouds that stand near the horizon, drawn from one texture that goes around the camera a few times.
static const f32 CloudTowerDistanceKm = 26.0f;
static const f32 CloudTowerHeightKm = 9.0f;
static const u32 CloudTowerRepeats = 2u;
static const u32 CloudTowersWidth = 4096u;
static const u32 CloudTowersHeight = 512u;

static const u32 ParticleFlagLit = 1u;
static const u32 ParticleFlagAdditive = 2u;
static const u32 ParticleFlagRibbon = 4u;
static const u32 ParticleFlagMesh = 8u;
static const u32 ParticleFlagMaterial = 16u;
static const u32 ParticleFlagRefraction = 32u;
static const u32 ParticleFlagStanding = 64u;
static const u32 ParticleFlagSixWayLight = 128u;
static const u32 ParticleFlagFacesEffect = 256u;
static const u32 ParticleFlagSpawnsAlongPath = 512u;
static const u32 ParticleFlagAlignedMask = 1024u;
static const u32 ParticleFlagShadesEffect = 2048u;
static const u32 ParticleRibbonDrawBit = 0x80000000u;

static const u32 RayMaskStatic = 1u;
static const u32 RayMaskMoving = 2u;
static const u32 RayMaskShadowCaster = 8u;
static const u32 RayMaskLightSource = 4u;
// A light with a source mesh takes its shadows from these; its shadow map leaves out light sources too.
static const u32 RayMaskShadowCasterNoLightSource = 16u;

// RadianceAndType.w of a local light. The radiance is candelas, or nits for a rectangle.
static const f32 LocalLightPoint = 0.0f;
static const f32 LocalLightSpot = 1.0f;
static const f32 LocalLightSpotBeam = 2.0f;
static const f32 LocalLightRect = 3.0f;

static const u32 ScreenOcclusionFlagAo = 1u;
static const u32 ScreenOcclusionFlagContact = 2u;

// The square of water around the camera that takes ripples.
static const u32 WaterRippleCells = 512u;
static const f32 WaterRippleCellM = 0.04f;
static const f32 WaterRippleSpeedMps = 0.75f;
static const f32 WaterRippleSmoothing = 0.03f; // calms waves too short for the cells
static const f32 WaterContactStrength = 0.35f;

// The waves of the sea: patches of water that repeat, each finer than the one before.
static const u32 SeaPatchCount = 3u;
static const u32 SeaPatchCells = 128u;
// The grid the sea is drawn on: circles around the camera, wider apart the farther away they are. Most spokes lie where
// the camera looks.
static const u32 SeaGridCircles = 432u;
static const u32 SeaGridSpokes = 512u;

// How the waves come ashore. Places are on the sea, along its x and z.
struct GpuSeaShore {
    u32 GroundBindless = InvalidBindlessIndex;
    u32 LowerLevelBindless = InvalidBindlessIndex; // SeaShoreArrival of the baked levels around the sea's
    u32 HigherLevelBindless = InvalidBindlessIndex;
    f32 LevelBlend = 0.0f;
    f32 LevelM = 0.0f; // of the still water over the terrain of the beach
    Vec2 OriginM = {0.0f, 0.0f}; // of that terrain
    Vec2 AxisX = {1.0f, 0.0f};
    Vec2 MinM = {0.0f, 0.0f}; // on the terrain
    Vec2 SizeM = {1.0f, 1.0f};
    f32 WaveHeightM = 0.0f;
    f32 PeriodSec = 1.0f;
    i32 WaveNumber = 0; // of the wave that came ashore first, and how long ago it did
    f32 TimeInWaveSec = 0.0f;
};

static const u32 LocalExposureTilesX = 32u;
static const u32 LocalExposureTilesY = 18u;
static const u32 LocalExposureSlices = 32u;

static const u32 ShadingModelLitPbr = 0u;
static const u32 ShadingModelUnlit = 1u;
static const u32 ShadingModelToon = 2u;

static const u32 PartRoleNone = 0u;
static const u32 PartRoleFace = 1u;
static const u32 PartRoleSkin = 2u;
static const u32 PartRoleHair = 3u;
static const u32 PartRoleEye = 4u;
static const u32 PartRoleBrow = 5u;
static const u32 PartRoleCloth = 6u;
static const u32 PartRoleMetal = 7u;

static const u32 ToonFlagDisableOutline = 1u;
static const u32 ToonFlagHasShadeColor = 2u;
static const u32 ToonFlagDisableSeeThrough = 4u;
static const u32 ToonFlagEyeParallax = 8u;
static const u32 ToonFlagFabricSheen = 16u;
static const u32 ToonFlagFaceFeatureMap = 32u;
static const u32 ToonFlagPaintedEyeHighlights = 64u;

static const u32 InstanceFlagCastShadow = 1u;
static const u32 InstanceFlagHasExtra = 2u;
static const u32 InstanceFlagColor0 = 4u;
static const u32 InstanceFlagUv1 = 8u;
static const u32 InstanceFlagOverrideShading = 16u;
static const u32 InstanceOverrideModelShift = 5u;
static const u32 InstanceOverrideModelMask = 3u;
static const u32 InstanceFlagDoubleSided = 128u;
static const u32 InstanceFlagDeformed = 256u;
static const u32 InstanceFlagAlphaBlend = 1024u;
static const u32 InstanceFlagHairStencil = 2048u;
static const u32 InstanceFlagParticle = 4096u;
static const u32 InstanceFlagOutline = 8192u;
static const u32 InstanceFlagOutlineNormal = 16384u;
static const u32 InstanceLodLevelShift = 15u;
static const u32 InstanceLodLevelMask = 3u;
static const u32 InstanceFlagCustomShader = 131072u;
static const u32 InstanceFlagToon = 262144u;
static const u32 InstanceFlagLightSource = 524288u;
// Shadow maps need its fragment shader: it has holes, or its character goes into the caster map.
static const u32 InstanceFlagCasterNeedsFragment = 1048576u;
static const u32 InstanceFlagAlphaMask = 2097152u;

static const u32 MaterialFlagAlphaMask = 1u;
static const u32 MaterialFlagDoubleSided = 2u;
static const u32 MaterialFlagAlphaBlend = 4u;
static const u32 MaterialFlagWorldGrid = 8u;

static const u32 CheckerSquaresPerUv = 8u;

static const u32 PassFlagSeeThrough = 1u;
static const u32 PassFlagNoSceneDepth = 2u;
static const u32 PassFlagNoScreenSpaceTextures = 4u;
static const u32 PassFlagWireframe = 8u;
static const u32 PassFlagApplyFog = 16u;

static const u32 CullFilterShadowCasters = 1u;
static const u32 CullFilterSingleSided = 2u;
static const u32 CullFilterDoubleSided = 4u;
static const u32 CullFilterOutline = 8u;
static const u32 CullFilterHairStencil = 16u;
static const u32 CullFilterStaticOnly = 32u;
static const u32 CullFilterToon = 64u;
static const u32 CullFilterWithoutToon = 128u;
static const u32 CullFilterWithoutLightSources = 256u;
static const u32 CullFilterDepthOnlyCasters = 512u;
static const u32 CullFilterFragmentCasters = 1024u;
static const u32 CullFilterStopsRain = 2048u;
static const u32 CullFilterAlphaMask = 4096u;
static const u32 CullFilterWithoutAlphaMask = 8192u;

static const u32 MainBucketDoubleSidedBit = 1u;
static const u32 MainBucketToonBit = 2u;
static const u32 MainBucketAlphaMaskBit = 4u;

static const u32 OcclusionPhaseEarly = 0u;
static const u32 OcclusionPhaseLate = 1u;
static const u32 OcclusionStatOccluded = 0u;
static const u32 OcclusionStatLateDrawn = 1u;

static const u32 GiRayGroupSize = 32u;
static const u32 GiMaxRaysPerProbe = 256u;
static const u32 GiIrradianceTexels = 8u;
static const u32 GiDistanceTexels = 16u;
static const u32 GiMaxVolumes = 8u;
static const u32 GiMaxProbes = 16384u;
static const u32 GiMaxProbesPerAxis = 64u;
static const u32 GiAtlasProbesPerRow = 128u;

static const u32 ShapeKindRect = 1u;
static const u32 ShapeKindSdfText = 2u;
static const u32 ShapeKindVideoRect = 3u;

static const u32 FogBeamMethodMask = 3u;
static const u32 FogFlagXyJitter = 4u;

enum class DepthPyramidSource : u32 {
    SceneDepth,
    PreviousLevel,
};

enum class ReflectionProbeCaptureStep : u32 {
    CopyFace,
    Downsample,
};

enum class IblBakeMode : u32 {
    Sky,
    Irradiance,
    Prefilter,
    BrdfLut,
};

enum class BloomStep : u32 {
    Prefilter,
    Downsample,
    Upsample,
};

struct GpuMaterialData {
    Vec4 BaseColorFactor = {1.0f, 1.0f, 1.0f, 1.0f};
    Vec4 EmissiveNitsAndNormalScale = {0.0f, 0.0f, 0.0f, 1.0f};
    Vec4 PbrFactors = {0.0f, 0.85f, 1.0f, 0.5f};
    u32 AlbedoBindlessIndex = 0;
    u32 NormalBindlessIndex = 0;
    u32 OrmBindlessIndex = 0;
    u32 EmissiveBindlessIndex = 0;
    u32 CustomBindlessIndex = 0;
    u32 ShadingModel = 0;
    u32 MaterialFlags = 0;
    u32 PartRole = 0;
    Vec4 CustomParams = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec4 ToonParams = {1.0f, 1.0f, 1.0f, 1.0f};
    Vec4 ShadeColorFactor = {1.0f, 1.0f, 1.0f, 1.0f};
    Vec4 OutlineColor = {0.0f, 0.0f, 0.0f, 0.0f};
    u32 RampBindlessIndex = InvalidBindlessIndex;
    u32 FaceSdfBindlessIndex = InvalidBindlessIndex;
    u32 MatCapBindlessIndex = InvalidBindlessIndex;
    u32 ToonFlags = 0;
    Vec4 DielectricSpecular = {0.04f, 0.04f, 0.04f, 1.0f};
    Vec4 ClearcoatAndRelief = {0.0f, 0.0f, 0.0f, 0.0f};
    u32 DetailNormalBindlessIndex = InvalidBindlessIndex;
    f32 DetailUvScale = 8.0f;
    f32 DetailNormalScale = 1.0f;
    u32 ToonControlBindlessIndex = InvalidBindlessIndex;
    // In a wind of 10 m/s: how many metres the top of a plant 1 m tall leans, and how far its leaves tremble.
    f32 WindBend = 0.0f;
    f32 WindFlutterM = 0.0f;
    // How much of the light on one side of a leaf shines out of the other.
    f32 Translucency = 0.0f;
    u32 CustomMaskBindlessIndex = InvalidBindlessIndex; // the material's custom_mask_texture
    // The materials that this one mixes, by their places in the material table.
    Array<u32, 4> LayerMaterials = {
        InvalidBindlessIndex,
        InvalidBindlessIndex,
        InvalidBindlessIndex,
        InvalidBindlessIndex,
    };
    f32 ShadingShift = 0.0f;
    u32 Reserved0 = 0;
    u32 Reserved1 = 0;
    u32 Reserved2 = 0;
    Vec4 SkinUnderFabric = {0.0f, 0.0f, 0.0f, 0.0f};
};

struct LinePushConstants {
    Mat4 CameraRelativeViewProj = Mat4(1.0f);
};

struct GpuActiveMorphChannel {
    u32 TargetIndex = 0;
    f32 Weight = 0.0f;
    f32 PreviousWeight = 0.0f;
    u32 Reserved = 0;
};

// One of the many places where a mesh stands, in the space of its entity.
struct GpuMeshCopy {
    Vec4 PositionAndScale = {0.0f, 0.0f, 0.0f, 1.0f};
    // The vector part of a rotation whose scalar part is not negative, and from which distance on it is not seen.
    Vec4 RotationAndVisibleM = {0.0f, 0.0f, 0.0f, 0.0f};
};

struct GpuInstanceData {
    Mat4 CameraRelativeModel = Mat4(1.0f);
    Mat4 PreviousCameraRelativeModel = Mat4(1.0f);
    Vec4 BoundingSphere = {0.0f, 0.0f, 0.0f, 1.0f};
    Vec4 TintColor = {1.0f, 1.0f, 1.0f, 1.0f};
    u32 FirstIndex = 0;
    u32 IndexCount = 0;
    i32 BaseVertex = 0;
    u32 MaterialIndex = 0;
    Vec2 UvScale = {1.0f, 1.0f};
    u32 Flags = 0;
    u32 ExtraVertexBase = 0;
    u32 DeformedVertexBase = 0;
    // What the material's nits are multiplied by.
    Vec3 EmissionScale = {1.0f, 1.0f, 1.0f};
    // Index of the light that shines from this mesh.
    u32 SourceOfLight = 0xFFFFFFFFu;
    Vec4 FaceCenterAndRadius = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec4 FaceForward = {0.0f, 0.0f, -1.0f, 0.0f}; // w: this frame's character id, 0 for none
    Vec4 FaceRight = {1.0f, 0.0f, 0.0f, 0.0f}; // w: packed eye look
    Vec4 ShaderParams = {0.0f, 0.0f, 0.0f, 0.0f};
    // A draw repeats the mesh this many times. With no first copy it stands once, where the model matrix says.
    u32 CopyCount = 1;
    u32 FirstCopy = 0xFFFFFFFFu;
    // Where the mesh stands in each copy; the model matrix then holds the space of the copies.
    Mat4 CopyLocalModel = Mat4(1.0f);
};

struct GpuClouds {
    // The sunlight that reaches the high clouds, the feet and the tops of the towers, per unit of light above the
    // atmosphere. The tops still glow after the sun has set for the feet.
    Vec3 SunOnLayer = {0.0f, 0.0f, 0.0f};
    f32 Cover = 0.0f;
    Vec3 SunOnTowerFeet = {0.0f, 0.0f, 0.0f};
    u32 TowersBindless = InvalidBindlessIndex;
    Vec3 SunOnTowerTops = {0.0f, 0.0f, 0.0f};
    u32 AirTableBindless = InvalidBindlessIndex;
    // Where the camera is in the pattern, from 0 to 1.
    Vec2 PatternOffset = {0.0f, 0.0f};
    u32 NoiseBindless = InvalidBindlessIndex;
};

struct GpuSceneGlobals {
    Mat4 CameraRelativeViewProj = Mat4(1.0f);
    Mat4 UnjitteredViewProj = Mat4(1.0f);
    Mat4 PreviousUnjitteredViewProj = Mat4(1.0f);
    Mat4 InverseViewProj = Mat4(1.0f);
    Array<Mat4, 4> CascadeViewProj = {
        Mat4(1.0f),
        Mat4(1.0f),
        Mat4(1.0f),
        Mat4(1.0f),
    };
    Vec4 CascadeEndDistances = {12.0f, 28.0f, 55.0f, 85.0f};
    Vec4 DirectionToSunAndIntensity = {0.55f, 0.80f, 0.65f, 3.2f};
    Vec4 SunColorAndIblIntensity = {1.0f, 0.96f, 0.90f, 1.0f};
    Vec4 SkyHorizonColor = {0.58f, 0.74f, 0.94f, 1.0f};
    Vec4 SkyZenithColor = {0.10f, 0.27f, 0.68f, 1.0f};
    Vec4 GroundAlbedoColor = {0.14f, 0.13f, 0.12f, 1.0f};
    u32 IrradianceCubeBindless = InvalidBindlessIndex;
    u32 PrefilteredCubeBindless = InvalidBindlessIndex;
    u32 SkyCubeBindless = InvalidBindlessIndex;
    u32 BrdfLutBindless = InvalidBindlessIndex;
    u32 ShadowArrayBindless = InvalidBindlessIndex;
    u32 CascadeCount = 4;
    u32 ExtraVertexBufferBindless = InvalidBindlessIndex;
    u32 MaterialBufferBindless = InvalidBindlessIndex;
    f32 ShadowNormalBias = 0.025f;
    f32 SunShadowTexel = 1.0f / 1024.0f;
    VisualizationMode ViewMode = VisualizationMode::Lit;
    u32 ScreenOcclusionBindless = InvalidBindlessIndex;

    Mat4 CameraRelativeView = Mat4(1.0f);
    Vec4 ViewportSizeAndInverse = {1280.0f, 720.0f, 1.0f / 1280.0f, 1.0f / 720.0f};
    Vec4 CameraParams = {0.1f, 1000.0f, 0.52f, 16.0f / 9.0f};
    Vec4 ToonLightParams = {1.0f, 1.0f, 0.75f, 0.0f};
    Vec4 ToonSssTintAndStrength = {1.0f, 0.42f, 0.30f, 0.22f};
    Vec4 ToonRimColorAndStrength = {1.0f, 1.0f, 1.0f, 0.0f};
    Vec4 ToonRimParams = {0.0f, 0.06f, 0.35f, 0.0f};
    Vec4 ToonFaceParams = {0.04f, 0.8f, 0.0f, 0.0f};
    Vec4 ToonHairShadowParams = {0.0f, 0.0f, 0.12f, 0.0f};
    Vec4 ToonHairSpecularParams = {0.20f, 220.0f, 0.12f, 0.0f};
    Vec4 ToonHairSpecularParams2 = {0.06f, 40.0f, -0.18f, 0.0f};
    Vec4 ToonEyeParams = {0.035f, 1.4f, 180.0f, 0.0f};
    Vec4 ToonSpecularParams = {0.85f, 0.65f, 0.0f, 0.0f};
    Vec4 ToonOutlineParams = {1.6f, 0.004f, 14.0f, 38.0f};
    Vec4 ToonOutlineColorAndBias = {0.28f, 0.22f, 0.26f, 0.0006f};
    u32 ToonRampAtlasBindless = InvalidBindlessIndex;
    u32 ToonMatCapBindless = InvalidBindlessIndex;
    u32 PrepassDepthBindless = InvalidBindlessIndex;
    f32 ToonScreenAoStrength = 0.5f;
    f32 ToonShadeSkyColorBlend = 0.0f;

    u32 LocalLightBufferBindless = InvalidBindlessIndex;
    u32 ClusterGridBindless = InvalidBindlessIndex;
    u32 ClusterLightIndexBindless = InvalidBindlessIndex;
    u32 LocalLightCount = 0;
    u32 ClusterTilesX = 1;
    u32 ClusterTilesY = 1;
    u32 ClusterSlices = 1;
    u32 ToonKeyLightIndex = InvalidBindlessIndex;
    Vec4 ClusterZParams = {0.0f, 0.0f, 0.0f, 0.0f};

    u32 LocalShadowBufferBindless = InvalidBindlessIndex;
    u32 LocalShadowAtlasBindless = InvalidBindlessIndex;
    u32 LocalShadowCount = 0;
    f32 LocalShadowAtlasTexel = 0.0f;

    Vec4 ToonIndirectParams = {0.35f, 1.0f, 0.45f, 0.6f};
    Vec4 ToonIndirectRangeAndOutline = {0.6f, 1.25f, 0.0f, 0.6f};

    Vec4 ToonLightLimitParams = {1.0f, 1.0f, 2.0f, 0.12f};
    Vec4 ToonSurfaceParams = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec4 ToonSeeThroughParams = {0.18f, 0.658f, 0.293f, 0.80f};
    Vec4 ToonFabricParams = {0.35f, 0.25f, 0.0f, 0.0f};

    u32 ReflectionProbeBufferBindless = InvalidBindlessIndex;
    u32 ReflectionProbeCount = 0;
    u32 ScreenReflectionBindless = InvalidBindlessIndex;
    u32 ToonHairDepthBindless = InvalidBindlessIndex;
    u32 ToonFaceDepthBindless = InvalidBindlessIndex;
    u32 ToonLidDepthBindless = InvalidBindlessIndex;
    Vec4 ShadingEyePosition = {0.0f, 0.0f, 0.0f, 0.0f};

    u32 FogParamsBindless = InvalidBindlessIndex;
    u32 FogIntegratedBindless = InvalidBindlessIndex;
    u32 CameraOrthographic = 0;
    f32 CameraOrthographicHalfHeight = 0.0f;

    u32 DecalBufferBindless = InvalidBindlessIndex;
    u32 DecalClusterGridBindless = InvalidBindlessIndex;
    u32 DecalClusterIndexBindless = InvalidBindlessIndex;
    u32 DecalCount = 0;

    u32 GiVolumeBufferBindless = InvalidBindlessIndex;
    u32 GiVolumeCount = 0;
    u32 GiIrradianceBindless = InvalidBindlessIndex;
    u32 GiDistanceBindless = InvalidBindlessIndex;
    u32 GiProbeStateBindless = InvalidBindlessIndex;
    f32 GiSurfaceBiasFraction = 0.3f;
    f32 LocalShadowFilterScale = 1.0f;
    u32 ExposureBufferBindless = InvalidBindlessIndex;
    Array<u32, 4> CascadeCasterMapBindless = {
        InvalidBindlessIndex,
        InvalidBindlessIndex,
        InvalidBindlessIndex,
        InvalidBindlessIndex,
    };
    u32 LocalCasterMapBindless = InvalidBindlessIndex;
    u32 GiIrradianceAtlasBindless = InvalidBindlessIndex;
    u32 GiDistanceAtlasBindless = InvalidBindlessIndex;
    u32 DeformedVertexBufferBindless = InvalidBindlessIndex;
    u32 VertexBufferBindless = InvalidBindlessIndex;
    u32 IndexBufferBindless = InvalidBindlessIndex;
    u32 InstanceBufferBindless = InvalidBindlessIndex;
    u32 WaterRippleBindless = InvalidBindlessIndex;
    Vec2 WaterRippleCorner = {0.0f, 0.0f}; // camera-relative x and z
    Array<u32, SeaPatchCount> SeaWavesBindless = {InvalidBindlessIndex, InvalidBindlessIndex, InvalidBindlessIndex};
    Vec3 SeaPatchSizesM = {1.0f, 1.0f, 1.0f};
    f32 SeaLevelY = 0.0f; // of the still water, camera-relative
    Vec2 SeaAxisX = {1.0f, 0.0f}; // where the x of the sea points, along x and z of the world
    Vec2 SeaOrigin = {0.0f, 0.0f}; // camera-relative x and z
    GpuSeaShore SeaShore;
    u32 SunVisibilityBindless = InvalidBindlessIndex;
    // Turns nits into the units of the lights and the HDR image.
    f32 CameraExposure = 1.0f;
    u32 AreaLightTableBindless = InvalidBindlessIndex;
    // The local lights stand in this order: plain points and spots, points and spots with a source mesh, rectangles.
    u32 FirstLightWithSource = 0;
    u32 FirstRectLight = 0;
    // How much of the glow of a mesh shows when a light already shines from that mesh.
    f32 LightSourceShare = 1.0f;
    // Images of the visible surfaces: the light of the probes, and how much of the rect lights' light arrives.
    u32 GiLookupBindless = InvalidBindlessIndex;
    u32 RectLightDiffuseBindless = InvalidBindlessIndex;
    // The light of the whole sky from the camera, or none without an atmosphere.
    u32 SkyTableBindless = InvalidBindlessIndex;
    u32 AirTableBindless = InvalidBindlessIndex;
    f32 CameraRadiusKm = GroundRadiusKm;
    GpuClouds Clouds;
    u32 RectLightSpecularBindless = InvalidBindlessIndex;
    // Depth of the surfaces the reflections were traced from: the front pane of glass where there is one. Unset when
    // the frame has no glass, and then every reflection belongs to the opaque surface.
    u32 ReflectionDepthBindless = InvalidBindlessIndex;
    // Added to the mip level of every material texture on a visible surface.
    f32 MaterialMipBias = 0.0f;
    f32 SunShadowFilterScale = 1.0f;
    u32 MeshCopyBufferBindless = InvalidBindlessIndex;
    u32 SceneBehindColorBindless = InvalidBindlessIndex;

    Vec4 PatternOriginAndTime = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec2 WindVelocityMps = {0.0f, 0.0f}; // along x and z
    f32 WindGustStrength = 0.0f;
    // The shadow maps hold sun casters that rays do not meet.
    u32 RaysMissCasters = 0;
    // Now and in the frame before: the time, and how far the wind has carried the air along x and z within the world
    // pattern period.
    Vec2 WindSec = {0.0f, 0.0f};
    Vec4 WindTravelM = {0.0f, 0.0f, 0.0f, 0.0f};

    // The sun's light on level ground above the clouds, over pi. w: the share of the sky that clouds hide.
    Vec4 CloudSunlightAndCover = {0.0f, 0.0f, 0.0f, 0.0f};
    Mat4 SkyCoverViewProj = Mat4(1.0f);
    u32 SkyCoverBindless = InvalidBindlessIndex;
    f32 SkyCoverWidthM = 1.0f;
    f32 SkyCoverDepthM = 1.0f;
    f32 CloudTransmittance = 1.0f;
    // What the weather left on open ground, each from 0 to 1.
    f32 GroundWetness = 0.0f;
    f32 PuddleFill = 0.0f;
    f32 SnowCover = 0.0f;
    f32 RainMmPerHour = 0.0f;
    // Toward a flash of lightning. w: its light on level ground, over pi; 0 without one.
    Vec4 LightningDirectionAndLight = {0.0f, 0.0f, -1.0f, 0.0f};
    // What the weather adds to the wind of the scene.
    Vec4 WeatherWindMps = {0.0f, 0.0f, 0.0f, 0.0f};
    // The colour that light takes inside the clouds, with a luminance of one.
    Vec4 CloudColor = {1.0f, 1.0f, 1.0f, 0.0f};
    // How far the wind has carried the clouds toward +X (x) and +Z (y).
    Vec4 CloudTravelKm = {0.0f, 0.0f, 0.0f, 0.0f};
};

struct GpuGiVolume {
    Vec4 Origin = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec4 Spacing = {1.0f, 1.0f, 1.0f, 0.0f};
    UVec4 CountsAndFirst = {2u, 2u, 2u, 0u};
};

struct GiPushConstants {
    u32 GlobalsBufferBindless = InvalidBindlessIndex;
    u32 RayBufferBindless = InvalidBindlessIndex;
    u32 TotalProbes = 0;
    u32 FirstProbe = 0;
    u32 ProbeCount = 0;
    u32 RaysPerProbe = 128;
    f32 HistoryWeight = 0.98f;
    f32 FastHistoryWeight = 0.8f;
    Vec4 RayRotation = {0.0f, 0.0f, 0.0f, 1.0f};
    // Rays and the atlas hold light times this. The irradiance buffer holds it without, so it stays right when the
    // camera's exposure changes.
    f32 Exposure = 1.0f;
};

struct GpuReflectionProbe {
    Vec4 CenterAndBlendDistance = {0.0f, 0.0f, 0.0f, 1.0f};
    Vec4 HalfExtents = {1.0f, 1.0f, 1.0f, 1.0f}; // w: today's exposure over the one it was captured with
    u32 PrefilteredCubeBindless = InvalidBindlessIndex;
    u32 IrradianceCubeBindless = InvalidBindlessIndex;
    u32 Reserved0 = 0;
    u32 Reserved1 = 0;
};

struct ReflectionProbeCapturePushConstants {
    Mat4 FaceViewProj = Mat4(1.0f);
    ReflectionProbeCaptureStep Step = ReflectionProbeCaptureStep::CopyFace;
    u32 FaceIndex = 0;
    u32 SourceBindless = 0;
    u32 TargetDimension = 1;
};

struct GpuLocalLight {
    Vec4 PositionAndRange = {0.0f, 0.0f, 0.0f, 1.0f};
    Vec4 RadianceAndType = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec4 DirectionAndCosOuter = {0.0f, 0.0f, -1.0f, -1.0f};
    Vec4 SpotParams = {1.0f, 1.0f, 1.0f, -1.0f};
    Vec4 CookieRightAndTexture = {1.0f, 0.0f, 0.0f, 0.0f};
    Vec4 IesProfile = {0.0f, 0.0f, 0.0f, 0.0f};
    // Half width, half height and number of lit sides of a rectangle, and the glowing area in square meters of the mesh
    // the light shines from (0 for none).
    Vec4 RectSizeAndSource = {0.0f, 0.0f, 0.0f, 0.0f};
};

struct GpuDecal {
    Vec4 RightAndTexture = {1.0f, 0.0f, 0.0f, 0.0f};
    Vec4 UpAndBanks = {0.0f, 1.0f, 0.0f, 0.0f}; // w: bindless index + 1 of asset::RiverBanks heights; 0 for others
    Vec4 Forward = {0.0f, 0.0f, -1.0f, 0.0f};
    Vec4 CenterAndWetness = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec4 ColorAndOpacity = {1.0f, 1.0f, 1.0f, 1.0f};
    Vec4 Params = {0.5f, 0.0f, 0.5f, 0.17f};
};

struct GpuLocalShadow {
    Mat4 CameraRelativeViewProj = Mat4(1.0f);
    Vec4 AtlasRect = {0.0f, 0.0f, 1.0f, 1.0f};
};

struct CullPushConstants {
    Array<Vec4, 6> FrustumPlanes = {};
    u32 InstanceCount = 0;
    u32 InstanceBufferBindless = 0;
    u32 IndirectBufferBindless = 0;
    u32 CountBufferBindless = 0;
    u32 CountElementIndex = 0;
    u32 IndirectBaseOffset = 0;
    u32 FilterFlags = 0;
    u32 CullingEnabled = 1;
};

struct GpuOcclusionCullParams {
    Array<Vec4, 6> FrustumPlanes = {};
    Mat4 ViewProj = Mat4(1.0f);
    u32 InstanceCount = 0;
    u32 IndirectSliceCapacity = 0;
    u32 DepthPyramidLevelCount = 0;
    u32 Reserved0 = 0;
    Vec2 DepthSize = {1.0f, 1.0f};
    UVec2 DepthPyramidBaseSize = {1u, 1u};
    u32 FirstEarlyView = 0;
    u32 FirstLateView = 0;
    UVec2 Reserved1 = {0u, 0u};
    Array<UVec4, 4> DepthPyramidLevelOffsets = {};
};

struct OcclusionCullPushConstants {
    u32 ParamsBufferBindless = 0;
    u32 InstanceBufferBindless = 0;
    u32 IndirectBufferBindless = 0;
    u32 CountBufferBindless = 0;
    u32 VisibilityBufferBindless = 0;
    u32 DepthPyramidBufferBindless = 0;
    u32 StatsBufferBindless = 0;
    u32 Phase = 0;
};

struct DepthPyramidBuildPushConstants {
    u32 SourceDepthBindless = 0;
    u32 DepthPyramidBufferBindless = 0;
    u32 SourceOffset = 0;
    u32 TargetOffset = 0;
    UVec2 SourceSize = {1u, 1u};
    UVec2 TargetSize = {1u, 1u};
    DepthPyramidSource Source = DepthPyramidSource::SceneDepth;
    u32 Reserved0 = 0;
    u32 Reserved1 = 0;
    u32 Reserved2 = 0;
};

struct ShadowPushConstants {
    Mat4 LightViewProj = Mat4(1.0f);
    u32 GlobalsBufferBindless = 0;
    u32 InstanceBufferBindless = 0;
    u32 Reserved0 = 0;
    u32 Reserved1 = 0;
};

// What later passes need of a deformed vertex besides the vertex itself.
struct GpuDeformedVertex {
    Vec3 PreviousPosition = {0.0f, 0.0f, 0.0f};
    u32 OutlineNormal = 0;
};

struct BlendPosesPushConstants {
    u32 FromBufferBindless = InvalidBindlessIndex;
    u32 ToBufferBindless = InvalidBindlessIndex;
    u32 OutputBufferBindless = InvalidBindlessIndex;
    u32 OutputBase = 0;
    u32 MatrixCount = 0;
    f32 Alpha = 1.0f;
};

struct DeformPushConstants {
    u32 JobBufferBindless = InvalidBindlessIndex;
    u32 FirstJob = 0;
    u32 VertexBufferBindless = InvalidBindlessIndex;
    u32 DeformedVertexBufferBindless = InvalidBindlessIndex;
    u32 ExtraVertexBufferBindless = InvalidBindlessIndex;
    u32 SkinVertexBufferBindless = InvalidBindlessIndex;
    u32 BonePaletteBufferBindless = InvalidBindlessIndex;
    u32 MorphDeltaBufferBindless = InvalidBindlessIndex;
    u32 ActiveMorphBufferBindless = InvalidBindlessIndex;
};

// SourceVertexBase and OutputVertexBase index the global vertex buffer, DeformedVertexBase the GpuDeformedVertex
// buffer.
struct GpuDeformJob {
    u32 SourceVertexBase = 0;
    u32 OutputVertexBase = 0;
    u32 DeformedVertexBase = 0;
    u32 VertexCount = 0;
    u32 ExtraVertexBase = 0;
    u32 HasOutlineNormal = 0;
    u32 SkinVertexBase = 0;
    u32 BonePaletteOffset = 0;
    u32 PreviousBonePaletteOffset = 0;
    u32 BoneCount = 0;
    u32 MorphDeltaBase = 0;
    u32 MorphVertexStride = 0;
    u32 ActiveMorphOffset = 0;
    u32 ActiveMorphCount = 0;
};

struct GpuSeaPoint {
    Vec3 OffsetM = {0.0f, 0.0f, 0.0f}; // of the water that rests at this place
    f32 Reserved0 = 0.0f;
    Vec3 VelocityMps = {0.0f, 0.0f, 0.0f};
    f32 Reserved1 = 0.0f;
};

struct SeaMeshPushConstants {
    u32 VertexBufferBindless = InvalidBindlessIndex;
    u32 DeformedVertexBufferBindless = InvalidBindlessIndex;
    u32 PointBufferBindless = InvalidBindlessIndex; // the patches one after the other
    u32 OutputVertexBase = 0;
    u32 DeformedVertexBase = 0;
    f32 SinceLastFrameSec = 0.0f;
    Vec2 HalfExtentsM = {0.0f, 0.0f};
    Vec2 GridCenterM = {0.0f, 0.0f}; // x and z on the sea
    f32 FirstCircleM = 0.5f;
    f32 ViewAngleRad = 0.0f; // from the x of the sea toward its z
    Vec3 PatchSizesM = {1.0f, 1.0f, 1.0f};
    GpuSeaShore Shore;
};

struct IblBakePushConstants {
    Vec4 SunDirectionAndRoughness = {0.55f, 0.80f, 0.65f, 0.0f};
    Vec4 ZenithColor = {0.10f, 0.27f, 0.68f, 1.0f};
    Vec4 HorizonColor = {0.58f, 0.74f, 0.94f, 1.0f};
    Vec4 GroundColor = {0.14f, 0.13f, 0.12f, 1.0f};
    IblBakeMode Mode = IblBakeMode::Sky;
    u32 FaceIndex = 0;
    u32 SourceCubeBindless = InvalidBindlessIndex;
    u32 SampleCount = 64;
    u32 SkyTextureBindless = InvalidBindlessIndex;
    f32 SkyYawRadians = 0.0f;
    u32 PanoramaCubeDimension = 0;
    u32 SunLit = 0;
    u32 SkyTableBindless = InvalidBindlessIndex;
};

struct SkyAtmospherePushConstants {
    Vec4 LightDirection = {0.0f, 1.0f, 0.0f, 0.0f};
    Vec4 GroundColor = {0.14f, 0.13f, 0.12f, 1.0f};
    f32 HazeScale = 1.0f;
    f32 CameraRadiusKm = GroundRadiusKm;
    u32 TransmittanceBindless = InvalidBindlessIndex;
    u32 MultiScatteringBindless = InvalidBindlessIndex;
    u32 SkyTableBindless = InvalidBindlessIndex;
    u32 AirTableBindless = InvalidBindlessIndex;
    u32 NoiseOctaves = 0;
    Vec4 ZenithFactor = {1.0f, 1.0f, 1.0f, 0.0f};
    Vec4 HorizonFactor = {1.0f, 1.0f, 1.0f, 0.0f};
    Vec4 TowardSunFactor = {1.0f, 1.0f, 1.0f, 0.0f};
};

struct SkyCubePushConstants {
    Vec4 LightDirection = {0.0f, 1.0f, 0.0f, 0.0f};
    f32 CameraRadiusKm = GroundRadiusKm;
    u32 SkyTableBindless = InvalidBindlessIndex;
    u32 FaceIndex = 0;
    u32 Reserved0 = 0;
    GpuClouds Clouds;
};

struct SkyboxPushConstants {
    u32 GlobalsBufferBindless = 0;
    u32 ShowsSunDisc = 0;
    u32 Reserved1 = 0;
    u32 Reserved2 = 0;
};

struct PbrPushConstants {
    u32 GlobalsBufferBindless = 0;
    u32 InstanceBufferBindless = 0;
    u32 ExplicitInstanceIndex = 0;
    u32 UseExplicitInstance = 0;
    u32 PassFlags = 0;
    f32 PassAlphaScale = 1.0f;
    u32 Reserved0 = 0;
    u32 Reserved1 = 0;
};

struct ExposurePushConstants {
    u32 HdrTextureBindless = 0;
    u32 HistogramBufferBindless = 0;
    u32 ExposureBufferBindless = 0;
    u32 Width = 1;
    u32 Height = 1;
    f32 MinLogLum = -8.0f;
    f32 InverseLogLumRange = 1.0f / 14.0f;
    f32 LogLumRange = 14.0f;
    f32 DeltaSec = 1.0f / 60.0f;
    f32 ExposureAdaptationPerSec = 3.0f;
    f32 TargetExposureScale = 1.0f;
    u32 AutoExposureEnabled = 1;
    f32 ManualExposureLinear = 1.0f;
    u32 ForceInstantAdapt = 0;
    f32 MinExposureScale = 0.15f;
    f32 MaxExposureScale = 4.0f;
    f32 MinMeteredLuminance = 0.04f;
    f32 MaxMeteredLuminance = 16.0f;
    f32 MeteredLowFraction = 0.1f;
    f32 MeteredHighFraction = 0.9f;
    f32 CompensatedFraction = 0.5f;
    u32 ToneMapOperator = 0;
    u32 ToneCurveBufferBindless = InvalidBindlessIndex;
    u32 TonyLutBindless = InvalidBindlessIndex;
};

struct LocalExposurePushConstants {
    u32 HdrTextureBindless = 0;
    u32 ExposureBufferBindless = 0;
    u32 LuminanceGridBindless = 0;
    u32 OffsetGridBindless = 0;
    f32 HighlightContrastScale = 1.0f;
    f32 ShadowContrastScale = 1.0f;
    f32 SurroundingsFraction = 0.0f;
    f32 MinExposureEv = 0.0f;
    f32 MaxExposureEv = 0.0f;
};

struct GpuFogParams {
    Mat4 ViewToCameraRelative = Mat4(1.0f);
    Mat4 PreviousViewProjFromCurrent = Mat4(1.0f);
    u32 GridX = 1;
    u32 GridY = 1;
    u32 GridZ = 1;
    u32 TilePixels = 16;
    Vec4 DepthParams = {0.1f, 64.0f, 1.0f, 1.0f};
    Vec4 AlbedoAndDensity = {1.0f, 1.0f, 1.0f, 0.0f};
    Vec4 HeightFog = {0.0f, 0.0f, 0.5f, 0.3f};
    Vec4 LightScales = {1.0f, 1.0f, 0.0f, 0.0f};
    Vec4 AmbientAndJitter = {0.0f, 0.0f, 0.0f, 0.5f};
    u32 BeamCount = 0;
    u32 BeamSteps = 24;
    u32 FrameIndex = 0;
    u32 Flags = 0;
    f32 HistoryClampScale = 1.25f;
    u32 BeamShadowSegments = 8;
    u32 BeamShadowTaps = 4;
    f32 WeatherCeilingM = 1000.0f;
    // Fog and dust of the weather, lit by the sky. They fill the open air up to the ceiling and keep out of rooms.
    Vec4 WeatherAlbedoAndDensity = {1.0f, 1.0f, 1.0f, 0.0f};
    Vec4 WeatherTravelM = {0.0f, 0.0f, 0.0f, 0.0f}; // w: how much the wind lifts from the ground, from 0 to 1
    Array<UVec4, 16> BeamLightIndices = {};
};

struct VolumetricPushConstants {
    u32 GlobalsBufferBindless = 0;
    u32 FogParamsBindless = 0;
    u32 ScatterCurrentBindless = 0;
    u32 ScatterPreviousBindless = 0;
    u32 IntegratedBindless = 0;
    u32 DepthTextureBindless = 0;
    u32 RawBindless = 0;
};

struct GpuParticle {
    Vec4 PositionAndSize = {0.0f, 0.0f, 0.0f, 0.1f};
    Vec4 RadianceAndOpacity = {0.0f, 0.0f, 0.0f, 1.0f};
    Vec4 StretchAndRotation = {0.0f, 0.0f, 0.0f, 0.0f};
    UVec4 Sprite = {0u, 0u, 0u, 0u};
    Vec4 Material = {0.0f, 0.0f, 0.0f, 0.0f};
    UVec4 LightFromRightUpFront = {0u, 0u, 0u, 0u};
    UVec4 LightFromLeftDownBack = {0u, 0u, 0u, 0u};
};

struct GpuParticlePuff {
    Vec4 PositionAndRadius = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec4 ColorAndOpticalDepth = {0.0f, 0.0f, 0.0f, 0.0f};
    u32 DrawIndex = InvalidBindlessIndex;
    u32 Reserved0 = 0u;
    u32 Reserved1 = 0u;
    u32 Reserved2 = 0u;
};

struct GpuParticleRibbonSegment {
    Vec4 NewerAndCoordinate = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec4 OlderAndCoordinate = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec4 NewerSide = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec4 OlderSide = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec4 NewerRadianceAndOpacity = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec4 OlderRadianceAndOpacity = {0.0f, 0.0f, 0.0f, 0.0f};
    UVec4 Texture = {InvalidBindlessIndex, 0u, 0u, 0u};
};

struct GpuParticleEmitter {
    Vec4 AnchorAndDrag = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec4 SpeedAndLifetime = {0.0f, 0.0f, 1.0f, 1.0f};
    Vec4 SizeAndEmissive = {0.1f, 0.1f, 0.0f, 0.0f};
    Vec4 ColorMin = {1.0f, 1.0f, 1.0f, 1.0f};
    Vec4 ColorMax = {1.0f, 1.0f, 1.0f, 1.0f};
    Vec4 AccelerationAndTurbulence = {0.0f, 0.0f, 0.0f, 0.0f};
    u32 SlotOffset = 0u;
    u32 Capacity = 0u;
    u32 NextParticle = 0u;
    f32 SpawnRadiusM = 0.0f;
    f32 ConeHalfAngleRadians = 0.0f;
    u32 SizeKeyCount = 0u;
    u32 ColorKeyCount = 0u;
    u32 Flags = 0u;
    Array<Vec4, 4> SizeKeys = {};
    Array<Vec4, 2> ColorKeyLifeFractions = {};
    Array<Vec4, 8> ColorKeys = {};
    Vec4 Rotation = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec4 Flipbook = {0.0f, 0.0f, 0.0f, 0.0f};
    u32 TextureBindless = InvalidBindlessIndex;
    u32 FlipbookColumns = 1u;
    u32 FlipbookRows = 1u;
    u32 DrawRun = 0u;
    Vec4 DepthCollision = {0.0f, 0.0f, 0.0f, 0.0f};
    u32 FirstMeshInstance = 0u;
    u32 InstancesPerParticle = 0u;
    f32 TurbulenceScaleM = 0.5f;
    f32 StandingHeightRatio = 0.0f;
    u32 FirstRayInstance = 0u;
    u32 SixWayNegativeBindless = InvalidBindlessIndex;
    u32 FlipbookMotionBindless = InvalidBindlessIndex;
    f32 SelfShadow = 0.0f;
    u32 DissolveMaskBindless = InvalidBindlessIndex;
    u32 DistortionMaskBindless = InvalidBindlessIndex;
    u32 DissolveKeyCount = 0u;
    u32 AlphaMaskBindless = InvalidBindlessIndex;
    Array<Vec4, 4> DissolveKeys = {};
    Vec4 DissolveEdge = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec4 UvMotion = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec4 Distortion = {0.0f, 0.0f, 0.0f, 0.0f};
    u32 EmissionBindless = InvalidBindlessIndex;
    f32 ConeInnerHalfAngleRadians = 0.0f;
    u32 FirstEffectEmitter = 0u;
    u32 EffectEmitterCount = 0u;
    Vec4 SourceAndPull = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec4 SourceAxisAndSwirl = {0.0f, 0.0f, -1.0f, 0.0f};
    Vec4 SpawnRingAndEndRadius = {0.0f, 0.0f, 0.0f, 0.0f};
};

struct GpuParticleSpawn {
    Vec4 Offset = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec4 PreviousOffset = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec4 Axis = {0.0f, 0.0f, -1.0f, 0.0f};
    u32 EmitterIndex = 0u;
    u32 FirstParticle = 0u;
    u32 Count = 0u;
    u32 Seed = 0u;
};

struct GpuParticleState {
    Vec4 OffsetAndAge = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec4 VelocityAndLifetime = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec4 SizeBlendAndRotation = {0.0f, 0.0f, 0.0f, 0.0f};
};

struct ParticleSimulatePushConstants {
    u32 EmitterBufferBindless = 0;
    u32 StateBufferBindless = 0;
    u32 DrawBufferBindless = 0;
    u32 SortKeyBufferBindless = 0;
    u32 StatsBufferBindless = 0;
    u32 EmitterCount = 0;
    u32 SortCount = 0;
    u32 SortBlockSize = 0;
    u32 SortCompareDistance = 0;
    f32 DeltaSec = 0.0f;
    u32 GlobalsBufferBindless = 0;
    u32 RunCount = 0;
    u32 RibbonBufferBindless = InvalidBindlessIndex;
    u32 DepthTextureBindless = 0;
    u32 InstanceBufferBindless = InvalidBindlessIndex;
    u32 MeshPass = 0;
    f32 CameraMoveX = 0.0f;
    f32 CameraMoveY = 0.0f;
    f32 CameraMoveZ = 0.0f;
    u32 SpawnBufferBindless = InvalidBindlessIndex;
    u32 FirstSpawn = 0;
    u32 LastStep = 1;
    f32 TimeSec = 0.0f;
    u32 RayInstancesBindless = InvalidBindlessIndex;
    u32 PuffBufferBindless = InvalidBindlessIndex;
};

struct ParticlePushConstants {
    u32 GlobalsBufferBindless = 0;
    u32 DrawBufferBindless = 0;
    u32 DepthTextureBindless = 0;
    u32 SlotCount = 0;
    u32 SortKeyBufferBindless = 0;
    u32 StatsBufferBindless = 0;
    u32 RunCountWord = 0;
    u32 RunFirstWord = 0;
    Vec4 CameraRight = {1.0f, 0.0f, 0.0f, 0.0f};
    Vec4 CameraUp = {0.0f, 1.0f, 0.0f, 0.0f};
    Vec4 CameraForward = {0.0f, 0.0f, -1.0f, 0.0f};
    u32 RibbonBufferBindless = InvalidBindlessIndex;
    u32 EmitterBufferBindless = InvalidBindlessIndex;
};

struct TaaPushConstants {
    u32 CurrentHdrBindless = 0;
    u32 PreviousHistoryBindless = 0;
    u32 VelocityBindless = 0;
    u32 DepthBindless = 0;
    u32 HistoryFrames = 0;
    Vec2 InverseResolution = {1.0f / 1280.0f, 1.0f / 720.0f};
    f32 CurrentWeight = 0.10f;
    u32 ReactiveBindless = InvalidBindlessIndex;
    f32 ReactiveCurrentWeight = 0.75f;
    f32 MotionCurrentWeight = 0.25f;
    f32 HistoryClampScale = 1.25f;
};

struct ToneMapPushConstants {
    u32 HdrTextureBindless = 0;
    u32 ExposureBufferBindless = InvalidBindlessIndex;
    u32 ToneMapOperator = 0;
    u32 ToneCurveBufferBindless = InvalidBindlessIndex;
    u32 LocalExposureGridBindless = InvalidBindlessIndex;
    f32 BloomIntensity = 0.0f;
    u32 BloomTextureBindless = InvalidBindlessIndex;
    u32 LutTextureBindless = InvalidBindlessIndex;
    Vec4 ShadowTintAndPivot = {1.0f, 1.0f, 1.0f, 0.25f};
    Vec4 MidtoneTintAndPivot = {1.0f, 1.0f, 1.0f, 0.65f};
    Vec4 HighlightTintAndSaturation = {1.0f, 1.0f, 1.0f, 1.0f};
    f32 Contrast = 1.0f;
    f32 LutStrength = 1.0f;
    f32 LutSize = 0.0f;
    u32 ColorGradingEnabled = 0;
    u32 TonyLutBindless = InvalidBindlessIndex;
    u32 DiffusionTextureBindless = InvalidBindlessIndex;
    f32 DiffusionStrength = 0.0f;
    f32 DiffusionGlowScale = 1.0f;
    f32 VignetteStrength = 0.0f;
    f32 VignetteStartFraction = 0.4f;
    f32 FilmGrainStrength = 0.0f;
    u32 FrameIndex = 0;
};

struct DofPushConstants {
    u32 HdrTextureBindless = 0;
    u32 DepthTextureBindless = 0;
    Vec2 InverseResolution = {1.0f / 1280.0f, 1.0f / 720.0f};
    f32 NearPlane = 0.1f;
    f32 FarPlane = 1000.0f;
    f32 FocusDistance = 2.0f;
    f32 CocPixelScale = 0.0f;
    f32 MaxCocRadiusPixels = 12.0f;
    f32 RadiusStepScale = 1.0f;
    f32 Reserved0 = 0.0f;
    f32 Reserved1 = 0.0f;
};

struct MotionBlurPushConstants {
    u32 HdrTextureBindless = 0;
    u32 VelocityBindless = 0;
    u32 DepthTextureBindless = 0;
    u32 SampleCount = 12;
    Vec2 Resolution = {1280.0f, 720.0f};
    Vec2 InverseResolution = {1.0f / 1280.0f, 1.0f / 720.0f};
    f32 NearPlane = 0.1f;
    f32 FarPlane = 1000.0f;
    f32 ShutterFraction = 0.5f;
    f32 MaxRadiusPixels = 24.0f;
    u32 FrameIndex = 0;
    f32 SoftDepthExtentM = 0.15f;
    u32 Orthographic = 0;
    f32 Reserved1 = 0.0f;
};

struct ScreenOcclusionPushConstants {
    u32 DepthBindless = 0;
    u32 SourceBindless = 0;
    u32 Flags = 0;
    u32 NoiseFrame = 0;
    Vec2 InverseResolution = {1.0f / 1280.0f, 1.0f / 720.0f};
    f32 NearPlane = 0.1f;
    f32 FarPlane = 1000.0f;
    f32 HalfSlopeX = 1.0f;
    f32 HalfSlopeY = 1.0f;
    f32 AoRadiusM = 0.75f;
    f32 AoFalloffRange = 0.6f;
    f32 AoPower = 1.6f;
    u32 AoSliceCount = 4;
    u32 AoStepsPerSlice = 4;
    f32 ContactLengthM = 0.0f;
    Vec4 SunDirectionView = {0.0f, 1.0f, 0.0f, 0.0f};
    Vec2 JitterNdc = {0.0f, 0.0f};
    f32 ContactThicknessM = 0.02f;
    f32 ContactThicknessPerM = 0.008f;
    u32 ContactStepCount = 24;
    u32 Orthographic = 0;
    f32 HalfOffsetX = 0.0f;
    f32 HalfOffsetY = 0.0f;
};

struct ScreenReflectionPushConstants {
    u32 GlobalsBindless = 0;
    u32 DepthBindless = 0;
    u32 NormalRoughnessBindless = 0;
    // What the pass reads from the frame before: the image for the trace, the reflections for the resolve.
    u32 HistoryBindless = 0;
    u32 SourceBindless = 0;
    u32 StepCount = 32;
    u32 NoiseFrame = 0;
    f32 MaxRoughness = 0.5f;
    Vec2 DepthInverseResolution = {1.0f / 1280.0f, 1.0f / 720.0f};
    Vec2 OutputInverseResolution = {1.0f / 640.0f, 1.0f / 360.0f};
    f32 NearPlane = 0.1f;
    f32 FarPlane = 1000.0f;
    f32 HalfSlopeX = 1.0f;
    f32 HalfSlopeY = 1.0f;
    f32 MaxDistanceM = 30.0f;
    f32 ThicknessM = 0.15f;
    Vec2 JitterNdc = {0.0f, 0.0f};
    Vec4 CameraOriginDelta = {0.0f, 0.0f, 0.0f, 0.0f};
    u32 RefineStepCount = 5;
    f32 ScreenEdgeFade = 0.08f;
    f32 ThicknessPerM = 0.02f;
    u32 Orthographic = 0;
    f32 HalfOffsetX = 0.0f;
    f32 HalfOffsetY = 0.0f;
    u32 RecentBindless = InvalidBindlessIndex;
    u32 HitDistanceBindless = InvalidBindlessIndex;
};

struct SunVisibilityPushConstants {
    u32 GlobalsBindless = 0;
    u32 DepthBindless = 0;
    u32 SourceBindless = 0;
    u32 NoiseFrame = 0;
    Vec2 DepthInverseResolution = {1.0f / 1280.0f, 1.0f / 720.0f};
    Vec2 JitterNdc = {0.0f, 0.0f};
    f32 NearPlane = 0.1f;
    f32 FarPlane = 1000.0f;
    f32 HalfSlopeX = 1.0f;
    f32 HalfSlopeY = 1.0f;
    f32 HalfOffsetX = 0.0f;
    f32 HalfOffsetY = 0.0f;
    u32 Orthographic = 0;
};

struct RectLightVisibilityPushConstants {
    u32 GlobalsBindless = 0;
    u32 DepthBindless = 0;
    u32 NormalRoughnessBindless = InvalidBindlessIndex;
    // What the filter reads.
    u32 DiffuseBindless = InvalidBindlessIndex;
    u32 SpecularBindless = InvalidBindlessIndex;
    u32 NoiseFrame = 0;
    Vec2 DepthInverseResolution = {1.0f / 1280.0f, 1.0f / 720.0f};
    Vec2 JitterNdc = {0.0f, 0.0f};
    f32 NearPlane = 0.1f;
    f32 FarPlane = 1000.0f;
    f32 HalfSlopeX = 1.0f;
    f32 HalfSlopeY = 1.0f;
    f32 HalfOffsetX = 0.0f;
    f32 HalfOffsetY = 0.0f;
    u32 Orthographic = 0;
};

struct GiLookupPushConstants {
    u32 GlobalsBindless = 0;
    u32 DepthBindless = 0;
    u32 NormalRoughnessBindless = 0;
    Vec2 DepthInverseResolution = {1.0f / 1280.0f, 1.0f / 720.0f};
    Vec2 JitterNdc = {0.0f, 0.0f};
    f32 NearPlane = 0.1f;
    f32 FarPlane = 1000.0f;
    f32 HalfSlopeX = 1.0f;
    f32 HalfSlopeY = 1.0f;
    f32 HalfOffsetX = 0.0f;
    f32 HalfOffsetY = 0.0f;
    u32 Orthographic = 0;
};

struct BloomPushConstants {
    u32 SourceTextureBindless = 0;
    u32 AddTextureBindless = InvalidBindlessIndex;
    u32 ExposureBufferBindless = InvalidBindlessIndex;
    BloomStep Step = BloomStep::Prefilter;
    Vec2 SourceTexelSize = {1.0f / 640.0f, 1.0f / 360.0f};
    f32 Threshold = 1.0f;
    f32 SoftKnee = 0.5f;
    f32 Scatter = 0.7f;
    f32 Reserved0 = 0.0f;
    f32 Reserved1 = 0.0f;
    f32 Reserved2 = 0.0f;
};

// One body that touches water in one simulation step.
struct GpuWaterContact {
    Vec4 CenterAndHalfWidth = {0.0f, 0.0f, 0.0f, 0.0f}; // x and z from the window's corner, y from the surface
    Vec4 MovedAndHalfHeight = {0.0f, 0.0f, 0.0f, 0.0f}; // how far it came in this step, measured from the water
    Vec2 FlowMps = {0.0f, 0.0f}; // of the water around it, along x and z
    Vec2 Reserved0 = {0.0f, 0.0f};
};

struct WaterRipplesPushConstants {
    u32 SourceBindless = InvalidBindlessIndex;
    u32 ContactBufferBindless = InvalidBindlessIndex;
    u32 FirstContact = 0;
    u32 ContactCount = 0;
    IVec2 WindowMoveCells = {0, 0};
    f32 DeltaSec = 1.0f / 60.0f;
    f32 Reserved0 = 0.0f;
};

static const u32 PrecipitationRain = 0u;
static const u32 PrecipitationSnow = 1u;
static const u32 PrecipitationSplash = 2u;
static const u32 PrecipitationLightning = 3u;
static const u32 PrecipitationSand = 4u;

struct PrecipitationPushConstants {
    Vec4 TravelAndBoxM = {0.0f, 0.0f, 0.0f, 16.0f};
    Vec4 VelocityAndStreakSec = {0.0f, -8.0f, 0.0f, 0.02f};
    u32 GlobalsBufferBindless = 0;
    u32 DepthTextureBindless = 0;
    u32 Shape = 0;
    f32 RadiusM = 0.001f;
    f32 Opacity = 1.0f;
    f32 NearestM = 0.0f;
    u32 Seed = 0;
    f32 Reserved1 = 0.0f;
};

struct ParticleRefractionPushConstants {
    u32 HdrTextureBindless = 0;
    u32 ShiftTextureBindless = 0;
    Vec2 AspectScale = {1.0f, 1.0f};
};

struct FxaaPushConstants {
    u32 SourceTextureBindless = 0;
    f32 DitherStep = 0.0f;
    Vec2 InverseResolution = {1.0f / 1280.0f, 1.0f / 720.0f};
};

struct DisplayOutputPushConstants {
    u32 SourceTextureBindless = 0;
    u32 VelocityBindless = 0;
    Vec2 InverseResolution = {1.0f / 1280.0f, 1.0f / 720.0f};
    f32 Sharpness = 0.0f;
    f32 DitherStep = 0.0f;
};

struct OverlayPushConstants {
    Vec2 Scale = {1.0f, 1.0f};
    Vec2 Translate = {-1.0f, -1.0f};
    Vec4 CornerRadii = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec2 RectMin = {0.0f, 0.0f};
    Vec2 RectSize = {0.0f, 0.0f};
    Vec2 GradientDirection = {0.0f, 0.0f};
    u32 BindlessTextureIndex = InvalidBindlessIndex;
    u32 ShapeKind = 0;
    f32 BorderWidth = 0.0f;
    u32 BorderColorRgba8 = 0;
    u32 GradientEndColorRgba8 = 0;
    f32 RectRotationRadians = 0.0f;
    u32 ChromaBlueTextureIndex = InvalidBindlessIndex;
    u32 ChromaRedTextureIndex = InvalidBindlessIndex;
    f32 RadialFraction = 1.0f;
    f32 RadialStartRadians = 0.0f;
    f32 TextGrowPixels = 0.0f;
};

struct SelectionOutlinePushConstants {
    Mat4 Mvp = Mat4(1.0f);
    Vec4 OutlineColor = {1.0f, 0.58f, 0.10f, 0.95f};
    Vec2 InverseResolution = {1.0f / 1280.0f, 1.0f / 720.0f};
    Vec2 UvScale = {1.0f, 1.0f};
    u32 MaskTextureBindless = InvalidBindlessIndex;
    u32 MaterialBufferBindless = InvalidBindlessIndex;
    u32 MaterialIndex = 0;
    f32 ThicknessPixels = 2.25f;
};

#ifdef __cplusplus
}  // namespace plana::render
#endif
