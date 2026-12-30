// Every struct and constant the renderer shares with its shaders, written once: the build makes Rust structs of this
// file, so the two sides cannot disagree. A Vec2 starts at a multiple of 8 bytes, a Vec3 or Vec4 at one of 16, and the
// build adds the padding on the Rust side. Order the fields so that little is needed.
#include "RenderModes.slang"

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

// The square of ground around the camera that shows the marks of feet and bodies.
static const u32 GroundMarkCells = 2048u;
static const f32 GroundMarkCellM = 0.02f;
static const u32 MarkShapeLeftFoot = 0u;
static const u32 MarkShapeRightFoot = 1u;
static const u32 MarkShapeRound = 2u;

// The square around the camera where bodies push plants aside.
static const u32 PlantLeanCells = 128u;
static const f32 PlantLeanCellM = 0.25f;

// The snow on terrain is drawn on squares of cells around the camera, each twice as wide as the one inside it.
static const u32 SnowGridCells = 256u;
static const u32 SnowGridLevels = 4u;
static const f32 SnowGridCellM = 0.03f;

// The waves of the sea: patches of water that repeat, each finer than the one before.
static const u32 SeaPatchCount = 3u;
static const u32 SeaPatchCells = 128u;
// The grid the sea is drawn on: circles around the camera, wider apart the farther away they are. Most spokes lie where
// the camera looks.
static const u32 SeaGridCircles = 432u;
static const u32 SeaGridSpokes = 512u;

// How the waves come ashore. Places are on the sea, along its x and z.
struct GpuSeaShore {
    Vec2 OriginM = {0.0f, 0.0f}; // of the terrain of the beach
    Vec2 AxisX = {1.0f, 0.0f};
    Vec2 MinM = {0.0f, 0.0f}; // on the terrain
    Vec2 SizeM = {1.0f, 1.0f};
    u32 HasMap = 0;
    f32 LevelBlend = 0.0f; // between the two baked levels around the sea's
    f32 LevelM = 0.0f; // of the still water over that terrain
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
static const u32 InstanceFlagSnow = 4194304u; // the snow that lies on terrain
static const u32 InstanceFlagStandsInWind = 8388608u; // its plants have no roots of their own to bend from

static const u32 MaterialFlagAlphaMask = 1u;
static const u32 MaterialFlagDoubleSided = 2u;
static const u32 MaterialFlagAlphaBlend = 4u;
static const u32 MaterialFlagWorldGrid = 8u;

static const u32 TableTextureCount = 4096u;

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
static const u32 CullFilterPlants = 16384u;
static const u32 CullFilterWithoutPlants = 32768u;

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
// A grid passes its light over to that of the next one within so many of its cells.
static const f32 GiFadeCells = 2.0f;
static const u32 GiAtlasProbesPerRow = 128u;

static const u32 FogFlagXyJitter = 1u;

enum class UiShapeKind : u32 {
    Triangles,
    Rect,
    SdfText,
    Video,
};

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
    u32 DetailBindlessIndex = InvalidBindlessIndex;
    f32 DetailUvScale = 8.0f;
    f32 DetailStrength = 1.0f;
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
    // What the material's nits are multiplied by.
    Vec3 EmissionScale = {1.0f, 1.0f, 1.0f};
    u32 DeformedVertexBase = 0;
    // Index of the light that shines from this mesh.
    u32 SourceOfLight = 0xFFFFFFFFu;
    // A draw repeats the mesh this many times. With no first copy it stands once, where the model matrix says.
    u32 CopyCount = 1;
    u32 FirstCopy = 0xFFFFFFFFu;
    Vec4 FaceCenterAndRadius = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec4 FaceForward = {0.0f, 0.0f, -1.0f, 0.0f}; // w: this frame's character id, 0 for none
    Vec4 FaceRight = {1.0f, 0.0f, 0.0f, 0.0f}; // w: packed eye look
    Vec4 ShaderParams = {0.0f, 0.0f, 0.0f, 0.0f};
    // Where the mesh stands in each copy; the model matrix then holds the space of the copies.
    Mat4 CopyLocalModel = Mat4(1.0f);
    u32 ClothFoldsBindlessIndex = 0xFFFFFFFFu;
    // Where the texture above has each tile of the garment's texture.
    u32 ClothFoldPlacesBindlessIndex = 0xFFFFFFFFu;
    // Fades folds out that are too far away to be seen.
    f32 ClothFoldStrength = 1.0f;
    u32 Fabric = 0;
    // Snow and mud on the feet and legs, from 0 to 1, and how far up from the origin of the model they reach.
    Vec3 Coating = {0.0f, 0.0f, 0.0f};
};

struct GpuClouds {
    // The sunlight that reaches the high clouds, the feet and the tops of the towers, per unit of light above the
    // atmosphere. The tops still glow after the sun has set for the feet.
    Vec3 SunOnLayer = {0.0f, 0.0f, 0.0f};
    f32 Cover = 0.0f;
    Vec3 SunOnTowerFeet = {0.0f, 0.0f, 0.0f};
    u32 TowersBindless = InvalidBindlessIndex;
    Vec3 SunOnTowerTops = {0.0f, 0.0f, 0.0f};
    // Where the camera is in the pattern, from 0 to 1.
    Vec2 PatternOffset = {0.0f, 0.0f};
};

// The look that all toon characters share, from ToonShadingParams. Widths are in pixels of this picture.
struct GpuToonLook {
    f32 DirectScale = 0.0f;
    f32 AmbientScale = 0.0f;
    f32 IblFlattenBlend = 0.0f;
    f32 MinShadowRatio = 0.0f;
    f32 MaxLightRatio = 0.0f;
    f32 FarSideShadowRatio = 0.0f;
    f32 IndirectCameraPullBlend = 0.0f;
    f32 IndirectHeadSphericalBlend = 0.0f;
    f32 IndirectMaxSaturation = 0.0f;
    f32 IndirectSkinSaturation = 0.0f;
    f32 IndirectMinValueRatio = 0.0f;
    f32 IndirectMaxValueRatio = 0.0f;
    f32 LocalValuePreserveBlend = 0.0f;
    f32 ScreenAoStrength = 0.0f;
    f32 ShadeSkyColorBlend = 0.0f;
    f32 SkinWarmingRatio = 0.0f;
    Vec3 SkinGlowTint = {0.0f, 0.0f, 0.0f};
    f32 SkinGlowStrength = 0.0f;
    u32 RimEnabled = 0;
    f32 RimWidthPixels = 0.0f;
    f32 RimDepthThresholdM = 0.0f;
    f32 RimShadowSideScale = 0.0f;
    f32 RimLightFacingBlend = 0.0f;
    f32 RimFresnelExponent = 0.0f;
    f32 RimDarkStrength = 0.0f;
    f32 RimBlackSurfaceScale = 0.0f;
    Vec3 RimColor = {0.0f, 0.0f, 0.0f};
    f32 RimStrength = 0.0f;
    Vec3 OutlineTint = {0.0f, 0.0f, 0.0f};
    f32 OutlineDepthBiasNdc = 0.0f;
    f32 FaceSdfSoftnessRatio = 0.0f;
    f32 FaceSphericalNormalBlend = 0.0f;
    f32 FaceNoseLineStrength = 0.0f;
    u32 BangsShadowEnabled = 0;
    f32 BangsShadowOffsetPixels = 0.0f;
    f32 BangsShadowStrength = 0.0f;
    f32 BangsShadowMaxDepthM = 0.0f;
    f32 HairShineStrength = 0.0f;
    f32 HairShineExponent = 0.0f;
    f32 HairShineShiftRatio = 0.0f;
    f32 HairShineSphericalBlend = 0.0f;
    f32 HairSecondaryShineStrength = 0.0f;
    f32 HairSecondaryShineExponent = 0.0f;
    f32 HairSecondaryShineShiftRatio = 0.0f;
    f32 HairShineViewLockBlend = 0.0f;
    f32 HairStrandSplit = 0.0f;
    f32 HairFineStrandStrength = 0.0f;
    f32 HairShadeSphericalBlend = 0.0f;
    f32 EyeParallaxDepthUv = 0.0f;
    f32 EyeHighlightStrength = 0.0f;
    f32 EyeHighlightExponent = 0.0f;
    f32 EyeAlwaysLitRatio = 0.0f;
    f32 EyeLayersBlend = 0.0f;
    f32 SeeThroughMaxDepthM = 0.0f;
    f32 SeeThroughHorizontalCosineSpan = 0.0f;
    f32 SeeThroughVerticalCosineSpan = 0.0f;
    f32 SpecularStrength = 0.0f;
    f32 MatCapStrength = 0.0f;
    f32 MatCapShadowScale = 0.0f;
    f32 FabricSheenStrength = 0.0f;
    f32 FabricRimDarkeningStrength = 0.0f;
    f32 FabricFiberRatio = 0.0f;
    f32 FabricRoughnessLookBlend = 0.0f;
    f32 OutlineWidthPixels = 0.0f;
    f32 OutlineMaxWidthM = 0.0f;
    f32 OutlineFadeStartM = 0.0f;
    f32 OutlineFadeEndM = 0.0f;
    f32 OutlineFlattenViewZBlend = 0.0f;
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
    u32 HasCascadeCasterMaps = 0;
    u32 HasLocalCasterMaps = 0;
    u32 CascadeCount = 4;
    f32 ShadowNormalBias = 0.025f;
    f32 SunShadowTexel = 1.0f / 1024.0f;
    VisualizationMode ViewMode = VisualizationMode::Lit;
    u32 HasScreenOcclusion = 0;

    Mat4 CameraRelativeView = Mat4(1.0f);
    Vec4 ViewportSizeAndInverse = {1280.0f, 720.0f, 1.0f / 1280.0f, 1.0f / 720.0f};
    Vec4 CameraParams = {0.1f, 1000.0f, 0.52f, 16.0f / 9.0f};
    u32 HasPrepassDepth = 0;
    GpuToonLook Toon;

    u32 LocalLightCount = 0;
    u32 ClusterTilesX = 1;
    u32 ClusterTilesY = 1;
    u32 ClusterSlices = 1;
    u32 ToonKeyLightIndex = InvalidBindlessIndex;
    Vec4 ClusterZParams = {0.0f, 0.0f, 0.0f, 0.0f};

    u32 LocalShadowCount = 0;
    f32 LocalShadowAtlasTexel = 0.0f;

    u32 ReflectionProbeCount = 0;
    u32 HasScreenReflection = 0;
    u32 HasToonHairDepth = 0;
    u32 HasToonFaceDepth = 0;
    u32 HasToonLidDepth = 0;
    Vec4 ShadingEyePosition = {0.0f, 0.0f, 0.0f, 0.0f};

    u32 HasFogParams = 0;
    u32 CameraOrthographic = 0;
    f32 CameraOrthographicHalfHeight = 0.0f;

    u32 DecalCount = 0;

    u32 GiGridCount = 0;
    f32 GiSurfaceBiasFraction = 0.3f;
    f32 LocalShadowFilterScale = 1.0f;
    Vec2 WaterRippleCorner = {0.0f, 0.0f}; // camera-relative x and z
    Vec3 SeaPatchSizesM = {1.0f, 1.0f, 1.0f};
    f32 SeaLevelY = 0.0f; // of the still water, camera-relative
    Vec2 SeaAxisX = {1.0f, 0.0f}; // where the x of the sea points, along x and z of the world
    Vec2 SeaOrigin = {0.0f, 0.0f}; // camera-relative x and z
    GpuSeaShore SeaShore;
    u32 HasSunVisibility = 0;
    // Turns nits into the units of the lights and the HDR image.
    f32 CameraExposure = 1.0f;
    // The local lights stand in this order: far ones, which light only what the camera sees, plain points and spots,
    // points and spots with a source mesh, rectangles.
    u32 FirstNearLight = 0;
    u32 FirstLightWithSource = 0;
    u32 FirstRectLight = 0;
    // How much of the glow of a mesh shows when a light already shines from that mesh.
    f32 LightSourceShare = 1.0f;
    // Images of the visible surfaces: the light of the probes, and how much of the rect lights' light arrives.
    u32 HasGiLookup = 0;
    u32 HasRectLightDiffuse = 0;
    // The light of the whole sky from the camera, or none without an atmosphere.
    u32 HasSkyTable = 0;
    u32 HasAirTable = 0;
    f32 CameraRadiusKm = GroundRadiusKm;
    GpuClouds Clouds;
    // Depth of the surfaces the reflections were traced from: the front pane of glass where there is one. Unset when
    // the frame has no glass, and then every reflection belongs to the opaque surface.
    u32 HasReflectionDepth = 0;
    // Added to the mip level of every material texture on a visible surface.
    f32 MaterialMipBias = 0.0f;
    f32 SunShadowFilterScale = 1.0f;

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
    Vec2 GroundMarkCorner = {0.0f, 0.0f}; // camera-relative x and z
    Vec2 PlantLeanCorner = {0.0f, 0.0f}; // the same
    u32 HasGroundMarks = 0;
    u32 HasPlantLean = 0;
    f32 GroundMarkBaseY = 0.0f; // camera-relative; the map holds heights from here
    f32 FallenSnowM = 0.0f; // since the map of the marks was drawn anew
    f32 SnowDepthM = 0.0f;
    u32 HasSkyCover = 0;
    u32 HasWaterRipple = 0;
    u32 HasSeaWaves = 0;
    u32 HasSceneBehindColor = 0;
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

// Light probes that move with the camera.
struct GpuGiGrid {
    Vec4 OriginAndSpacing = {0.0f, 0.0f, 0.0f, 1.0f}; // of the first probe
    UVec4 CountsAndFirst = {2u, 2u, 2u, 0u};
    // The place of the first probe in memory. The others follow around the edge: a probe keeps its place
    // while it stays. w: the rows of the atlases, which all grids share.
    UVec4 WrapAndAtlasRows = {0u, 0u, 0u, 1u};
};

// A probe that gathers light in this frame.
struct GpuGiProbeUpdate {
    // Another one for each probe: a pattern that all share misses the same small light everywhere at once.
    Vec4 RayRotation = {0.0f, 0.0f, 0.0f, 1.0f};
    u32 Probe = 0;
    // The share of its old light that it keeps; below 0 for one that just came in, whose memory is of another place.
    f32 HistoryWeight = 0.0f;
    u32 Reserved0 = 0;
    u32 Reserved1 = 0;
};

struct GiPushConstants {
    u32 TotalProbes = 0;
    u32 ProbeCount = 0;
    u32 RaysPerProbe = 128;
    f32 FastHistoryWeight = 0.8f;
    // Rays and the atlas hold light times this. The irradiance buffer holds it without, so it stays right when the
    // camera's exposure changes.
    f32 Exposure = 1.0f;
};

struct GpuReflectionProbe {
    Vec4 CenterAndBlendDistance = {0.0f, 0.0f, 0.0f, 1.0f};
    Vec4 HalfExtents = {1.0f, 1.0f, 1.0f, 1.0f}; // w: today's exposure over the one it was captured with
    u32 CubeIndex = 0; // in the arrays of probe cubes
};

struct ReflectionProbeCapturePushConstants {
    Mat4 FaceViewProj = Mat4(1.0f);
    ReflectionProbeCaptureStep Step = ReflectionProbeCaptureStep::CopyFace;
    u32 FaceIndex = 0;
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
    Vec4 UpAndBanks = {0.0f, 1.0f, 0.0f, 0.0f}; // w: bindless index + 1 of RiverBanks heights; 0 for others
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
    u32 InstanceCount = 0;
    u32 CullingEnabled = 1;
};

struct GpuCullView {
    Array<Vec4, 6> FrustumPlanes = {};
    u32 CountElementIndex = 0;
    u32 IndirectBaseOffset = 0;
    u32 FilterFlags = 0;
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
    u32 Phase = 0;
};

struct DepthPyramidBuildPushConstants {
    u32 SourceOffset = 0;
    u32 TargetOffset = 0;
    UVec2 SourceSize = {1u, 1u};
    UVec2 TargetSize = {1u, 1u};
    DepthPyramidSource Source = DepthPyramidSource::SceneDepth;
};

struct ShadowPushConstants {
    Mat4 LightViewProj = Mat4(1.0f);
    // For a map that is kept: what trembles would flip between two poses each time that it is drawn anew.
    u32 HoldsPlantsStill = 0;
};

// What later passes need of a deformed vertex besides the vertex itself.
struct GpuDeformedVertex {
    Vec3 PreviousPosition = {0.0f, 0.0f, 0.0f};
    u32 OutlineNormal = 0;
};

struct BlendPosesPushConstants {
    u32 OutputBase = 0;
    u32 MatrixCount = 0;
    f32 Alpha = 1.0f;
};

// The most that Vulkan promises for one side of a dispatch.
static const u32 DeformGroupsPerRow = 65535;

struct DeformPushConstants {
    u32 GroupCount = 0;
    u32 SetCount = 0;
};

// Jobs that stand next to each other and take equally many workgroups.
struct GpuDeformJobSet {
    u32 FirstGroup = 0;
    u32 GroupsPerJob = 0;
    u32 FirstJob = 0;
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
    Vec2 HalfExtentsM = {0.0f, 0.0f};
    Vec2 GridCenterM = {0.0f, 0.0f}; // x and z on the sea
    Vec3 PatchSizesM = {1.0f, 1.0f, 1.0f};
    GpuSeaShore Shore;
    u32 OutputVertexBase = 0;
    u32 DeformedVertexBase = 0;
    f32 SinceLastFrameSec = 0.0f;
    f32 FirstCircleM = 0.5f;
    f32 ViewAngleRad = 0.0f; // from the x of the sea toward its z
};

struct IblBakePushConstants {
    Vec4 SunDirectionAndRoughness = {0.55f, 0.80f, 0.65f, 0.0f};
    Vec4 ZenithColor = {0.10f, 0.27f, 0.68f, 1.0f};
    Vec4 HorizonColor = {0.58f, 0.74f, 0.94f, 1.0f};
    Vec4 GroundColor = {0.14f, 0.13f, 0.12f, 1.0f};
    IblBakeMode Mode = IblBakeMode::Sky;
    u32 FaceIndex = 0;
    u32 SampleCount = 64;
    u32 SkyTextureBindless = 0xFFFFFFFFu;
    u32 HasSkyTable = 0;
    f32 SkyYawRadians = 0.0f;
    u32 PanoramaCubeDimension = 0;
    u32 SunLit = 0;
};

struct SkyAtmospherePushConstants {
    Vec4 LightDirection = {0.0f, 1.0f, 0.0f, 0.0f};
    Vec4 GroundColor = {0.14f, 0.13f, 0.12f, 1.0f};
    f32 HazeScale = 1.0f;
    f32 CameraRadiusKm = GroundRadiusKm;
    u32 NoiseOctaves = 0;
    Vec4 ZenithFactor = {1.0f, 1.0f, 1.0f, 0.0f};
    Vec4 HorizonFactor = {1.0f, 1.0f, 1.0f, 0.0f};
    Vec4 TowardSunFactor = {1.0f, 1.0f, 1.0f, 0.0f};
};

struct SkyCubePushConstants {
    Vec4 LightDirection = {0.0f, 1.0f, 0.0f, 0.0f};
    GpuClouds Clouds;
    f32 CameraRadiusKm = GroundRadiusKm;
    u32 FaceIndex = 0;
};

struct SkyboxPushConstants {
    u32 ShowsSunDisc = 0;
};

struct PbrPushConstants {
    u32 ExplicitInstanceIndex = 0;
    u32 UseExplicitInstance = 0;
    u32 PassFlags = 0;
    f32 PassAlphaScale = 1.0f;
};

struct ExposurePushConstants {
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
};

struct LocalExposurePushConstants {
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
    u32 FrameIndex = 0;
    u32 Flags = 0;
    u32 Reserved0 = 0;
    f32 HistoryClampScale = 1.25f;
    u32 BeamShadowSegments = 8;
    u32 BeamShadowTaps = 4;
    f32 WeatherCeilingM = 1000.0f;
    // Fog and dust of the weather, lit by the sky. They fill the open air up to the ceiling and keep out of rooms.
    Vec4 WeatherAlbedoAndDensity = {1.0f, 1.0f, 1.0f, 0.0f};
    Vec4 WeatherTravelM = {0.0f, 0.0f, 0.0f, 0.0f}; // w: how much the wind lifts from the ground, from 0 to 1
    Array<UVec4, 16> BeamLightIndices = {};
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
    u32 FirstDraw = 0u; // each particle has a place of its own among the draws
    u32 FirstMeshLod = 0u;
    u32 MeshLodCount = 0u;
    u32 Reserved2 = 0u;
};

// One part of a mesh at one level of detail. The parts of a level stand next to each other, from the finest level on.
struct GpuParticleMeshLod {
    u32 FirstIndex = 0u;
    u32 IndexCount = 0u;
    // How far any part of this level strays from the full mesh.
    f32 SimplifyErrorM = 0.0f;
    // What rays hit of all parts together.
    u32 RayMeshAddressLow = 0u;
    u32 RayMeshAddressHigh = 0u;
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
    u32 EmitterCount = 0;
    u32 SortCount = 0;
    u32 SortBlockSize = 0;
    u32 SortCompareDistance = 0;
    f32 DeltaSec = 0.0f;
    u32 RunCount = 0;
    u32 MeshPass = 0;
    f32 CameraMoveX = 0.0f;
    f32 CameraMoveY = 0.0f;
    f32 CameraMoveZ = 0.0f;
    u32 FirstSpawn = 0;
    u32 LastStep = 1;
    f32 TimeSec = 0.0f;
    u32 HasRayInstances = 0;
    // How much of the world a pixel covers: `PixelSlope * distance + PixelOffsetM`.
    f32 PixelSlope = 0.0f;
    f32 PixelOffsetM = 0.0f;
};

struct ParticlePushConstants {
    Vec4 CameraRight = {1.0f, 0.0f, 0.0f, 0.0f};
    Vec4 CameraUp = {0.0f, 1.0f, 0.0f, 0.0f};
    Vec4 CameraForward = {0.0f, 0.0f, -1.0f, 0.0f};
    u32 SlotCount = 0;
    u32 RunCountWord = 0;
    u32 RunFirstWord = 0;
};

struct TaaPushConstants {
    Mat4 ClipFromPreviousClip = Mat4(1.0f);
    Vec2 InverseResolution = {1.0f / 1280.0f, 1.0f / 720.0f};
    u32 HistoryFrames = 0;
    f32 CurrentWeight = 0.10f;
    u32 HasReactive = 0;
    f32 ReactiveCurrentWeight = 0.75f;
    f32 MotionCurrentWeight = 0.25f;
    f32 HistoryClampScale = 1.25f;
};

struct ToneMapPushConstants {
    u32 HasExposure = 0;
    u32 ToneMapOperator = 0;
    u32 HasLocalExposureGrid = 0;
    f32 BloomIntensity = 0.0f;
    u32 HasBloom = 0;
    u32 HasLut = 0;
    Vec4 ShadowTintAndPivot = {1.0f, 1.0f, 1.0f, 0.25f};
    Vec4 MidtoneTintAndPivot = {1.0f, 1.0f, 1.0f, 0.65f};
    Vec4 HighlightTintAndSaturation = {1.0f, 1.0f, 1.0f, 1.0f};
    f32 Contrast = 1.0f;
    f32 LutStrength = 1.0f;
    f32 LutSize = 2.0f;
    u32 ColorGradingEnabled = 0;
    u32 HasDiffusion = 0;
    f32 DiffusionStrength = 0.0f;
    f32 DiffusionGlowScale = 1.0f;
    f32 VignetteStrength = 0.0f;
    f32 VignetteStartFraction = 0.4f;
    f32 FilmGrainStrength = 0.0f;
    u32 FrameIndex = 0;
};

struct DofPushConstants {
    Vec2 InverseResolution = {1.0f / 1280.0f, 1.0f / 720.0f};
    f32 NearPlane = 0.1f;
    f32 FarPlane = 1000.0f;
    f32 FocusDistance = 2.0f;
    f32 CocPixelScale = 0.0f;
    f32 MaxCocRadiusPixels = 12.0f;
    f32 RadiusStepScale = 1.0f;
};

struct MotionBlurPushConstants {
    Vec2 Resolution = {1280.0f, 720.0f};
    Vec2 InverseResolution = {1.0f / 1280.0f, 1.0f / 720.0f};
    u32 SampleCount = 12;
    f32 NearPlane = 0.1f;
    f32 FarPlane = 1000.0f;
    f32 ShutterFraction = 0.5f;
    f32 MaxRadiusPixels = 24.0f;
    u32 FrameIndex = 0;
    f32 SoftDepthExtentM = 0.15f;
    u32 Orthographic = 0;
};

// What a pass needs to find the places of the surfaces in the depth of the picture, see ScreenSpace.slang.
struct ScreenShape {
    Vec2 InverseResolution = {1.0f / 1280.0f, 1.0f / 720.0f};
    Vec2 JitterNdc = {0.0f, 0.0f};
    Vec2 HalfSlope = {1.0f, 1.0f};
    Vec2 HalfOffset = {0.0f, 0.0f};
    f32 NearPlane = 0.1f;
    f32 FarPlane = 1000.0f;
    u32 Orthographic = 0;
};

struct ScreenOcclusionPushConstants {
    ScreenShape Screen;
    u32 Flags = 0;
    u32 NoiseFrame = 0;
    f32 AoRadiusM = 0.75f;
    f32 AoFalloffRange = 0.6f;
    f32 AoPower = 1.6f;
    u32 AoSliceCount = 4;
    u32 AoStepsPerSlice = 4;
    f32 ContactLengthM = 0.0f;
    Vec4 SunDirectionView = {0.0f, 1.0f, 0.0f, 0.0f};
    f32 ContactThicknessM = 0.02f;
    f32 ContactThicknessPerM = 0.008f;
    u32 ContactStepCount = 24;
};

struct ScreenReflectionPushConstants {
    ScreenShape Screen;
    // What the pass reads from the frame before: the image for the trace, the reflections for the resolve.
    u32 HistoryFrames = 0;
    u32 StepCount = 32;
    u32 NoiseFrame = 0;
    f32 MaxRoughness = 0.5f;
    Vec2 OutputInverseResolution = {1.0f / 640.0f, 1.0f / 360.0f};
    f32 MaxDistanceM = 30.0f;
    f32 ThicknessM = 0.15f;
    Vec4 CameraOriginDelta = {0.0f, 0.0f, 0.0f, 0.0f};
    u32 RefineStepCount = 5;
    f32 ScreenEdgeFade = 0.08f;
    f32 ThicknessPerM = 0.02f;
};

struct SunVisibilityPushConstants {
    ScreenShape Screen;
    u32 NoiseFrame = 0;
};

struct RectLightVisibilityPushConstants {
    ScreenShape Screen;
    // What the filter reads.
    u32 NoiseFrame = 0;
};

struct GiLookupPushConstants {
    ScreenShape Screen;
};

struct BloomPushConstants {
    Vec2 SourceTexelSize = {1.0f / 640.0f, 1.0f / 360.0f};
    f32 Threshold = 1.0f;
    f32 SoftKnee = 0.5f;
    f32 Scatter = 0.7f;
};

// A place where snow or mud was pressed down.
struct GpuGroundMark {
    Vec2 CenterM = {0.0f, 0.0f}; // from the corner of the map, along x and z
    Vec2 HalfAlongM = {0.0f, 0.0f};
    f32 HalfWidthM = 0.05f;
    f32 HeightM = 0.0f; // of the ground, from the base of the map
    f32 SnowDepthM = 0.0f;
    f32 MudDepthM = 0.0f;
    f32 FallenSnowM = 0.0f; // when it was made, as in the globals
    u32 Shape = 0;
    Vec2 Reserved0 = {0.0f, 0.0f};
};

// How far the plants in a cell lean along x and z, from 0 upright to 1 on the ground: now and in the frame before.
struct GpuPlantLean {
    Vec2 Now = {0.0f, 0.0f};
    Vec2 Before = {0.0f, 0.0f};
};

struct SnowMeshPushConstants {
    Mat4 TerrainToCamera = Mat4(1.0f);
    u32 OutputVertexBase = 0;
    u32 DeformedVertexBase = 0;
    Vec2 GridCenterM = {0.0f, 0.0f}; // on the terrain, along its x and z
    UVec2 SampleCounts = {2u, 2u};
    f32 TerrainCellM = 1.0f;
};

// One body that touches water in one simulation step.
struct GpuWaterContact {
    Vec4 CenterAndHalfWidth = {0.0f, 0.0f, 0.0f, 0.0f}; // x and z from the window's corner, y from the surface
    Vec4 MovedAndHalfHeight = {0.0f, 0.0f, 0.0f, 0.0f}; // how far it came in this step, measured from the water
    Vec2 FlowMps = {0.0f, 0.0f}; // of the water around it, along x and z
    Vec2 Reserved0 = {0.0f, 0.0f};
};

// As in plana_asset::cloth_folds.
static const u32 FoldTileTexels = 12u;
static const u32 FoldTileInnerTexels = 10u;
static const u32 FoldShownTilesPerRow = 32u;
static const u32 FoldAtlasTilesPerRow = 128u;
static const u32 FabricKnit = 2u;
static const u32 FabricStocking = 4u;

// A tile of an example that is part of the pose.
struct GpuFoldPart {
    f32 Weight = 0.0f;
    // Of `FoldGroup`.
    u32 Group = 0;
    u32 AtlasTile = 0;
};

struct MixClothFoldsPushConstants {
    u32 FirstTile = 0;
};

struct WaterRipplesPushConstants {
    IVec2 WindowMoveCells = {0, 0};
    u32 HasSource = 0;
    u32 FirstContact = 0;
    u32 ContactCount = 0;
    f32 DeltaSec = 1.0f / 60.0f;
};

static const u32 PrecipitationRain = 0u;
static const u32 PrecipitationSnow = 1u;
static const u32 PrecipitationSplash = 2u;
static const u32 PrecipitationLightning = 3u;
static const u32 PrecipitationSand = 4u;

struct PrecipitationPushConstants {
    Vec4 TravelAndBoxM = {0.0f, 0.0f, 0.0f, 16.0f};
    Vec4 VelocityAndStreakSec = {0.0f, -8.0f, 0.0f, 0.02f};
    u32 Shape = 0;
    f32 RadiusM = 0.001f;
    f32 Opacity = 1.0f;
    f32 NearestM = 0.0f;
    u32 Seed = 0;
};

struct ParticleRefractionPushConstants {
    Vec2 AspectScale = {1.0f, 1.0f};
};

struct FxaaPushConstants {
    Vec2 InverseResolution = {1.0f / 1280.0f, 1.0f / 720.0f};
    f32 DitherStep = 0.0f;
};

struct DisplayOutputPushConstants {
    Vec2 InverseResolution = {1.0f / 1280.0f, 1.0f / 720.0f};
    f32 Sharpness = 0.0f;
    f32 DitherStep = 0.0f;
};

struct OverlayPushConstants {
    Vec4 CornerRadii = {0.0f, 0.0f, 0.0f, 0.0f};
    Vec2 RectMin = {0.0f, 0.0f};
    Vec2 RectSize = {0.0f, 0.0f};
    Vec2 GradientDirection = {0.0f, 0.0f};
    Vec2 ClipPerPixel = {1.0f, 1.0f};
    UiShapeKind ShapeKind = UiShapeKind::Triangles;
    f32 BorderWidth = 0.0f;
    u32 BorderColorRgba8 = 0;
    u32 GradientEndColorRgba8 = 0;
    f32 RectRotationRadians = 0.0f;
    f32 RadialFraction = 1.0f;
    f32 RadialStartRadians = 0.0f;
    f32 TextGrowPixels = 0.0f;
};

struct SelectionOutlinePushConstants {
    Vec4 OutlineColor = {1.0f, 0.58f, 0.10f, 0.95f};
    Vec2 InverseResolution = {1.0f / 1280.0f, 1.0f / 720.0f};
    f32 ThicknessPixels = 2.25f;
};

struct ToneCurveSettings {
    f32 NeutralCompressionStartRatio;
    f32 NeutralDesaturationStrength;
    f32 Gt7PaperWhiteNits;
    f32 Gt7ShoulderAlpha;
    f32 Gt7ToeEndRatio;
    f32 Gt7LinearSectionFraction;
    f32 Gt7ToeStrength;
    f32 Gt7ChromaBlend;
    f32 Gt7ChromaFadeStartRatio;
    f32 Gt7ChromaFadeEndRatio;
};
