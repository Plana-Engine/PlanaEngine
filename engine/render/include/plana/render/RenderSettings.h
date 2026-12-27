#pragma once

#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "../../../shaders/RenderModes.slang"
#include "plana/core/Math.h"
#include "plana/core/Types.h"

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

// What the colors of the sky and the sunlight are multiplied by, for a painted look. 1 leaves them as in nature.
struct RenderSkyColorFactors {
    core::Vec3 ZenithFactor{1.0f};
    core::Vec3 HorizonFactor{1.0f};
    core::Vec3 TowardSunFactor{1.0f};
    core::Vec3 SunlightFactor{1.0f};

    [[nodiscard]] bool operator==(const RenderSkyColorFactors&) const = default;
};

struct RenderWind {
    core::Vec2 VelocityMps{0.0f, 0.0f};  // along x and z
    f32 Gustiness = 0.0f;  // how much gusts add to the speed and take from it, as a share of it
    f32 TimeSec = 0.0f;
};

struct RenderSkyAtmosphereSettings {
    f32 HazeScale = 1.0f;
    f32 GroundHeightM = 0.0f;
    RenderSkyColorFactors Colors{};

    [[nodiscard]] bool operator==(const RenderSkyAtmosphereSettings&) const = default;
};

struct RenderEnvironmentSettings {
    // Draws the sky from the air and the sun in place of the colors or the texture below.
    std::optional<RenderSkyAtmosphereSettings> SkyAtmosphere;
    core::Vec3 SkyZenithColor{0.10f, 0.27f, 0.68f};
    core::Vec3 SkyHorizonColor{0.58f, 0.74f, 0.94f};
    core::Vec3 GroundColor{0.14f, 0.13f, 0.12f};
    std::string SkyTexturePath;
    f32 SkyYawRadians = 0.0f;
    core::Vec3 SunColor{1.0f, 0.96f, 0.90f};
    f32 SunIntensity = 0.0f;
    f32 SkyIntensity = 1.0f;
    // The share of the sky that clouds hide, and the share of the light that comes through them.
    f32 CloudCover = 0.0f;
    f32 CloudTransmittance = 1.0f;
    // The colour that light takes inside the clouds; its brightness does not count.
    core::Vec3 CloudColor{1.0f, 1.0f, 1.0f};
    f32 ShadowMaxDistanceM = 85.0f;
    f32 ShadowNormalBiasM = 0.025f;
    u32 ShadowCascadeCount = 4;
    f32 ShadowCascadeSplitBlend = 0.65f;
    u32 ShadowMapResolution = 2048;
    f32 ContactShadowLengthM = 0.0f;

    [[nodiscard]] bool operator==(const RenderEnvironmentSettings&) const = default;

    // How far the sky has closed to an even grey. A computed sky draws its clouds one by one until they close.
    [[nodiscard]] f32 GetClosedCloudShare() const noexcept {
        return SkyAtmosphere ? glm::smoothstep(0.75f, 1.0f, CloudCover) : CloudCover;
    }

    [[nodiscard]] f32 GetSunIntensityBelowClouds() const noexcept {
        return SunIntensity * (1.0f - GetClosedCloudShare());
    }
    // The share of a clear day's light that is left on level ground.
    [[nodiscard]] f32 GetDaylightBelowClouds() const noexcept {
        return glm::mix(1.0f, CloudTransmittance, GetClosedCloudShare());
    }
};

// The weather below the clouds.
struct RenderWeatherSettings {
    f32 RainMmPerHour = 0.0f;
    f32 SnowMmPerHour = 0.0f;
    // How far the drops, the flakes and the air have moved, wrapped to the period of the world pattern.
    core::Vec3 RainTravelM{0.0f, 0.0f, 0.0f};
    core::Vec3 SnowTravelM{0.0f, 0.0f, 0.0f};
    core::Vec3 AirTravelM{0.0f, 0.0f, 0.0f};
    // The clouds', over a longer period. Not in RenderEnvironmentSettings: drifting clouds are no new light to wait
    // for.
    core::Vec3 CloudTravelM{0.0f, 0.0f, 0.0f};
    core::Vec3 RainVelocityMps{0.0f, -8.0f, 0.0f};
    core::Vec3 SnowVelocityMps{0.0f, -1.2f, 0.0f};
    core::Vec3 WindVelocityMps{0.0f, 0.0f, 0.0f};
    f32 FogDensityPerM = 0.0f;
    f32 DustDensityPerM = 0.0f;
    f32 GroundWetness = 0.0f;
    f32 PuddleFill = 0.0f;
    f32 SnowCover = 0.0f;
    // The light of a flash of lightning on the ground, exposed like SunIntensity; 0 when there is none.
    f32 LightningIlluminance = 0.0f;
    // Level, toward the lightning.
    core::Vec3 LightningDirection = core::Axis::Forward;
    f32 LightningDistanceM = 1000.0f;
    u32 LightningSeed = 0;

    [[nodiscard]] f32 GetAirDensityPerM() const noexcept {
        return FogDensityPerM + DustDensityPerM;
    }
    // Whether anything of it differs between open ground and a roofed place.
    [[nodiscard]] bool StopsAtRoofs() const noexcept {
        return RainMmPerHour > 0.0f || SnowMmPerHour > 0.0f || GetAirDensityPerM() > 0.0f || GroundWetness > 0.0f ||
            SnowCover > 0.0f;
    }
};

struct RenderDepthOfFieldSettings {
    bool Enabled = false;
    f32 FocusDistanceM = 2.0f;
    f32 ApertureFStop = 2.0f;
    f32 SensorHeightMm = 24.0f;
    f32 MaxCocRadiusPixels = 14.0f;
    f32 ReferenceHeightPixels = 1080.0f;

    [[nodiscard]] bool operator==(const RenderDepthOfFieldSettings&) const = default;
};

struct RenderMotionBlurSettings {
    bool Enabled = false;
    f32 ShutterFraction = 0.5f;
    f32 MaxRadiusPixels = 24.0f;
    u32 SampleCount = 12;
    f32 ReferenceHeightPixels = 1080.0f;

    [[nodiscard]] bool operator==(const RenderMotionBlurSettings&) const = default;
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

    [[nodiscard]] bool operator==(const RenderBloomSettings&) const = default;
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

    [[nodiscard]] bool operator==(const RenderColorGradingSettings&) const = default;
};

struct RenderAmbientOcclusionSettings {
    bool Enabled = false;
    f32 RadiusM = 0.75f;
    f32 FalloffRangeFraction = 0.6f;
    f32 PowerExponent = 1.6f;
    u32 SliceCount = 4;
    u32 StepsPerSlice = 4;

    [[nodiscard]] bool operator==(const RenderAmbientOcclusionSettings&) const = default;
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

    [[nodiscard]] bool operator==(const RenderScreenReflectionSettings&) const = default;
};

struct RenderGiSettings {
    bool Enabled = true;
    u32 ProbesPerFrame = 2048;
    f32 HistoryWeight = 0.98f;

    [[nodiscard]] bool operator==(const RenderGiSettings&) const = default;
};

struct RenderScreenEffectSettings {
    f32 VignetteStrength = 0.0f;
    f32 VignetteStartFraction = 0.4f;
    f32 FilmGrainStrength = 0.0f;

    [[nodiscard]] bool operator==(const RenderScreenEffectSettings&) const = default;
};

struct RenderAdvancedSettings {
    f32 SunShadowFilterScale = 1.0f;
    f32 LocalShadowFilterScale = 1.0f;

    u32 ContactShadowSteps = 24;
    f32 ContactShadowThicknessM = 0.02f;
    f32 ContactShadowThicknessPerM = 0.008f;

    f32 TaaCurrentWeight = 0.10f;
    f32 TaaMotionCurrentWeight = 0.25f;
    f32 TaaHistoryClampScale = 1.25f;
    f32 TaaMotionSharpenStrength = 0.35f;

    u32 ScreenReflectionRefineSteps = 5;
    f32 ScreenReflectionEdgeFadeFraction = 0.08f;
    f32 ScreenReflectionThicknessPerM = 0.02f;

    f32 MotionBlurDepthExtentM = 0.15f;

    f32 ExposureMinMeteredRatio = 0.04f;
    f32 ExposureMaxMeteredRatio = 16.0f;
    f32 ExposureMeteredLowFraction = 0.1f;
    f32 ExposureMeteredHighFraction = 0.9f;
    f32 ExposureCompensatedFraction = 0.5f;
    f32 LocalExposureHighlightContrastScale = 0.8f;
    f32 LocalExposureShadowContrastScale = 0.6f;
    f32 LocalExposureSurroundingsFraction = 0.2f;

    f32 FogHistoryClampScale = 1.25f;
    u32 FogBeamShadowSegments = 8;
    u32 FogBeamShadowTaps = 4;

    u32 GiRaysPerProbe = 128;
    f32 GiFastHistoryWeight = 0.8f;
    f32 GiSurfaceBiasFraction = 0.3f;

    u32 SkyGradientCubeResolution = 128;
    u32 SkyPanoramaCubeResolution = 1024;
    u32 SkyLightSampleCount = 64;

    [[nodiscard]] bool operator==(const RenderAdvancedSettings&) const = default;
};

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

    [[nodiscard]] bool operator==(const RenderToneCurveSettings&) const = default;
};

struct RenderPostProcessSettings {
    ToneMapOperator ToneMapper = ToneMapOperator::Gt7;
    AntiAliasingMode AntiAliasing = AntiAliasingMode::Taa;
    f32 TaaReactiveCurrentWeight = 0.75f;
    bool AutoExposureEnabled = true;
    f32 CameraExposureEv100 = 0.0f;
    f32 ExposureCompensationEv = 0.0f;
    f32 AutoExposureMinCompensationEv = -2.737f;
    f32 AutoExposureMaxCompensationEv = 2.0f;
    f32 ExposureAdaptationPerSec = 3.0f;
    bool ForceInstantExposure = false;
    bool GpuCullingEnabled = true;
    bool OcclusionCullingEnabled = true;
    bool RayTracedShadows = true;
    u32 TextureMaxAnisotropy = 8;
    u32 ReflectionProbeResolution = 128;
    render::VisualizationMode VisualizationMode = render::VisualizationMode::Lit;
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

    [[nodiscard]] bool operator==(const RenderPostProcessSettings&) const = default;
};

// The colors of one part of a toon character, from the brightest to the darkest, and where the shades start.
struct RenderToonRampRow {
    core::Vec3 HighlightTint{1.0f, 1.0f, 1.0f};
    core::Vec3 BaseTint{1.0f, 1.0f, 1.0f};
    core::Vec3 FirstShadeTint{0.60f, 0.58f, 0.72f};
    core::Vec3 SecondShadeTint{0.40f, 0.38f, 0.55f};
    f32 FirstShadeAmountRatio = 0.50f;
    f32 FirstShadeSoftnessRatio = 0.045f;
    f32 SecondShadeAmountRatio = 0.18f;
    f32 SecondShadeSoftnessRatio = 0.10f;

    [[nodiscard]] bool operator==(const RenderToonRampRow&) const = default;
};

inline constexpr u32 ToonRampRowCount = 8;

struct ToonLightParams {
    f32 DirectScale = 1.0f;
    f32 AmbientScale = 1.0f;
    // Most light a toon surface takes, as a share of the light the tone mapper shows as display white.
    f32 MaxRatio = 1.0f;
    // How far ambient light on the face and hair is evened out: toward light from above, and toward the camera.
    f32 IblFlattenBlend = 0.75f;
    f32 MinShadowRatio = 0.0f;
    // Share of the shade colors that the side away from the light may show at most.
    f32 FarSideShadowRatio = 0.35f;
    f32 IndirectCameraPullBlend = 0.35f;
    f32 IndirectHeadSphericalBlend = 1.0f;
    f32 IndirectMaxSaturation = 0.45f;
    f32 IndirectSkinSaturation = 0.6f;
    f32 IndirectMinValueRatio = 0.6f;
    f32 IndirectMaxValueRatio = 1.25f;
    f32 ShadeSkyColorBlend = 0.0f;
    f32 SkinWarmingRatio = 0.0f;
    f32 ScreenAoStrength = 0.5f;
    f32 LocalValuePreserveBlend = 0.80f;
};

struct ToonSkinGlowParams {
    core::Vec3 Tint{1.0f, 0.42f, 0.30f};
    f32 Strength = 0.22f;
};

struct ToonRimParams {
    bool Enabled = true;
    core::Vec3 Color{1.0f, 0.97f, 0.92f};
    f32 Strength = 0.55f;
    f32 WidthPixels = 3.5f;
    f32 DepthThresholdM = 0.06f;
    f32 ShadowSideScale = 0.35f;
    f32 LightFacingBlend = 1.0f;
    f32 FresnelExponent = 2.0f;
    f32 DarkStrength = 0.12f;
    f32 BlackSurfaceScale = 1.0f;
};

struct ToonFaceParams {
    f32 SdfSoftnessRatio = 0.04f;
    f32 SphericalNormalBlend = 0.80f;
    f32 CenterHeightM = 0.085f;
    f32 RadiusM = 0.13f;
    f32 NoseLineStrength = 0.45f;
};

struct ToonBangsShadowParams {
    bool Enabled = true;
    f32 OffsetPixels = 7.0f;
    f32 Strength = 0.55f;
    f32 MaxDepthM = 0.12f;
};

struct ToonHairShineParams {
    f32 Strength = 0.20f;
    f32 Exponent = 220.0f;
    f32 ShiftRatio = 0.12f;
    f32 SphericalBlend = 0.65f;
    f32 SecondaryStrength = 0.06f;
    f32 SecondaryExponent = 40.0f;
    f32 SecondaryShiftRatio = -0.18f;
    f32 ViewLockBlend = 0.30f;
    f32 StrandSplit = 0.0f;
    f32 FineStrandStrength = 0.0f;
    f32 ShadeSphericalBlend = 0.0f;
};

struct ToonEyesParams {
    f32 ParallaxDepthUv = 0.012f;
    f32 HighlightStrength = 1.4f;
    f32 HighlightExponent = 180.0f;
    f32 AlwaysLitRatio = 0.72f;
    f32 LayersBlend = 0.0f;
};

struct ToonEyesThroughHairParams {
    bool Enabled = true;
    f32 BrowOpacity = 0.45f;  // Eyelashes and the eye line have the brow role too.
    f32 EyeOpacity = 0.20f;
    f32 MaxDepthM = 0.18f;
    f32 HorizontalAngleDeg = 70.0f;
    f32 VerticalAngleDeg = 45.0f;
};

struct ToonShineParams {
    f32 SpecularStrength = 0.85f;
    f32 MatCapStrength = 0.65f;
    f32 MatCapShadowScale = 0.55f;
    f32 FabricSheenStrength = 0.35f;
    f32 FabricRimDarkeningStrength = 0.25f;
    f32 FabricFiberRatio = 0.0f;
    f32 FabricRoughnessLookBlend = 0.0f;
};

struct ToonOutlineParams {
    bool Enabled = true;
    f32 WidthPixels = 1.6f;
    f32 MaxWidthM = 0.004f;
    f32 FadeStartM = 14.0f;
    f32 FadeLengthM = 24.0f;
    f32 DepthBiasNdc = 0.0006f;
    f32 FlattenViewZBlend = 0.60f;
    core::Vec3 Tint{0.28f, 0.22f, 0.26f};
};

// What the toon look sets besides the shadow colors, one group per part of the character.
struct ToonShadingParams {
    ToonLightParams Light{};
    ToonSkinGlowParams SkinGlow{};
    ToonRimParams Rim{};
    ToonFaceParams Face{};
    ToonBangsShadowParams BangsShadow{};
    ToonHairShineParams HairShine{};
    ToonEyesParams Eyes{};
    ToonEyesThroughHairParams EyesThroughHair{};
    ToonShineParams Shine{};
    ToonOutlineParams Outline{};
};

struct RenderToonSettings {
    ToonShadingParams Shading{};
    std::array<RenderToonRampRow, ToonRampRowCount> RampRows{};
    f32 OutlineReferenceHeightPixels = 1080.0f;
};

struct RenderLocalLightSettings {
    u32 MaxShadowedLights = 8;
    u32 ShadowAtlasResolution = 4096;
};

struct RenderDecalSettings {
    u32 MaxDecals = 256;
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
    u32 FroxelSlices = 48;
    f32 TemporalBlend = 0.85f;
    bool SpotBeamsEnabled = false;
    u32 BeamMaxLights = 8;
    u32 BeamSteps = 24;
    SpotBeamMethod BeamMethod = SpotBeamMethod::Analytic;
};

}  // namespace plana::render
