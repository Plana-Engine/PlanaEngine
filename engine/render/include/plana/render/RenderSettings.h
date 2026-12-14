#pragma once

// Per-frame look settings the renderer reads from RenderScene (tone mapping, post-processing, toon shading,
// local light and volumetric fog settings). The runtime fills them each frame from the engine-wide render settings
// and budgets ("render", render_extract::RenderTuningParams), the scene's toon look (render_extract::ToonComponent),
// its fog (render_extract::FogComponent) and the camera's post-processing (render_extract::PostProcessComponent).
// Nothing else writes them.

#include <array>
#include <memory>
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

// What the viewport shows instead of the final lit image (DevTools View menu, agent render_capture). Each value is
// its GPU constant (interop::VisualizationMode*); append new modes.
enum class VisualizationMode : u32 {
    Lit = interop::VisualizationModeLit,
    WorldNormal = interop::VisualizationModeWorldNormal,
    OrmMaterial = interop::VisualizationModeOrmMaterial,
    CsmCascades = interop::VisualizationModeCsmCascades,
    // Screen-space occlusion: red = AO visibility, green = sun contact shadow visibility (black when both are off).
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
    // Screen-space reflections: the reflected color times its confidence (black = probes / sky IBL only).
    ScreenReflections = interop::VisualizationModeScreenReflections,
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
    f32 ShadowMaxDistanceM = 85.0f;
    f32 ShadowNormalBias = 0.025f;
    u32 ShadowCascadeCount = 4;
    // Per-cascade size in texels (render_extract::RenderTuningParams::SunShadowMapResolution).
    u32 ShadowMapResolution = 2048;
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

// Camera and object motion blur from the velocity buffer (McGuire et al. 2012 reconstruction filter), after TAA and
// depth of field.
struct RenderMotionBlurSettings {
    bool Enabled = false;
    // Fraction of the frame interval the shutter stays open (shutter angle / 360 degrees, 0.5 = 180 degrees).
    f32 ShutterFraction = 0.5f;
    // Longest blur radius, authored against ReferenceHeightPixels and scaled to the real viewport.
    f32 MaxBlurRadiusPixels = 24.0f;
    u32 SampleCount = 12;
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
    // Bloom diffusion: a second chain without a threshold that tone mapping lightens toward, for a soft glow
    // around every lit area. 0 turns it off; it runs only while bloom is enabled.
    f32 DiffusionStrength = 0.0f;
    f32 DiffusionScatterFraction = 0.8f;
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

// How much work screen-space reflections spend. Each level is a trace resolution and a ray step count
// (ScreenReflectionTraceShapeFor in RendererState.h).
enum class ScreenReflectionQuality : u8 {
    Off = 0,
    // Half resolution, 16 steps per ray.
    Low = 1,
    // Half resolution, 32 steps per ray.
    Medium = 2,
    // Full resolution, 48 steps per ray.
    High = 3,
};

// Screen-space reflections of Lit PBR surfaces (the "render" tuning). A ray
// from each pixel walks the prepass depth; where it hits, the reflected color comes from last frame's TAA output,
// elsewhere the reflection probes and the sky IBL stay. Needs TAA: it reads the TAA history and relies on TAA to
// average its per-frame noise, so without TAA no reflection pass runs. Toon and Unlit surfaces never take screen-space
// reflections.
struct RenderScreenReflectionSettings {
    ScreenReflectionQuality Quality = ScreenReflectionQuality::Off;
    // Surfaces rougher than this keep only probe / IBL reflections; the last quarter of the range fades out.
    f32 MaxRoughness = 0.5f;
    // Longest ray in meters.
    f32 MaxDistanceM = 30.0f;
    // Assumed thickness of what the depth buffer shows: a ray hits a surface only when it passes less than this
    // behind it (meters at 1 m view depth, grows with distance).
    f32 ThicknessM = 0.15f;
};

// Realtime probe GI (the "render" tuning) for the world::GiVolumeComponent boxes of the scene. Needs GPU ray queries
// (rhi::DeviceProperties::SupportsRayQuery); without them, or when off, the sky IBL and reflection probes light
// everything as before.
struct RenderGiSettings {
    bool Enabled = true;
    // Probes re-traced per frame over every volume (the rest keep last frame's light). When a scene has more probes,
    // each one is updated less often and light changes take longer to settle.
    u32 ProbesPerFrame = 2048;
};

// Screen effects drawn by the tone map pass on the display image, from the active camera's PostProcess component.
struct RenderScreenEffectSettings {
    // How much the frame's corners darken (0 = off, 1 = black corners).
    f32 VignetteStrength = 0.0f;
    // Distance from the center where the darkening starts (0 = center, 1 = the corners).
    f32 VignetteStartFraction = 0.4f;
    // Amplitude of the monochrome film grain in display values (0 = off); it changes every frame.
    f32 FilmGrainStrength = 0.0f;
};

struct RenderPostProcessSettings {
    ToneMapOperator ToneMapper = ToneMapOperator::Neutral;
    AntiAliasingMode AntiAliasing = AntiAliasingMode::Taa;
    bool AutoExposureEnabled = true;
    // Active camera EV100 the runtime already applied to every light value (reported by Inspect(), not used here).
    f32 CameraExposureEv100 = 0.0f;
    // Stops on top of the camera's EV100 pre-exposure (positive = brighter), from the active camera's PostProcess
    // component. Manual mode applies it directly; auto mode adds it to the metered target and clamps the result to
    // [Min, Max] stops.
    f32 ExposureCompensationEv = 0.0f;
    // Auto exposure range around the camera's EV100, from the active camera's PostProcess component.
    // log2(0.15): auto exposure never darkens below 0.15x the camera exposure.
    f32 AutoExposureMinCompensationEv = -2.737f;
    f32 AutoExposureMaxCompensationEv = 2.0f;
    f32 AdaptationSpeed = 3.0f;
    bool ForceInstantExposure = false;
    bool GpuCullingEnabled = true;
    // Two-phase depth pyramid occlusion culling of the main view (needs GPU culling; runs the depth prepass).
    bool OcclusionCullingEnabled = true;
    // A render::VisualizationMode value (interop::VisualizationMode*).
    u32 VisualizationMode = interop::VisualizationModeLit;
    RenderDepthOfFieldSettings DepthOfField{};
    RenderMotionBlurSettings MotionBlur{};
    RenderBloomSettings Bloom{};
    RenderColorGradingSettings ColorGrading{};
    RenderAmbientOcclusionSettings AmbientOcclusion{};
    RenderScreenReflectionSettings ScreenReflections{};
    RenderGiSettings Gi{};
    RenderScreenEffectSettings ScreenEffects{};
};

// One row of the multi-layer Toon ramp LUT atlas (indexed by asset::MaterialPartRole). The defaults are the
// "default" row of render_extract::ToonComponent (RampDefault), which holds this struct.
struct RenderToonRampRow {
    f32 ShadowThreshold = 0.50f;
    f32 ShadowSoftness = 0.045f;
    f32 DeepShadowThreshold = 0.18f;
    f32 DeepShadowSoftness = 0.10f;
    core::Vec3 ShadowTint{0.60f, 0.58f, 0.72f};
    core::Vec3 DeepShadowTint{0.40f, 0.38f, 0.55f};

    [[nodiscard]] bool operator==(const RenderToonRampRow&) const = default;
};

inline constexpr u32 ToonRampRowCount = 8;

// Character shading look values held by both the scene's render_extract::ToonComponent and the per-frame render
// settings (RenderToonSettings), so the defaults exist once.
struct ToonShadingParams {
    f32 DirectLightScale = 1.0f;
    // Sky fill added on top of the ramp. Other toon shaders keep it small (UTS / lilToon default 0) because the ramp
    // shadow tint already sets the shaded side; much higher values wash the shaded half of a sunny face up to the lit
    // half.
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
    // Outlines fade out from OutlineFadeStartM over the next OutlineFadeLengthM (a length, so the end never comes
    // before the start).
    f32 OutlineFadeStartM = 14.0f;
    f32 OutlineFadeLengthM = 24.0f;
    f32 OutlineDepthBias = 0.0006f;
    core::Vec3 OutlineDarkTint{0.28f, 0.22f, 0.26f};
};

// Scene-wide subculture (NPR / PBR hybrid) character shading look, from the scene's render_extract::ToonComponent. The
// renderer re-bakes its ramp atlas whenever RampRows differ from the ones it baked.
struct RenderToonSettings {
    ToonShadingParams Shading{};
    std::array<RenderToonRampRow, ToonRampRowCount> RampRows{};
    f32 OutlineReferenceHeightPixels = 1080.0f;
};

// Local light settings ("render" tuning).
struct RenderLocalLightSettings {
    // CastShadows spot and point lights that get shadow atlas tiles, by priority (0 = no local shadows). A point
    // light takes six tiles; at most interop::LocalShadowViewCount tiles fit in one frame.
    u32 MaxShadowedLights = 8;
    u32 ShadowAtlasResolution = 2048;
};

struct RenderDecalSettings {
    // Decals drawn per frame, the nearest to the camera first (DecalPlan.h).
    u32 MaxDecals = 256;
};

// How spot beams (spot lights with VolumetricScale > 0 picked for beams) are drawn. Analytic is the default;
// Raymarch is its quality reference.
enum class SpotBeamMethod : u8 {
    // Full-resolution ray march of each beam cone with the shadow atlas. Reference for Analytic.
    Raymarch = 0,
    // Closed-form in-scatter per pixel and beam in the fog apply pass; spots with a shadow atlas tile add one
    // dithered shadow tap per chord segment (performer shadow shafts).
    Analytic = 1,
};

// Volumetric fog and light scattering (render_extract::FogComponent on the scene's environment entity). Disabled = no
// volumetric passes run.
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
    // true: spot lights with VolumetricScale > 0 are drawn as beams (BeamMethod) instead of froxel in-scatter, up
    // to BeamMaxLights by priority; the rest stay in the froxels. BeamSteps is the Raymarch step count.
    bool SpotBeamsEnabled = false;
    u32 BeamMaxLights = 8;
    u32 BeamSteps = 24;
    SpotBeamMethod BeamMethod = SpotBeamMethod::Analytic;
};

}  // namespace plana::render
