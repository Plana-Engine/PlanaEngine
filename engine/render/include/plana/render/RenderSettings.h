#pragma once

// Per-frame look settings the renderer reads from RenderScene (tone mapping, post-processing, toon shading,
// local light and volumetric fog settings). The runtime fills them each frame from the engine-wide render settings
// and budgets ("render", render_extract::RenderTuningParams), the scene's toon look (render_extract::ToonComponent),
// its fog (render_extract::FogComponent) and the camera's post-processing (render_extract::PostProcessComponent).
// Nothing else writes them.

#include <array>
#include <memory>
#include <string>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/render/ShaderInterop.h"

namespace plana::render {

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

enum class VisualizationMode : u32 {
    Lit = interop::VisualizationModeLit,
    WorldNormal = interop::VisualizationModeWorldNormal,
    OrmMaterial = interop::VisualizationModeOrmMaterial,
    CsmCascades = interop::VisualizationModeCsmCascades,
    ScreenOcclusion = interop::VisualizationModeScreenOcclusion,
    ToonRamp = interop::VisualizationModeToonRamp,
    ToonShadow = interop::VisualizationModeToonShadow,
    ToonFaceSdf = interop::VisualizationModeToonFaceSdf,
    PartRole = interop::VisualizationModePartRole,
    Unlit = interop::VisualizationModeUnlit,
    BaseColor = interop::VisualizationModeBaseColor,
    LightingOnly = interop::VisualizationModeLightingOnly,
    DetailLighting = interop::VisualizationModeDetailLighting,
    Roughness = interop::VisualizationModeRoughness,
    Metallic = interop::VisualizationModeMetallic,
    ShadingModel = interop::VisualizationModeShadingModel,
    Wireframe = interop::VisualizationModeWireframe,
    MeshLod = interop::VisualizationModeMeshLod,
    SceneDepth = interop::VisualizationModeSceneDepth,
    MotionVectors = interop::VisualizationModeMotionVectors,
    LightComplexity = interop::VisualizationModeLightComplexity,
    ScreenReflections = interop::VisualizationModeScreenReflections,
};

struct RenderEnvironmentSettings {
    core::Vec3 SkyZenithColor{0.10f, 0.27f, 0.68f};
    core::Vec3 SkyHorizonColor{0.58f, 0.74f, 0.94f};
    core::Vec3 GroundColor{0.14f, 0.13f, 0.12f};
    std::string SkyTexturePath;  // cooked equirectangular HDR panorama; empty = the gradient of the three colors above
    f32 SkyYawRadians = 0.0f;
    core::Vec3 SunColor{1.0f, 0.96f, 0.90f};
    f32 SunIntensity = 3.2f;
    f32 IblIntensity = 1.0f;
    f32 ShadowMaxDistanceM = 85.0f;
    f32 ShadowNormalBiasM = 0.025f;
    u32 ShadowCascadeCount = 4;
    f32 ShadowCascadeSplitBlend = 0.65f;
    u32 ShadowMapResolution = 2048;
    f32 ContactShadowLengthM = 0.0f;
};

struct RenderDepthOfFieldSettings {
    bool Enabled = false;
    f32 FocusDistanceM = 2.0f;
    f32 ApertureFStop = 2.0f;
    f32 SensorHeightMm = 24.0f;
    f32 MaxCocRadiusPixels = 14.0f;
    f32 ReferenceHeightPixels = 1080.0f;
};

// Camera and object motion blur from the velocity buffer (McGuire et al. 2012 reconstruction filter), after TAA and
// depth of field.
struct RenderMotionBlurSettings {
    bool Enabled = false;
    f32 ShutterFraction = 0.5f;
    f32 MaxRadiusPixels = 24.0f;
    u32 SampleCount = 12;
    f32 ReferenceHeightPixels = 1080.0f;
};

struct RenderBloomSettings {
    bool Enabled = false;
    f32 ThresholdRatio = 1.0f;
    f32 SoftKneeRatio = 0.5f;
    f32 IntensityScale = 0.06f;
    f32 ScatterFraction = 0.7f;
    u32 MipCount = 5;
    f32 DiffusionStrength = 0.0f;
    f32 DiffusionScatterFraction = 0.8f;
};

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
    u32 LutSize = 0;
    u64 LutRevision = 0;
    std::shared_ptr<const std::vector<u8>> LutStripRgba8;
};

// Screen-space ambient occlusion (GTAO after Jimenez et al. 2016, following Intel XeGTAO, MIT). Darkens only ambient
// / IBL light, never direct light. Needs the depth prepass, which the renderer then runs for every scene.
struct RenderAmbientOcclusionSettings {
    bool Enabled = false;
    f32 RadiusM = 0.75f;
    f32 FalloffRangeFraction = 0.6f;
    f32 PowerExponent = 1.6f;
    u32 SliceCount = 2;
    u32 StepsPerSlice = 4;
};

enum class ScreenReflectionQuality : u8 {
    Off = 0,
    Low = 1,
    Medium = 2,
    High = 3,
};

struct RenderScreenReflectionSettings {
    ScreenReflectionQuality Quality = ScreenReflectionQuality::Off;
    f32 MaxRoughness = 0.5f;
    f32 MaxDistanceM = 30.0f;
    f32 ThicknessM = 0.15f;
};

struct RenderGiSettings {
    bool Enabled = true;
    u32 ProbesPerFrame = 2048;
    f32 HistoryWeight = 0.95f;
};

struct RenderScreenEffectSettings {
    f32 VignetteStrength = 0.0f;
    f32 VignetteStartFraction = 0.4f;
    f32 FilmGrainStrength = 0.0f;
};

// Fine quality and cost values of the single effects, the same for every scene. The defaults suit most scenes.
struct RenderAdvancedSettings {
    f32 SunShadowFilterScale = 1.25f;
    f32 LocalShadowFilterScale = 1.0f;

    u32 ContactShadowSteps = 24;
    f32 ContactShadowThicknessM = 0.02f;
    f32 ContactShadowThicknessPerM = 0.008f;

    f32 TaaCurrentWeight = 0.10f;
    f32 TaaMotionCurrentWeight = 0.25f;
    f32 TaaHistoryClampScale = 1.25f;

    u32 ScreenReflectionRefineSteps = 5;
    f32 ScreenReflectionEdgeFadeFraction = 0.08f;
    f32 ScreenReflectionThicknessPerM = 0.02f;

    f32 MotionBlurDepthExtentM = 0.15f;

    f32 ExposureMinMeteredRatio = 0.04f;
    f32 ExposureMaxMeteredRatio = 16.0f;

    f32 FogHistoryClampScale = 1.25f;
    u32 FogBeamShadowSegments = 8;
    u32 FogBeamShadowTaps = 4;

    u32 GiRaysPerProbe = 128;
    f32 GiFastHistoryWeight = 0.8f;
    f32 GiSurfaceBiasFraction = 0.3f;

    u32 SkyGradientCubeResolution = 128;
    u32 SkyPanoramaCubeResolution = 1024;
    u32 SkyLightSampleCount = 64;
};

// The curve constants of the tone mapping operators that have any; each operator reads only its own. The renderer
// uploads this struct as it is: ToneCurveSettings in ToneMap.slang mirrors it.
struct RenderToneCurveSettings {
    f32 NeutralCompressionStartRatio = 0.76f;
    f32 NeutralDesaturationStrength = 0.15f;

    f32 AgxPunchyExponent = 1.35f;
    f32 AgxPunchySaturation = 1.4f;

    f32 GtContrast = 1.0f;
    f32 GtLinearStartRatio = 0.22f;
    f32 GtLinearLengthFraction = 0.4f;
    f32 GtToeExponent = 1.33f;
    f32 GtPedestalFraction = 0.0f;

    f32 Gt7PaperWhiteNits = 250.0f;
    f32 Gt7ShoulderAlpha = 0.25f;
    f32 Gt7ToeEndRatio = 0.538f;
    f32 Gt7LinearSectionFraction = 0.444f;
    f32 Gt7ToeStrength = 1.28f;
    f32 Gt7ChromaBlend = 0.6f;
    f32 Gt7ChromaFadeStartRatio = 0.98f;
    f32 Gt7ChromaFadeEndRatio = 1.16f;
};

struct RenderPostProcessSettings {
    ToneMapOperator ToneMapper = ToneMapOperator::Neutral;
    AntiAliasingMode AntiAliasing = AntiAliasingMode::Taa;
    f32 TaaReactiveCurrentWeight = 0.75f;
    bool AutoExposureEnabled = true;
    f32 CameraExposureEv100 = 0.0f;
    f32 ExposureCompensationEv = 0.0f;
    f32 AutoExposureMinCompensationEv = -2.737f;
    f32 AutoExposureMaxCompensationEv = 2.0f;
    f32 AdaptationSpeed = 3.0f;
    bool ForceInstantExposure = false;
    bool GpuCullingEnabled = true;
    bool OcclusionCullingEnabled = true;
    u32 TextureMaxAnisotropy = 8;
    u32 ReflectionProbeResolution = 128;
    u32 VisualizationMode = interop::VisualizationModeLit;
    RenderDepthOfFieldSettings DepthOfField{};
    RenderMotionBlurSettings MotionBlur{};
    RenderBloomSettings Bloom{};
    RenderColorGradingSettings ColorGrading{};
    RenderAmbientOcclusionSettings AmbientOcclusion{};
    RenderScreenReflectionSettings ScreenReflections{};
    RenderGiSettings Gi{};
    RenderScreenEffectSettings ScreenEffects{};
    RenderAdvancedSettings Advanced{};
    RenderToneCurveSettings ToneCurve{};
};

struct RenderToonRampRow {
    f32 ShadowThresholdRatio = 0.50f;
    f32 ShadowSoftnessRatio = 0.045f;
    f32 DeepShadowThresholdRatio = 0.18f;
    f32 DeepShadowSoftnessRatio = 0.10f;
    core::Vec3 ShadowTint{0.60f, 0.58f, 0.72f};
    core::Vec3 DeepShadowTint{0.40f, 0.38f, 0.55f};

    [[nodiscard]] bool operator==(const RenderToonRampRow&) const = default;
};

inline constexpr u32 ToonRampRowCount = 8;

struct ToonShadingParams {
    f32 DirectLightScale = 1.0f;
    f32 AmbientScale = 0.45f;
    f32 LightMaxRatio = 1.0f;
    f32 IblFlattenBlend = 0.75f;
    f32 MinShadowLightRatio = 0.0f;
    // Character indirect light (Wuthering Waves, Unreal Fest 2025): normals lean toward the camera, head parts use a
    // sphere around the head, and the result is clamped in HSV against the sky's up/down average irradiance.
    f32 IndirectCameraPullBlend = 0.35f;
    f32 IndirectHeadSphericalBlend = 1.0f;
    f32 IndirectMaxSaturation = 0.45f;
    f32 IndirectSkinSaturation = 0.6f;
    f32 IndirectMinValueRatio = 0.6f;
    f32 IndirectMaxValueRatio = 1.25f;
    f32 SelfShadowSkipM = 0.5f;

    core::Vec3 SssTint{1.0f, 0.42f, 0.30f};
    f32 SssStrength = 0.22f;
    core::Vec3 ShadowCoolTint{0.78f, 0.84f, 1.0f};
    f32 ShadowCoolBlend = 0.0f;

    bool RimEnabled = true;
    core::Vec3 RimColor{1.0f, 0.97f, 0.92f};
    f32 RimStrength = 0.55f;
    f32 RimWidthPixels = 3.5f;
    f32 RimDepthThresholdM = 0.06f;
    f32 RimShadowSideScale = 0.35f;
    f32 RimLightFacingBlend = 1.0f;
    f32 RimFresnelExponent = 2.0f;
    f32 RimDarkStrength = 0.12f;

    f32 FaceSdfSoftnessRatio = 0.04f;
    f32 FaceSphericalNormalBlend = 0.80f;
    f32 FaceCenterHeightM = 0.085f;
    f32 FaceRadiusM = 0.13f;
    f32 FaceNoseLineStrength = 0.45f;
    bool HairShadowEnabled = true;
    f32 HairShadowOffsetPixels = 7.0f;
    f32 HairShadowStrength = 0.55f;
    f32 HairShadowMaxDepthM = 0.12f;

    f32 HairSpecularStrength = 0.20f;
    f32 HairSpecularExponent = 220.0f;
    f32 HairSpecularShiftRatio = 0.12f;
    f32 HairSphericalBlend = 0.65f;
    f32 HairSecondaryStrength = 0.06f;
    f32 HairSecondaryExponent = 40.0f;
    f32 HairSecondaryShiftRatio = -0.18f;
    f32 HairViewLockBlend = 0.30f;

    f32 EyeParallaxDepthUv = 0.012f;
    f32 EyeHighlightStrength = 1.4f;
    f32 EyeHighlightExponent = 180.0f;
    f32 EyeAlwaysLitRatio = 0.72f;
    bool SeeThroughEnabled = true;
    f32 SeeThroughOpacity = 0.55f;
    f32 SeeThroughMaxDepthM = 0.18f;
    f32 SeeThroughHorizontalAngleDeg = 70.0f;
    f32 SeeThroughVerticalAngleDeg = 45.0f;

    f32 SpecularStrength = 0.85f;
    f32 MatCapStrength = 0.65f;
    f32 MatCapShadowScale = 0.55f;
    f32 FabricSheenStrength = 0.35f;
    f32 FabricRimDarkeningStrength = 0.25f;

    f32 ScreenAoStrength = 0.5f;
    f32 LocalLightValuePreserveBlend = 0.80f;

    bool OutlineEnabled = true;
    f32 OutlineWidthPixels = 1.6f;
    f32 OutlineMaxWidthM = 0.004f;
    f32 OutlineFadeStartM = 14.0f;
    f32 OutlineFadeLengthM = 24.0f;
    f32 OutlineDepthBiasNdc = 0.0006f;
    f32 OutlineFlattenViewZBlend = 0.60f;
    core::Vec3 OutlineDarkTint{0.28f, 0.22f, 0.26f};
};

struct RenderToonSettings {
    ToonShadingParams Shading{};
    std::array<RenderToonRampRow, ToonRampRowCount> RampRows{};
    f32 OutlineReferenceHeightPixels = 1080.0f;
};

struct RenderLocalLightSettings {
    u32 MaxShadowedLights = 8;
    u32 ShadowAtlasResolution = 2048;
};

struct RenderDecalSettings {
    u32 MaxDecals = 256;
};

enum class SpotBeamMethod : u8 {
    Raymarch = 0,
    Analytic = 1,
};

struct RenderVolumetricSettings {
    bool Enabled = false;
    f32 DensityPerM = 0.0f;
    f32 HeightDensityPerM = 0.0f;
    f64 BaseHeightM = 0.0;
    f32 HeightFalloffPerM = 0.5f;
    core::Vec3 Albedo{1.0f, 1.0f, 1.0f};
    f32 Anisotropy = 0.3f;
    f32 SunScatterScale = 1.0f;
    f32 LocalLightScatterScale = 1.0f;
    core::Vec3 AmbientRadianceNits{0.0f, 0.0f, 0.0f};
    f32 MaxDistanceM = 64.0f;
    u32 FroxelTileSizePixels = 8;
    u32 FroxelSlices = 64;
    f32 TemporalBlend = 0.85f;
    bool SpotBeamsEnabled = false;
    u32 BeamMaxLights = 8;
    u32 BeamSteps = 24;
    SpotBeamMethod BeamMethod = SpotBeamMethod::Analytic;
};

}  // namespace plana::render
