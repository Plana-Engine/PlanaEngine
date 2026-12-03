#pragma once

#include <array>
#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "plana/asset/AssetFormat.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::render {

enum class RenderMeshKind : u8 {
    DemoCube = 0,
    Box = 1,
    Sphere = 2,
    Plane = 3,
};

enum class ToneMapOperator : u8 {
    Aces = 0,
    Agx = 1,
    Neutral = 2,
    Gt = 3,
    AgxPunchy = 4,
    Gt7 = 5,
    TonyMcMapface = 6,
};

enum class AntiAliasingMode : u8 {
    None = 0,
    Fxaa = 1,
    Taa = 2,
};

enum class RenderShadingOverride : u8 {
    FromMaterial = 0,
    LitPbr = 1,
    Unlit = 2,
    Toon = 3,
};

struct RenderEnvironmentSettings {
    core::Vec3 SkyZenithColor{0.10f, 0.27f, 0.68f};
    core::Vec3 SkyHorizonColor{0.58f, 0.74f, 0.94f};
    core::Vec3 GroundColor{0.14f, 0.13f, 0.12f};
    core::Vec3 SunColor{1.0f, 0.96f, 0.90f};
    // Pre-exposed values: the runtime converts physical units (lux, cd/m2) with the camera's EV100 exposure
    // (world::light_units::ExposureFromEv100), so the renderer never sees raw physical magnitudes.
    f32 SunIntensity = 3.2f;
    f32 IblIntensity = 1.0f;
    f32 ShadowMaxDistance = 85.0f;
    f32 ShadowNormalBias = 0.025f;
    u32 ShadowCascadeCount = 4;
    u32 ShadowMapResolution = 1024;
    // Screen-space contact shadow ray length of the sun in meters (world::DirectionalLightComponent); 0 = off.
    f32 ContactShadowLengthM = 0.0f;
};

// Physically based thin-lens Bokeh depth of field (portrait / close-up focusing).
struct RenderDepthOfFieldSettings {
    bool Enabled = false;
    f32 FocusDistanceM = 2.0f;
    f32 ApertureFStop = 2.0f;
    f32 SensorHeightMm = 24.0f;
    f32 MaxCocRadiusPixels = 14.0f;
    // Bokeh radii are authored against this vertical resolution and scaled to the real viewport.
    f32 ReferenceHeightPixels = 1080.0f;
};

// Multi-level mip-chain Dual-Kawase bloom.
struct RenderBloomSettings {
    bool Enabled = false;
    f32 Threshold = 1.0f;
    f32 SoftKnee = 0.5f;
    f32 Intensity = 0.06f;
    f32 Scatter = 0.7f;
    u32 MipCount = 5;
};

// Stylized color grading applied after tone mapping (Shadow / Midtone / Highlight tints + LUT).
struct RenderColorGradingSettings {
    bool Enabled = false;
    core::Vec3 ShadowTint{1.0f, 1.0f, 1.0f};
    core::Vec3 MidtoneTint{1.0f, 1.0f, 1.0f};
    core::Vec3 HighlightTint{1.0f, 1.0f, 1.0f};
    f32 ShadowMidPivot = 0.25f;
    f32 MidHighlightPivot = 0.65f;
    f32 Saturation = 1.0f;
    f32 Contrast = 1.0f;
    f32 LutStrength = 1.0f;
    // Unwrapped 3D LUT strip (LutSize^2 x LutSize RGBA8, slices laid out along +X). Empty = none.
    u32 LutSize = 0;
    u64 LutRevision = 0;
    std::shared_ptr<const std::vector<u8>> LutStripRgba8;
};

// Screen-space ambient occlusion (GTAO after Jimenez et al. 2016, following Intel XeGTAO, MIT). Darkens only ambient
// / IBL light, never direct light. Needs the depth prepass, which the renderer then runs for every scene.
struct RenderAmbientOcclusionSettings {
    bool Enabled = false;
    // World-space search radius in meters.
    f32 RadiusM = 0.75f;
    // Fraction of the radius over which occluders fade out (avoids a hard cut at RadiusM).
    f32 FalloffRange = 0.6f;
    // Exponent on the visibility: 1 = physically based, higher = darker contact areas.
    f32 Power = 1.6f;
    // Directions around each pixel and depth samples per direction side.
    u32 SliceCount = 2;
    u32 StepsPerSlice = 4;
};

struct RenderPostProcessSettings {
    ToneMapOperator ToneMapper = ToneMapOperator::Neutral;
    AntiAliasingMode AntiAliasing = AntiAliasingMode::Fxaa;
    bool AutoExposureEnabled = true;
    // Active camera EV100 the runtime already applied to every light value (reported by Inspect(), not used here).
    f32 CameraExposureEv100 = 0.0f;
    // Stops on top of the camera's EV100 pre-exposure (positive = brighter). Manual mode applies it directly;
    // auto mode adds it to the metered target and clamps the result to [Min, Max] stops.
    f32 ExposureCompensationEv = 0.0f;
    f32 AutoExposureMinCompensationEv = -2.737f;
    f32 AutoExposureMaxCompensationEv = 2.0f;
    f32 AdaptationSpeed = 3.0f;
    bool ForceInstantExposure = false;
    bool GpuCullingEnabled = true;
    u32 DebugViewMode = 0;
    RenderDepthOfFieldSettings DepthOfField{};
    RenderBloomSettings Bloom{};
    RenderColorGradingSettings ColorGrading{};
    RenderAmbientOcclusionSettings AmbientOcclusion{};
};

// One row of the multi-layer Toon ramp LUT atlas (indexed by asset::MaterialPartRole). The defaults are the
// "default" row of runtime::ToonLookParams (RampDefault), which holds this struct.
struct RenderToonRampRow {
    f32 ShadowThreshold = 0.50f;
    f32 ShadowSoftness = 0.045f;
    f32 DeepShadowThreshold = 0.18f;
    f32 DeepShadowSoftness = 0.10f;
    core::Vec3 ShadowTint{0.60f, 0.58f, 0.72f};
    core::Vec3 DeepShadowTint{0.40f, 0.38f, 0.55f};
};

inline constexpr u32 ToonRampRowCount = 8;

// Character shading look values held by both the "toon" tuning profile (runtime::ToonLookParams) and the per-frame
// render settings (RenderToonSettings), so the defaults exist once.
struct ToonShadingParams {
    f32 DirectLightScale = 1.0f;
    // Sky fill added on top of the ramp. Other toon shaders keep it small (UTS / lilToon default 0) because the ramp
    // shadow tint already sets the shaded side; 0.75 washed the shaded half of a sunny face up to the lit half.
    f32 AmbientScale = 0.45f;
    // Cap on a toon character's exposed light, hue kept (like UTS "Limit Light Intensity" / lilToon's light max of
    // 1): the key light plus sky fill together, and each other local light on its own. Keeps lit skin below tone-map
    // white in strong sun or spots; dim scenes are unaffected. 1.0 suits night/indoor; day scenes pick the "daylight"
    // toon profile (0.7).
    f32 LightMax = 1.0f;
    f32 IblFlatten = 0.75f;
    f32 MinShadowLight = 0.0f;
    // Character indirect light (Wuthering Waves, Unreal Fest 2025): normals lean toward the camera, head parts use a
    // sphere around the head, and the result is clamped in HSV against the sky's up/down average irradiance.
    f32 IndirectCameraPull = 0.35f;
    f32 IndirectHeadSpherical = 1.0f;
    f32 IndirectMaxSaturation = 0.45f;
    f32 IndirectSkinSaturation = 0.6f;
    f32 IndirectMinValueRatio = 0.6f;
    f32 IndirectMaxValueRatio = 1.25f;
    // Characters ignore shadow-map occluders closer than this toward the key light (their own chin, bangs, arms);
    // scene objects farther away still shadow them. 0 keeps every self-shadow.
    f32 SelfShadowSkipM = 0.5f;

    core::Vec3 SssTint{1.0f, 0.42f, 0.30f};
    f32 SssStrength = 0.22f;

    bool RimEnabled = true;
    core::Vec3 RimColor{1.0f, 0.97f, 0.92f};
    f32 RimStrength = 0.55f;
    f32 RimWidthPixels = 3.5f;
    f32 RimDepthThresholdM = 0.06f;
    f32 RimShadowSideScale = 0.35f;
    // 1 = rim only on the silhouette edge facing the key light on screen (full silhouette when the light is straight
    // behind or in front of the character), 0 = rim around the whole silhouette.
    f32 RimLightFacing = 1.0f;

    f32 FaceSdfSoftness = 0.04f;
    f32 FaceSphericalNormalBlend = 0.80f;
    f32 FaceCenterHeightM = 0.085f;
    f32 FaceRadiusM = 0.13f;
    bool HairShadowEnabled = true;
    f32 HairShadowOffsetPixels = 7.0f;
    f32 HairShadowStrength = 0.55f;
    f32 HairShadowMaxDepthM = 0.12f;

    f32 HairSpecularStrength = 0.20f;
    f32 HairSpecularExponent = 220.0f;
    f32 HairSpecularShift = 0.12f;
    f32 HairSecondaryStrength = 0.06f;
    f32 HairSecondaryExponent = 40.0f;
    f32 HairSecondaryShift = -0.18f;

    f32 EyeParallaxDepth = 0.012f;
    f32 EyeHighlightStrength = 1.4f;
    f32 EyeHighlightExponent = 180.0f;
    bool SeeThroughEnabled = true;
    f32 SeeThroughOpacity = 0.55f;

    f32 SpecularStrength = 0.85f;
    f32 MatCapStrength = 0.65f;

    // How much screen-space AO darkens Toon ambient light (0 = none, 1 = full, like PBR). Face, brow and eye parts
    // never take screen-space AO or contact shadows: the face SDF owns their shading.
    f32 ScreenAoStrength = 0.5f;

    bool OutlineEnabled = true;
    f32 OutlineWidthPixels = 1.6f;
    f32 OutlineMaxWidthM = 0.004f;
    f32 OutlineFadeStartM = 14.0f;
    f32 OutlineFadeEndM = 38.0f;
    f32 OutlineDepthBias = 0.0006f;
    core::Vec3 OutlineDarkTint{0.28f, 0.22f, 0.26f};
};

// Scene-wide subculture (NPR / PBR hybrid) character shading look extracted from Toon tuning.
struct RenderToonSettings {
    ToonShadingParams Shading{};
    std::array<RenderToonRampRow, ToonRampRowCount> RampRows{};
    u64 RampRevision = 1;
    f32 OutlineReferenceHeightPixels = 1080.0f;
};

// Camera state anchored in 64-bit world space (WorldPos64).
// View matrix is always constructed around camera-relative (0, 0, 0) in float32 to eliminate
// large-world floating-point jitter across open-world coordinates.
struct CameraData {
    core::WorldPos64 WorldOrigin{0.0, 1.6, 3.6};
    core::Vec3 Forward = glm::normalize(core::Vec3{0.0f, -0.40f, -1.0f});
    core::Vec3 Up{0.0f, 1.0f, 0.0f};
    f32 FovYRadians = glm::radians(55.0f);
    f32 AspectRatio = 16.0f / 9.0f;
    f32 NearPlane = 0.1f;
    f32 FarPlane = 1000.0f;

    [[nodiscard]] core::Mat4 ComputeCameraRelativeView() const noexcept {
        const core::Vec3 SafeForward = glm::normalize(Forward);
        return glm::lookAtRH(core::Vec3{0.0f, 0.0f, 0.0f}, SafeForward, Up);
    }

    [[nodiscard]] core::Mat4 ComputeProjection() const noexcept {
        const f32 SafeAspect = (AspectRatio > 0.0001f) ? AspectRatio : 1.0f;
        return glm::perspectiveRH_ZO(FovYRadians, SafeAspect, NearPlane, FarPlane);
    }

    [[nodiscard]] core::Mat4 ComputeCameraRelativeViewProj() const noexcept {
        return ComputeProjection() * ComputeCameraRelativeView();
    }
};

struct RenderMorphWeight {
    std::string TargetName;
    i32 TargetIndex = -1;
    f32 Weight = 0.0f;
    f32 PrevWeight = 0.0f;
};

struct RenderObject {
    u64 EntityId = 0;
    RenderMeshKind MeshKind = RenderMeshKind::DemoCube;
    std::string CookedMeshPath;
    std::string MaterialOverridePath;
    core::WorldPos64 WorldPosition{0.0, 0.0, 0.0};
    core::Quat Rotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 Scale{1.0f, 1.0f, 1.0f};
    core::WorldPos64 PrevWorldPosition{0.0, 0.0, 0.0};
    core::Quat PrevRotation{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 PrevScale{1.0f, 1.0f, 1.0f};
    core::Vec4 TintColor{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec2 UvScale{1.0f, 1.0f};
    bool UseBindlessChecker = true;
    bool CastShadows = true;
    bool WaitForAssetLoad = false;
    bool HasPrevTransform = false;
    bool HasLocalMatrix = false;
    bool HasSkinning = false;
    u32 BonePaletteOffset = 0;
    u32 PrevBonePaletteOffset = 0;
    u32 BoneCount = 0;
    u32 MorphChannelOffset = 0;
    u32 MorphChannelCount = 0;
    f32 BoundsRadiusOverride = 0.0f;
    f32 LodBias = 1.0f;
    i32 ForcedLodLevel = -1;
    core::Mat4 LocalMatrix{1.0f};
    RenderShadingOverride ShadingOverride = RenderShadingOverride::FromMaterial;

    // Optional head / face frame (ToonFace SDF shadows, spherical normal correction, eye & brow
    // see-through). Derived from the object transform when HasFaceFrame == false.
    bool HasFaceFrame = false;
    core::WorldPos64 FaceCenterWorld{0.0, 0.0, 0.0};
    core::Vec3 FaceForward{0.0f, 0.0f, 1.0f};
    core::Vec3 FaceRight{1.0f, 0.0f, 0.0f};
    f32 FaceRadius = 0.13f;

    // Subtracts CameraOrigin in float64 BEFORE converting translation to float32.
    [[nodiscard]] core::Mat4 BuildCameraRelativeModelMatrix(const core::WorldPos64& CameraOrigin) const noexcept {
        const core::Vec3 CameraRelativePos = WorldPosition.ToCameraRelative(CameraOrigin);
        const core::Mat4 Trans = glm::translate(core::Mat4{1.0f}, CameraRelativePos);
        const core::Mat4 Rot = glm::mat4_cast(Rotation);
        const core::Mat4 Scl = glm::scale(core::Mat4{1.0f}, Scale);
        const core::Mat4 EntityMat = Trans * Rot * Scl;
        return HasLocalMatrix ? (EntityMat * LocalMatrix) : EntityMat;
    }

    [[nodiscard]] core::Mat4 BuildPrevCameraRelativeModelMatrix(
        const core::WorldPos64& PrevCameraOrigin
    ) const noexcept {
        if (!HasPrevTransform) {
            return BuildCameraRelativeModelMatrix(PrevCameraOrigin);
        }
        const core::Vec3 CameraRelativePos = PrevWorldPosition.ToCameraRelative(PrevCameraOrigin);
        const core::Mat4 Trans = glm::translate(core::Mat4{1.0f}, CameraRelativePos);
        const core::Mat4 Rot = glm::mat4_cast(PrevRotation);
        const core::Mat4 Scl = glm::scale(core::Mat4{1.0f}, PrevScale);
        const core::Mat4 EntityMat = Trans * Rot * Scl;
        return HasLocalMatrix ? (EntityMat * LocalMatrix) : EntityMat;
    }

    [[nodiscard]] core::Mat3 BuildNormalMatrix() const noexcept {
        const core::Mat4 Linear4 = HasLocalMatrix
            ? (glm::mat4_cast(Rotation) * glm::scale(core::Mat4{1.0f}, Scale) * LocalMatrix)
            : (glm::mat4_cast(Rotation) * glm::scale(core::Mat4{1.0f}, Scale));
        const core::Mat3 Upper3 = glm::mat3(Linear4);
        return core::Mat3{
            glm::cross(Upper3[1], Upper3[2]),
            glm::cross(Upper3[2], Upper3[0]),
            glm::cross(Upper3[0], Upper3[1]),
        };
    }
};

struct DebugLineSegment {
    core::Vec3 CameraRelativeStart{0.0f, 0.0f, 0.0f};
    core::Vec3 CameraRelativeEnd{0.0f, 0.0f, 0.0f};
    core::Vec4 Color{1.0f, 1.0f, 1.0f, 1.0f};
    bool DepthTest = true;
};

enum class RenderLocalLightType : u8 {
    Point = 0,
    Spot = 1,
};

// M7 point / spot light extracted from PointLightComponent / SpotLightComponent (enabled lights only).
struct RenderLocalLight {
    RenderLocalLightType Type = RenderLocalLightType::Point;
    core::WorldPos64 WorldPosition{0.0, 0.0, 0.0};
    // Unit world-space direction the spot light shines toward (entity local +Z).
    core::Vec3 Direction{0.0f, 0.0f, 1.0f};
    core::Vec3 Color{1.0f, 1.0f, 1.0f};
    f32 Intensity = 1.0f;
    f32 RangeM = 8.0f;
    f32 InnerConeRadians = 0.0f;
    f32 OuterConeRadians = 0.0f;
    bool CastShadows = false;
    f32 VolumetricScale = 1.0f;
    bool ToonKeyLight = false;
    u64 EntityId = 0;
};

// M7 local light settings (engine tuning).
struct RenderLocalLightSettings {
    // CastShadows spot lights that get a shadow atlas tile, by priority (0 = no local shadows).
    u32 MaxShadowedLights = 8;
    u32 ShadowAtlasResolution = 2048;
};

// M7 volumetric fog and light scattering ("environment" tuning domain, picked by
// world::EnvironmentComponent::FogProfile). Disabled = no volumetric passes run.
// How spot beams (spot lights with VolumetricScale > 0 picked for beams) are drawn. M8 R1 compared four methods and
// kept Analytic (the default) plus Raymarch as the quality reference; RaymarchHalf (upsample noise) and Mesh (costlier
// and noisier than Analytic) were removed.
enum class SpotBeamMethod : u8 {
    // Full-resolution ray march of each beam cone with the shadow atlas (M7). Reference for Analytic.
    Raymarch = 0,
    // Closed-form in-scatter per pixel and beam in the fog apply pass; spots with a shadow atlas tile add one
    // dithered shadow tap per chord segment (performer shadow shafts).
    Analytic = 1,
};

struct RenderVolumetricSettings {
    bool Enabled = false;
    // Uniform extinction per meter plus an exponential height layer: HeightDensity * exp(-(y - HeightBaseY) *
    // HeightFalloff) (world meters).
    f32 Density = 0.0f;
    f32 HeightDensity = 0.0f;
    f64 HeightBaseY = 0.0;
    f32 HeightFalloff = 0.5f;
    // Single-scattering albedo (scattering = extinction * albedo).
    core::Vec3 Albedo{1.0f, 1.0f, 1.0f};
    // Henyey-Greenstein phase anisotropy (0 = isotropic, > 0 = forward scattering toward the viewer).
    f32 Anisotropy = 0.3f;
    f32 SunScatterScale = 1.0f;
    f32 LocalLightScatterScale = 1.0f;
    // Constant ambient in-scatter (sky fill) so fog without lights is not black.
    core::Vec3 AmbientRadiance{0.0f, 0.0f, 0.0f};
    // Froxel grid: screen tiles of FroxelTileSizePixels, FroxelSlices exponential depth slices up to MaxDistanceM.
    f32 MaxDistanceM = 64.0f;
    u32 FroxelTileSizePixels = 8;
    u32 FroxelSlices = 64;
    // Weight of the reprojected previous frame (0 = no temporal reuse).
    f32 TemporalBlend = 0.85f;
    // Spot lights with VolumetricScale > 0 drawn as beams (BeamMethod) instead of froxel in-scatter, up to
    // BeamMaxLights by priority; the rest stay in the froxels. BeamSteps is the full-resolution march step count.
    bool SpotBeamRaymarch = false;
    u32 BeamMaxLights = 8;
    u32 BeamSteps = 24;
    SpotBeamMethod BeamMethod = SpotBeamMethod::Analytic;
    // M8 R2: per-frame XY sub-tile jitter of the froxel samples, reprojected history clamped to the current
    // neighborhood (fast response to light changes), and a 4-tap blur when the volume is applied (no tile grid).
    // false = the M7 path (centered XY, unclamped history, single tap), kept for comparisons.
    bool StableFroxels = true;
};

// Immutable per-frame snapshot extracted during FrameStage::RenderSync.
// Live material look overrides keyed by material logical path (`<model>/mat_<n>`): the whole effective
// MaterialBinaryDesc that replaces the cooked one while drawing. Texture references stay the cooked ones.
using MaterialOverrideMap = std::map<std::string, asset::MaterialBinaryDesc, std::less<>>;

struct RenderScene {
    u64 FrameIndex = 0;
    u64 SimTick = 0;
    f32 DeltaSeconds = 1.0f / 60.0f;
    bool UsePbrPipeline = false;
    CameraData Camera{};
    // Changes whenever the view jumps instead of moving (a camera cut, a teleport, or another camera becoming
    // active). On a change the renderer drops TAA / fog / auto-exposure history, uses the current camera as the
    // previous one for motion vectors, and restarts its jitter sequences, so the frame after a cut matches a run
    // that started at the new view.
    u64 CameraCutKey = 0;
    core::Vec3 SunDirection = glm::normalize(core::Vec3{0.55f, 0.80f, 0.65f});
    RenderEnvironmentSettings Environment{};
    RenderPostProcessSettings PostProcess{};
    RenderToonSettings Toon{};
    std::vector<RenderObject> Objects;
    std::vector<RenderLocalLight> LocalLights;
    RenderLocalLightSettings LocalLightSettings{};
    RenderVolumetricSettings Volumetrics{};
    std::vector<core::Mat4> BoneMatrices;
    std::vector<core::Mat4> PrevBoneMatrices;
    std::vector<RenderMorphWeight> MorphChannels;
    std::vector<DebugLineSegment> DebugLines;
    // Live material look overrides (agent material.patch); null when there are none.
    std::shared_ptr<const MaterialOverrideMap> MaterialOverrides;
};

}  // namespace plana::render
