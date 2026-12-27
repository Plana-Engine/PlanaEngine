#include "plana/render_extract/RenderLookTuning.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <charconv>
#include <cmath>
#include <format>
#include <optional>
#include <ranges>

#include "plana/asset/AssetFormat.h"
#include "plana/core/AsciiText.h"
#include "plana/core/Json.h"
#include "plana/platform/FileSystem.h"
#include "plana/world/Components.h"

namespace plana::render_extract {

namespace {

// The first Count numbers of Text, separated by spaces or tabs.
template <usize Count>
[[nodiscard]] std::optional<std::array<f32, Count>> ParseNumbers(std::string_view Text) {
    std::array<f32, Count> Numbers{};
    for (f32& Number : Numbers) {
        Text = core::TrimAscii(Text);
        const std::string_view Word = Text.substr(0, Text.find_first_of(" \t"));
        const auto [ParsedEnd, Error] = std::from_chars(Word.data(), Word.data() + Word.size(), Number);
        if (Error != std::errc{} || ParsedEnd != Word.data() + Word.size() || !std::isfinite(Number)) {
            return std::nullopt;
        }
        Text.remove_prefix(Word.size());
    }
    return Numbers;
}

[[nodiscard]] core::Result<core::Vec3> ParseCubeRow(std::string_view Text, std::string_view What) {
    const std::optional<std::array<f32, 3>> Numbers = ParseNumbers<3>(Text);
    if (!Numbers) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(".cube LUT {} needs three numbers: '{}'", What, Text)
        );
    }
    return core::Vec3{(*Numbers)[0], (*Numbers)[1], (*Numbers)[2]};
}

struct CubeLut {
    u32 Size = 0;
    // Red runs fastest, then green, then blue.
    std::vector<core::Vec3> Colors;
};

[[nodiscard]] core::Result<void> ReadCubeSize(std::string_view Text, CubeLut& Out) {
    const std::optional<std::array<f32, 1>> Parsed = ParseNumbers<1>(Text);
    const f32 Size = Parsed ? Parsed->front() : 0.0f;
    if (Size < 2.0f || Size > 64.0f || Size != std::floor(Size)) {
        return core::Fail(core::ErrorCode::InvalidData, "LUT_3D_SIZE must be an integer within [2, 64]");
    }
    Out.Size = static_cast<u32>(Size);
    return {};
}

[[nodiscard]] core::Result<void> ReadCubeLine(std::string_view Line, CubeLut& Out) {
    const bool IsKeyword = std::isalpha(static_cast<u8>(Line.front())) != 0;
    if (!IsKeyword) {
        const core::Result<core::Vec3> Color = ParseCubeRow(Line, "data row");
        if (!Color) {
            return core::Fail(Color.error());
        }
        Out.Colors.push_back(*Color);
        return {};
    }
    const std::string_view Keyword = Line.substr(0, Line.find_first_of(" \t"));
    const std::string_view Value = Line.substr(Keyword.size());
    if (Keyword == "LUT_1D_SIZE") {
        return core::Fail(core::ErrorCode::InvalidData, "1D .cube LUTs are not supported (LUT_3D_SIZE required)");
    }
    if (Keyword == "LUT_3D_SIZE") {
        return ReadCubeSize(Value, Out);
    }
    if (Keyword == "DOMAIN_MIN" || Keyword == "DOMAIN_MAX") {
        const core::Result<core::Vec3> Bound = ParseCubeRow(Value, Keyword);
        if (!Bound) {
            return core::Fail(Bound.error());
        }
        if (*Bound != (Keyword == "DOMAIN_MIN" ? core::Vec3{0.0f, 0.0f, 0.0f} : core::Vec3{1.0f, 1.0f, 1.0f})) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                "the .cube LUT must take colors from 0 to 1 (DOMAIN_MIN 0 0 0, DOMAIN_MAX 1 1 1)"
            );
        }
    }
    return {};
}

[[nodiscard]] core::Result<CubeLut> ParseCubeLut(std::string_view CubeText) {
    CubeLut Lut;
    for (const auto TextLine : std::views::split(CubeText, '\n')) {
        const std::string_view Line = core::TrimAscii(std::string_view(TextLine.begin(), TextLine.end()));
        if (Line.empty() || Line.front() == '#') {
            continue;
        }
        if (core::Result<void> Read = ReadCubeLine(Line, Lut); !Read) {
            return core::Fail(std::move(Read).error());
        }
    }
    if (Lut.Size == 0u) {
        return core::Fail(core::ErrorCode::InvalidData, "missing LUT_3D_SIZE");
    }
    const usize Expected = static_cast<usize>(Lut.Size) * Lut.Size * Lut.Size;
    if (Lut.Colors.size() != Expected) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format(".cube LUT has {} rows, expected {}", Lut.Colors.size(), Expected)
        );
    }
    return Lut;
}

void RegisterAdvancedExposure(core::TypeBuilder<RenderTuningParams>& Builder) {
    using Self = RenderTuningParams;
    Builder
        .Field(
            "Advanced.ExposureMinMeteredRatio",
            &Self::Advanced,
            &render::RenderAdvancedSettings::ExposureMinMeteredRatio
        )
        .Describe(
            "Darkest average scene luminance auto exposure reacts to, where 1 is diffuse white (higher = dark scenes "
            "stay darker)"
        )
        .Range(0.0005, 1.0)
        .Field(
            "Advanced.ExposureMaxMeteredRatio",
            &Self::Advanced,
            &render::RenderAdvancedSettings::ExposureMaxMeteredRatio
        )
        .Describe(
            "Brightest average scene luminance auto exposure reacts to, where 1 is diffuse white (lower = bright "
            "scenes stay brighter)"
        )
        .Range(1.0, 64.0)
        .Field(
            "Advanced.ExposureMeteredLowFraction",
            &Self::Advanced,
            &render::RenderAdvancedSettings::ExposureMeteredLowFraction
        )
        .Describe("Share of the darkest pixels auto exposure ignores when it averages the picture")
        .Range(0.0, 1.0)
        .Field(
            "Advanced.ExposureMeteredHighFraction",
            &Self::Advanced,
            &render::RenderAdvancedSettings::ExposureMeteredHighFraction
        )
        .Describe("Share of the pixels, from the darkest up, auto exposure averages; the brighter rest is ignored")
        .Range(0.0, 1.0)
        .Field(
            "Advanced.ExposureCompensatedFraction",
            &Self::Advanced,
            &render::RenderAdvancedSettings::ExposureCompensatedFraction
        )
        .Describe(
            "Share of the EV difference from middle grey auto exposure makes up (0 = the camera's EV100 alone, 1 = "
            "every picture averages middle grey)"
        )
        .Range(0.0, 1.0)
        .Field(
            "Advanced.LocalExposureHighlightContrastScale",
            &Self::Advanced,
            &render::RenderAdvancedSettings::LocalExposureHighlightContrastScale
        )
        .Describe(
            "Contrast kept between areas brighter than middle grey and middle grey, with auto exposure on "
            "(1 = unchanged, lower = bright areas come down)"
        )
        .Range(0.0, 1.0)
        .Field(
            "Advanced.LocalExposureShadowContrastScale",
            &Self::Advanced,
            &render::RenderAdvancedSettings::LocalExposureShadowContrastScale
        )
        .Describe(
            "Contrast kept between areas darker than middle grey and middle grey, with auto exposure on "
            "(1 = unchanged, lower = shade comes up)"
        )
        .Range(0.0, 1.0)
        .Field(
            "Advanced.LocalExposureSurroundingsFraction",
            &Self::Advanced,
            &render::RenderAdvancedSettings::LocalExposureSurroundingsFraction
        )
        .Describe(
            "How much an area's brightness counts its surroundings instead of only pixels of like brightness (higher = "
            "softer steps, more halo at edges)"
        )
        .Range(0.0, 1.0);
}

void RegisterAdvanced(core::TypeBuilder<RenderTuningParams>& Builder) {
    using Self = RenderTuningParams;
    Builder
        .Field("Advanced.SunShadowFilterScale", &Self::Advanced, &render::RenderAdvancedSettings::SunShadowFilterScale)
        .Describe(
            "Softness of sun shadow edges where they come from the shadow map (1 = smooth over 5x5 texels, higher = "
            "softer with visible texel steps, and the shadow starts a little further from its caster)"
        )
        .Range(1.0, 3.0)
        .Field(
            "Advanced.LocalShadowFilterScale",
            &Self::Advanced,
            &render::RenderAdvancedSettings::LocalShadowFilterScale
        )
        .Describe("Softness of local light shadow edges: spacing of the 3x3 shadow atlas taps in texels")
        .Range(0.5, 2.0)
        .Field("Advanced.ContactShadowSteps", &Self::Advanced, &render::RenderAdvancedSettings::ContactShadowSteps)
        .Describe("Samples along a sun contact shadow ray (more = fewer gaps under thin objects)")
        .Range(4.0, 64.0)
        .Field(
            "Advanced.ContactShadowThicknessM",
            &Self::Advanced,
            &render::RenderAdvancedSettings::ContactShadowThicknessM
        )
        .Describe("How thick a contact shadow ray assumes every surface to be, in meters")
        .Range(0.001, 0.5)
        .Field(
            "Advanced.ContactShadowThicknessPerM",
            &Self::Advanced,
            &render::RenderAdvancedSettings::ContactShadowThicknessPerM
        )
        .Describe("Contact shadow thickness added per meter of view distance, in meters")
        .Range(0.0, 0.1)
        .Field("Advanced.TaaCurrentWeight", &Self::Advanced, &render::RenderAdvancedSettings::TaaCurrentWeight)
        .Describe("Share of the current frame in the Taa result on a still image (lower = smoother, more ghosting)")
        .Range(0.05, 0.5)
        .Field(
            "Advanced.TaaMotionCurrentWeight",
            &Self::Advanced,
            &render::RenderAdvancedSettings::TaaMotionCurrentWeight
        )
        .Describe("Taa current-frame share added where the image moves fast (higher = less smearing, more aliasing)")
        .Range(0.0, 0.45)
        .Field("Advanced.TaaHistoryClampScale", &Self::Advanced, &render::RenderAdvancedSettings::TaaHistoryClampScale)
        .Describe(
            "How far Taa history may differ from the current neighborhood, in standard deviations (lower = less "
            "ghosting, more flicker)"
        )
        .Range(0.25, 4.0)
        .Field(
            "Advanced.TaaMotionSharpenStrength",
            &Self::Advanced,
            &render::RenderAdvancedSettings::TaaMotionSharpenStrength
        )
        .Describe(
            "Sharpening that gives back the detail Taa loses where the image moves (0 = off, a still is not touched)"
        )
        .Range(0.0, 1.0)
        .Field(
            "Advanced.ScreenReflectionRefineSteps",
            &Self::Advanced,
            &render::RenderAdvancedSettings::ScreenReflectionRefineSteps
        )
        .Describe("Bisection steps that sharpen a screen-space reflection hit")
        .Range(0.0, 16.0)
        .Field(
            "Advanced.ScreenReflectionEdgeFadeFraction",
            &Self::Advanced,
            &render::RenderAdvancedSettings::ScreenReflectionEdgeFadeFraction
        )
        .Describe("Width of the fade of screen-space reflections at the screen border, as a fraction of the screen")
        .Range(0.005, 0.5)
        .Field(
            "Advanced.ScreenReflectionThicknessPerM",
            &Self::Advanced,
            &render::RenderAdvancedSettings::ScreenReflectionThicknessPerM
        )
        .Describe("Screen-space reflection thickness added per meter of view distance, in meters")
        .Range(0.0, 0.2)
        .Field(
            "Advanced.MotionBlurDepthExtentM",
            &Self::Advanced,
            &render::RenderAdvancedSettings::MotionBlurDepthExtentM
        )
        .Describe("Depth difference in meters over which motion blur treats one surface as behind another")
        .Range(0.01, 2.0)
        .Field("Advanced.FogHistoryClampScale", &Self::Advanced, &render::RenderAdvancedSettings::FogHistoryClampScale)
        .Describe(
            "How far fog history may differ from its neighborhood, in standard deviations (lower = less trailing, more "
            "noise)"
        )
        .Range(0.25, 4.0)
        .Field(
            "Advanced.FogBeamShadowSegments",
            &Self::Advanced,
            &render::RenderAdvancedSettings::FogBeamShadowSegments
        )
        .Describe("Shadowed pieces along the view ray through an analytic spot beam (more = sharper shadow shafts)")
        .Range(1.0, 32.0)
        .Field("Advanced.FogBeamShadowTaps", &Self::Advanced, &render::RenderAdvancedSettings::FogBeamShadowTaps)
        .Describe("Shadow tests in each piece of an analytic spot beam (more = less noise)")
        .Range(1.0, 16.0)
        .Field("Advanced.GiRaysPerProbe", &Self::Advanced, &render::RenderAdvancedSettings::GiRaysPerProbe)
        .Describe("Rays a GI probe traces per update, rounded to a multiple of 32 (more = steadier light)")
        .Range(32.0, 256.0)
        .Field("Advanced.GiFastHistoryWeight", &Self::Advanced, &render::RenderAdvancedSettings::GiFastHistoryWeight)
        .Describe(
            "Most of its old light a GI probe keeps where the light changed a lot (lower = follows switched lights "
            "faster)"
        )
        .Range(0.0, 0.99)
        .Field(
            "Advanced.GiSurfaceBiasFraction",
            &Self::Advanced,
            &render::RenderAdvancedSettings::GiSurfaceBiasFraction
        )
        .Describe(
            "Offset of the GI lookup from the surface, as a fraction of the probe spacing (higher = less "
            "self-shadowing, more light leaking)"
        )
        .Range(0.0, 1.0)
        .Field(
            "Advanced.SkyGradientCubeResolution",
            &Self::Advanced,
            &render::RenderAdvancedSettings::SkyGradientCubeResolution
        )
        .Describe(
            "Size in texels per cube face of the sky drawn from the three sky colors; reflections keep half of it"
        )
        .Range(64.0, 1024.0)
        .Field(
            "Advanced.SkyPanoramaCubeResolution",
            &Self::Advanced,
            &render::RenderAdvancedSettings::SkyPanoramaCubeResolution
        )
        .Describe("Size in texels per cube face of a sky panorama; mirror-like reflections keep a quarter of it")
        .Range(256.0, 2048.0)
        .Field("Advanced.SkyLightSampleCount", &Self::Advanced, &render::RenderAdvancedSettings::SkyLightSampleCount)
        .Describe(
            "Samples per texel when the sky and the reflection probes are blurred into rough reflections; a change "
            "bakes them again"
        )
        .Range(16.0, 256.0);
}

void RegisterToneCurve(core::TypeBuilder<RenderTuningParams>& Builder) {
    using Self = RenderTuningParams;
    Builder
        .Field(
            "ToneCurve.NeutralCompressionStartRatio",
            &Self::ToneCurve,
            &render::RenderToneCurveSettings::NeutralCompressionStartRatio
        )
        .Describe("Neutral: brightness where highlight compression starts")
        .Range(0.0, 0.95)
        .Field(
            "ToneCurve.NeutralDesaturationStrength",
            &Self::ToneCurve,
            &render::RenderToneCurveSettings::NeutralDesaturationStrength
        )
        .Describe("Neutral: how fast compressed highlights turn white")
        .Range(0.0, 1.0)
        .Field("ToneCurve.AgxPunchyExponent", &Self::ToneCurve, &render::RenderToneCurveSettings::AgxPunchyExponent)
        .Describe("AgxPunchy: contrast power")
        .Range(0.5, 3.0)
        .Field("ToneCurve.AgxPunchySaturation", &Self::ToneCurve, &render::RenderToneCurveSettings::AgxPunchySaturation)
        .Describe("AgxPunchy: saturation")
        .Range(0.0, 3.0)
        .Field("ToneCurve.GtContrast", &Self::ToneCurve, &render::RenderToneCurveSettings::GtContrast)
        .Describe("Gt: slope of the linear section")
        .Range(0.5, 2.0)
        .Field("ToneCurve.GtLinearStartRatio", &Self::ToneCurve, &render::RenderToneCurveSettings::GtLinearStartRatio)
        .Describe("Gt: where the linear section starts (below it the toe)")
        .Range(0.01, 0.9)
        .Field(
            "ToneCurve.GtLinearLengthFraction",
            &Self::ToneCurve,
            &render::RenderToneCurveSettings::GtLinearLengthFraction
        )
        .Describe("Gt: length of the linear section (above it the shoulder)")
        .Range(0.0, 0.9)
        .Field("ToneCurve.GtToeExponent", &Self::ToneCurve, &render::RenderToneCurveSettings::GtToeExponent)
        .Describe("Gt: toe power (higher = deeper blacks)")
        .Range(1.0, 3.0)
        .Field("ToneCurve.GtPedestalFraction", &Self::ToneCurve, &render::RenderToneCurveSettings::GtPedestalFraction)
        .Describe("Gt: brightness added to black")
        .Range(0.0, 0.2)
        .Field("ToneCurve.Gt7PaperWhiteNits", &Self::ToneCurve, &render::RenderToneCurveSettings::Gt7PaperWhiteNits)
        .Describe("Gt7: brightest output in nits (higher = later highlight compression)")
        .Range(100.0, 1000.0)
        .Field("ToneCurve.Gt7ShoulderAlpha", &Self::ToneCurve, &render::RenderToneCurveSettings::Gt7ShoulderAlpha)
        .Describe("Gt7: shoulder softness")
        .Range(0.0, 0.9)
        .Field("ToneCurve.Gt7ToeEndRatio", &Self::ToneCurve, &render::RenderToneCurveSettings::Gt7ToeEndRatio)
        .Describe("Gt7: where the toe ends")
        .Range(0.05, 2.0)
        .Field(
            "ToneCurve.Gt7LinearSectionFraction",
            &Self::ToneCurve,
            &render::RenderToneCurveSettings::Gt7LinearSectionFraction
        )
        .Describe("Gt7: where the shoulder starts, as a fraction of the peak")
        .Range(0.05, 0.95)
        .Field("ToneCurve.Gt7ToeStrength", &Self::ToneCurve, &render::RenderToneCurveSettings::Gt7ToeStrength)
        .Describe("Gt7: toe power (higher = deeper blacks)")
        .Range(1.0, 3.0)
        .Field("ToneCurve.Gt7ChromaBlend", &Self::ToneCurve, &render::RenderToneCurveSettings::Gt7ChromaBlend)
        .Describe("Gt7: share of the hue-keeping result (0 = per channel, 1 = hue kept)")
        .Range(0.0, 1.0)
        .Field(
            "ToneCurve.Gt7ChromaFadeStartRatio",
            &Self::ToneCurve,
            &render::RenderToneCurveSettings::Gt7ChromaFadeStartRatio
        )
        .Describe("Gt7: brightness relative to the peak where colors start to fade to white")
        .Range(0.0, 2.0)
        .Field(
            "ToneCurve.Gt7ChromaFadeEndRatio",
            &Self::ToneCurve,
            &render::RenderToneCurveSettings::Gt7ChromaFadeEndRatio
        )
        .Describe("Gt7: brightness relative to the peak where colors are fully white")
        .Range(0.05, 4.0);
}

[[nodiscard]] core::TypeDescriptor BuildWithAdvancedFields(core::TypeBuilder<RenderTuningParams>& Builder) {
    RegisterAdvancedExposure(Builder);
    RegisterAdvanced(Builder);
    RegisterToneCurve(Builder);
    return Builder.Build();
}

}  // namespace

const core::TypeDescriptor& RenderTuningParams::DescribeType() {
    using Self = RenderTuningParams;
    static const core::TypeDescriptor Descriptor = BuildWithAdvancedFields(
        core::TypeBuilder<Self>(
            "Engine-wide render settings: tone mapping, anti-aliasing, auto exposure, culling, mesh LOD, local shadow "
            "budget, screen-space reflections, realtime probe GI and the viewport debug view."
        )
            .Field("ToneMapper", &Self::ToneMapper)
            .Describe("HDR tone mapping operator (Aces, Agx, AgxPunchy, Neutral, Gt, Gt7, TonyMcMapface)")
            .Field("AntiAliasing", &Self::AntiAliasing)
            .Describe("Post-process anti-aliasing mode (None, Fxaa, Taa)")
            .Field("TaaReactiveCurrentWeight", &Self::TaaReactiveCurrentWeight)
            .Describe(
                "How far Taa moves toward the current frame where particles cover a pixel (higher = less ghosting, "
                "more flicker)"
            )
            .Range(0.0, 1.0)
            .Advanced()
            .Field("AutoExposureEnabled", &Self::AutoExposureEnabled)
            .Describe("Enable GPU luminance histogram auto-exposure")
            .Field("ExposureAdaptationPerSec", &Self::ExposureAdaptationPerSec)
            .Describe("Temporal auto-exposure adaptation rate")
            .AtLeast(0.1)
            .Field("GpuCullingEnabled", &Self::GpuCullingEnabled)
            .Describe("Enable GPU compute frustum culling before indirect draw")
            .Advanced()
            .Field("OcclusionCullingEnabled", &Self::OcclusionCullingEnabled)
            .Describe(
                "Skip main view objects hidden behind nearer geometry (two-phase depth pyramid test; needs GPU culling "
                "and adds a depth prepass)"
            )
            .Advanced()
            .Field("RayTracedShadows", &Self::RayTracedShadows)
            .Describe(
                "Trace the sun's shadows so that their edges widen with the distance to what casts them (needs Taa and "
                "a GPU with ray tracing; otherwise, and on Toon surfaces, the cascaded shadow map is used)"
            )
            .Field("SunShadowMapResolution", &Self::SunShadowMapResolution)
            .Describe("Sun cascaded shadow map size in texels per cascade (512..8192)")
            .Range(512.0, 8192.0)
            .Field("SunShadowCascadeSplitBlend", &Self::SunShadowCascadeSplitBlend)
            .Describe(
                "Where the sun shadow cascades split the view distance: 0 = evenly, 1 = logarithmically (sharper near "
                "the camera, coarser far away)"
            )
            .Range(0.0, 1.0)
            .Advanced()
            .Field("LocalShadowMaxLights", &Self::LocalShadowMaxLights)
            .Describe("Most CastShadows spot or point lights that get shadow atlas tiles per frame (0..8)")
            .Range(0.0, 8.0)
            .Field("LocalShadowAtlasResolution", &Self::LocalShadowAtlasResolution)
            .Describe("Square local light shadow atlas size in texels (512..8192)")
            .Range(512.0, 8192.0)
            .Advanced()
            .Field(
                "ScreenReflection.Quality",
                &Self::ScreenReflection,
                &render::RenderScreenReflectionSettings::Quality
            )
            .Describe(
                "Screen-space reflections of Lit PBR surfaces: Off, Low (half resolution, 16 steps), Medium (half "
                "resolution, 32 steps), High (full resolution, 48 steps). Runs only with AntiAliasing Taa; where a "
                "ray misses, reflection probes and the sky IBL stay"
            )
            .Field("MaxDecals", &Self::MaxDecals)
            .Describe("Decals drawn per frame, the nearest to the camera first (0..4096)")
            .Range(0.0, 4096.0)
            .Advanced()
            .Field("MeshLodDistanceScale", &Self::MeshLodDistanceScale)
            .Describe(
                "A mesh is simplified while it strays less than a pixel divided by this (> 1 keeps finer LODs further "
                "out)"
            )
            .Range(0.1, 10.0)
            .Field("ForceMeshLod", &Self::ForceMeshLod)
            .Describe("Force mesh LOD level [0..3], or -1 for automatic distance selection")
            .Advanced()
            .Field("TextureMaxAnisotropy", &Self::TextureMaxAnisotropy)
            .Describe("Most samples along a material texture seen at a grazing angle (1 = trilinear only)")
            .Range(1.0, 16.0)
            .Field("ReflectionProbeResolution", &Self::ReflectionProbeResolution)
            .Describe(
                "Reflection probe capture size in texels per cube face; mirror-like reflections keep half of it. A "
                "change captures every probe again"
            )
            .Range(32.0, 1024.0)
            .Field(
                "ScreenReflection.MaxRoughness",
                &Self::ScreenReflection,
                &render::RenderScreenReflectionSettings::MaxRoughness
            )
            .Describe(
                "Surfaces rougher than this keep only probe / IBL reflections (the last quarter fades out). High "
                "quality on a GPU that traces rays has no limit: rough surfaces trace at one pixel in four"
            )
            .Range(0.0, 1.0)
            .Field(
                "ScreenReflection.MaxDistanceM",
                &Self::ScreenReflection,
                &render::RenderScreenReflectionSettings::MaxDistanceM
            )
            .Describe("Longest screen-space reflection ray in meters")
            .Range(0.5, 500.0)
            .Field(
                "ScreenReflection.ThicknessM",
                &Self::ScreenReflection,
                &render::RenderScreenReflectionSettings::ThicknessM
            )
            .Describe("Assumed thickness of surfaces a reflection ray passes behind, in meters at 1 m view depth")
            .Range(0.01, 2.0)
            .Field("Gi.Enabled", &Self::Gi, &render::RenderGiSettings::Enabled)
            .Describe(
                "Realtime probe GI inside GiVolume boxes (needs GPU ray tracing; off = sky IBL and reflection probes "
                "only)"
            )
            .Field("Gi.ProbesPerFrame", &Self::Gi, &render::RenderGiSettings::ProbesPerFrame)
            .Describe("GI probes re-traced per frame over every volume; more probes than this update less often")
            .Range(64.0, 16384.0)
            .Field("Gi.HistoryWeight", &Self::Gi, &render::RenderGiSettings::HistoryWeight)
            .Describe("Share of its old light a GI probe keeps per update (higher = steadier, slower to follow lights)")
            .Range(0.0, 0.99)
            .Field("VisualizationMode", &Self::VisualizationMode)
            .ViewOption()
            .Describe(
                "What the viewport shows. Lit: final image. CsmCascades: lit, tinted per sun shadow cascade. "
                "LightingOnly: lighting on gray surfaces without normal maps; DetailLighting: the same with normal "
                "maps. "
                "Raw data modes (no exposure, bloom, depth of field, fog or color grading): Unlit (base color + "
                "emissive); BaseColor; WorldNormal; OrmMaterial (r=AO, g=roughness, b=metallic); Roughness; Metallic; "
                "ShadingModel (gray Lit PBR, orange Toon, cyan Unlit); ScreenOcclusion (r=AO, g=contact shadow); "
                "ToonRamp (Toon ramp coordinate after face SDF and shadows, black = not Toon); ToonShadow (black = "
                "cast shadow, red = bangs shadow); ToonFaceSdf (gray = face SDF light, blue = spherical fallback "
                "without an SDF texture); ToonTones (which toon color covers what: yellow highlight, orange base, blue "
                "first shade, dark purple second shade); PartRole (peach Face, coral Skin, purple Hair, cyan Eye, "
                "yellow Brow, green "
                "Cloth, blue Metal, gray None, near-black not Toon); Wireframe (triangle edges over dark surfaces); "
                "MeshLod (white LOD0, green LOD1, yellow LOD2, red LOD3); SceneDepth (view distance, log scale: "
                "white near, black at 1 km); MotionVectors (screen motion since last frame, hue = direction); "
                "LightComplexity (local lights in the pixel's cluster: black 0, blue 1, green 2-3, yellow 4-7, red "
                "8+); ScreenReflections (screen-space reflection color times its confidence, black = probes / IBL "
                "only)"
            )
    );
    return Descriptor;
}

void RenderTuningParams::ApplyTo(render::RenderPostProcessSettings& Settings) const {
    Settings.ToneMapper = ToneMapper;
    Settings.AntiAliasing = AntiAliasing;
    Settings.TaaReactiveCurrentWeight = TaaReactiveCurrentWeight;
    Settings.AutoExposureEnabled = AutoExposureEnabled;
    Settings.ExposureAdaptationPerSec = ExposureAdaptationPerSec;
    Settings.GpuCullingEnabled = GpuCullingEnabled;
    Settings.OcclusionCullingEnabled = OcclusionCullingEnabled;
    Settings.RayTracedShadows = RayTracedShadows;
    Settings.TextureMaxAnisotropy = static_cast<u32>(std::clamp(TextureMaxAnisotropy, 1, 16));
    Settings.ReflectionProbeResolution = static_cast<u32>(std::clamp(ReflectionProbeResolution, 32, 1024));
    Settings.ScreenReflections = ScreenReflection;
    Settings.Gi = Gi;
    Settings.Advanced = Advanced;
    Settings.ToneCurve = ToneCurve;
    Settings.VisualizationMode = VisualizationMode;
}

namespace {

// The four colors of one part of the character, from the brightest to the darkest, then where the shades start.
void RegisterToonPart(
    core::TypeBuilder<ToonComponent>& Builder,
    std::string_view Part,
    render::RenderToonRampRow ToonComponent::* Colors
) {
    using Row = render::RenderToonRampRow;
    const auto Name = [&](std::string_view Field) {
        return std::format("{}.{}", Part, Field);
    };
    Builder.Field(Name("HighlightTint"), Colors, &Row::HighlightTint)
        .Describe("Color of the shine, multiplied with the shine of the light. White leaves it as it is.")
        .LinearColor()
        .Field(Name("BaseTint"), Colors, &Row::BaseTint)
        .Describe("Color of the lit side, multiplied with the surface's own color. White leaves it as it is.")
        .LinearColor()
        .Field(Name("FirstShadeTint"), Colors, &Row::FirstShadeTint)
        .Describe("Color of the shade next to the light, multiplied with the surface's own color.")
        .LinearColor()
        .Field(Name("SecondShadeTint"), Colors, &Row::SecondShadeTint)
        .Describe("Color of the darkest shade, farthest from the light, multiplied with the surface's own color.")
        .LinearColor()
        .Field(Name("FirstShadeAmountRatio"), Colors, &Row::FirstShadeAmountRatio)
        .Describe("How much of the surface is in shade. 0.5 puts the edge halfway round from the light.")
        .Range(0.0, 1.0)
        .Advanced()
        .Field(Name("FirstShadeSoftnessRatio"), Colors, &Row::FirstShadeSoftnessRatio)
        .Describe("How soft the edge of the shade is. Near 0 cuts it sharp, as in cel animation.")
        .Range(0.0, 1.0)
        .SliderRange(0.0, 0.3)
        .Advanced()
        .Field(Name("SecondShadeAmountRatio"), Colors, &Row::SecondShadeAmountRatio)
        .Describe("How much of the surface is in the darkest shade. 0 turns it off.")
        .Range(0.0, 1.0)
        .Advanced()
        .Field(Name("SecondShadeSoftnessRatio"), Colors, &Row::SecondShadeSoftnessRatio)
        .Describe("How soft the edge of the darkest shade is.")
        .Range(0.0, 1.0)
        .SliderRange(0.0, 0.3)
        .Advanced();
}

void RegisterToonOutline(core::TypeBuilder<ToonComponent>& Builder) {
    using Params = render::ToonOutlineParams;
    Builder.Field("Outline.Enabled", &ToonComponent::Outline, &Params::Enabled)
        .Describe("Draws a line around the character.")
        .Field("Outline.WidthPixels", &ToonComponent::Outline, &Params::WidthPixels)
        .Describe(
            "How thick the line is, in pixels of a 1080p picture. The line stops growing at Max "
            "Width, so raise both when a thicker line does not show."
        )
        .Range(0.0, 32.0)
        .SliderRange(0.0, 5.0)
        .Field("Outline.MaxWidthM", &ToonComponent::Outline, &Params::MaxWidthM)
        .Describe(
            "The thickest the line gets on the character itself, in meters. It keeps a far character "
            "from being drawn all in line."
        )
        .AtLeast(0.0)
        .SliderRange(0.0, 0.02)
        .Field("Outline.Tint", &ToonComponent::Outline, &Params::Tint)
        .Describe(
            "Color the line takes on. The line is a darker version of the surface it surrounds, "
            "multiplied by this."
        )
        .LinearColor()
        .Field("Outline.FadeStartM", &ToonComponent::Outline, &Params::FadeStartM)
        .Describe("Distance from the camera where the line starts to thin out.")
        .AtLeast(0.0)
        .SliderRange(0.0, 50.0)
        .Advanced()
        .Field("Outline.FadeLengthM", &ToonComponent::Outline, &Params::FadeLengthM)
        .Describe("Distance over which the line thins out to nothing.")
        .AtLeast(0.01)
        .SliderRange(0.01, 50.0)
        .Advanced()
        .Field("Outline.DepthBiasNdc", &ToonComponent::Outline, &Params::DepthBiasNdc)
        .Describe(
            "Pushes the line behind the surface, so that it does not show inside the face or the "
            "clothes."
        )
        .Range(0.0, 0.05)
        .SliderRange(0.0, 0.005)
        .Advanced()
        .Field("Outline.FlattenViewZBlend", &ToonComponent::Outline, &Params::FlattenViewZBlend)
        .Describe(
            "How much the line only grows sideways on the screen: 0 grows toward the camera too, 1 "
            "not at all."
        )
        .Range(0.0, 1.0)
        .Advanced();
}

void RegisterToonRim(core::TypeBuilder<ToonComponent>& Builder) {
    using Params = render::ToonRimParams;
    Builder.Field("Rim.Enabled", &ToonComponent::Rim, &Params::Enabled)
        .Describe("Draws a bright edge along the character.")
        .Field("Rim.Strength", &ToonComponent::Rim, &Params::Strength)
        .Describe("How bright the edge is.")
        .AtLeast(0.0)
        .SliderRange(0.0, 3.0)
        .Field("Rim.WidthPixels", &ToonComponent::Rim, &Params::WidthPixels)
        .Describe("How wide the edge is, in pixels of a 1080p picture.")
        .Range(0.0, 64.0)
        .SliderRange(0.0, 12.0)
        .Field("Rim.Color", &ToonComponent::Rim, &Params::Color)
        .Describe("Color of the edge.")
        .LinearColor()
        .Field("Rim.ShadowSideScale", &ToonComponent::Rim, &Params::ShadowSideScale)
        .Describe("How much of the edge is left on the side away from the light.")
        .Range(0.0, 1.0)
        .Advanced()
        .Field("Rim.LightFacingBlend", &ToonComponent::Rim, &Params::LightFacingBlend)
        .Describe("How much the edge keeps to the side the light comes from.")
        .Range(0.0, 1.0)
        .Advanced()
        .Field("Rim.BlackSurfaceScale", &ToonComponent::Rim, &Params::BlackSurfaceScale)
        .Describe("How much of the edge black surfaces show. Lower it when black clothes look gray at the edge.")
        .Range(0.0, 1.0)
        .Advanced()
        .Field("Rim.DarkStrength", &ToonComponent::Rim, &Params::DarkStrength)
        .Describe("Darkens the edge where the light does not reach it.")
        .Range(0.0, 1.0)
        .Advanced()
        .Field("Rim.FresnelExponent", &ToonComponent::Rim, &Params::FresnelExponent)
        .Describe("Higher keeps the edge closer to the outline.")
        .Range(0.25, 16.0)
        .Advanced()
        .Field("Rim.DepthThresholdM", &ToonComponent::Rim, &Params::DepthThresholdM)
        .Describe("How far behind the character the background must be for the edge to show.")
        .AtLeast(0.001)
        .SliderRange(0.001, 0.5)
        .Advanced();
}

void RegisterToonLight(core::TypeBuilder<ToonComponent>& Builder) {
    using Params = render::ToonLightParams;
    Builder.Field("Light.DirectScale", &ToonComponent::Light, &Params::DirectScale)
        .Describe("Brightness of the sun and moon on characters.")
        .AtLeast(0.0)
        .SliderRange(0.0, 2.0)
        .Field("Light.AmbientScale", &ToonComponent::Light, &Params::AmbientScale)
        .Describe("Brightness of the sky and the surroundings on characters. Raise it to lift dark shadows.")
        .AtLeast(0.0)
        .SliderRange(0.0, 2.0)
        .Field("Light.ShadeSkyColorBlend", &ToonComponent::Light, &Params::ShadeSkyColorBlend)
        .Describe(
            "How much the shade takes the color of the sky instead of the sun's, so that it follows the time of day."
        )
        .Range(0.0, 1.0)
        .Field("Light.SkinWarmingRatio", &ToonComponent::Light, &Params::SkinWarmingRatio)
        .Describe("How much skin keeps its warm color under blue light such as moonlight.")
        .Range(0.0, 1.0)
        .Advanced()
        .Field("Light.MaxRatio", &ToonComponent::Light, &Params::MaxRatio)
        .Describe(
            "Most light a character takes, as a share of what shows as white. Lower it when faces "
            "wash out."
        )
        .AtLeast(0.001)
        .SliderRange(0.1, 2.0)
        .Advanced()
        .Field("Light.MinShadowRatio", &ToonComponent::Light, &Params::MinShadowRatio)
        .Describe("Least light a shadow keeps.")
        .AtLeast(0.0)
        .SliderRange(0.0, 1.0)
        .Advanced()
        .Field("Light.FarSideShadowRatio", &ToonComponent::Light, &Params::FarSideShadowRatio)
        .Describe("How bright the side away from the light may get, as a share of the shade colors.")
        .Range(0.0, 1.0)
        .Advanced()
        .Field("Light.ScreenAoStrength", &ToonComponent::Light, &Params::ScreenAoStrength)
        .Describe("How dark creases and corners get.")
        .Range(0.0, 1.0)
        .Advanced()
        .Field("Light.LocalValuePreserveBlend", &ToonComponent::Light, &Params::LocalValuePreserveBlend)
        .Describe("How much overlapping lamps leave a character only as bright as the brightest of them.")
        .Range(0.0, 1.0)
        .Advanced()
        .Field("Light.IblFlattenBlend", &ToonComponent::Light, &Params::IblFlattenBlend)
        .Describe("How evenly the surroundings light a character from every side.")
        .Range(0.0, 1.0)
        .Advanced()
        .Field("Light.IndirectCameraPullBlend", &ToonComponent::Light, &Params::IndirectCameraPullBlend)
        .Describe("How much the light of the surroundings comes from the camera's side.")
        .Range(0.0, 1.0)
        .Advanced()
        .Field("Light.IndirectHeadSphericalBlend", &ToonComponent::Light, &Params::IndirectHeadSphericalBlend)
        .Describe("How much the surroundings light the head as if it were a ball.")
        .Range(0.0, 1.0)
        .Advanced()
        .Field("Light.IndirectMaxSaturation", &ToonComponent::Light, &Params::IndirectMaxSaturation)
        .Describe("Most color the surroundings may give clothes and hair.")
        .Range(0.0, 1.0)
        .Advanced()
        .Field("Light.IndirectSkinSaturation", &ToonComponent::Light, &Params::IndirectSkinSaturation)
        .Describe("Most color the surroundings may give skin.")
        .Range(0.0, 1.0)
        .Advanced()
        .Field("Light.IndirectMinValueRatio", &ToonComponent::Light, &Params::IndirectMinValueRatio)
        .Describe("Least brightness the surroundings give, as a share of their average.")
        .Range(0.0, 1.0)
        .Advanced()
        .Field("Light.IndirectMaxValueRatio", &ToonComponent::Light, &Params::IndirectMaxValueRatio)
        .Describe("Most brightness the surroundings give, as a share of their average.")
        .AtLeast(1.0)
        .SliderRange(1.0, 4.0)
        .Advanced();
}

void RegisterToonHairShine(core::TypeBuilder<ToonComponent>& Builder) {
    using Params = render::ToonHairShineParams;
    Builder.Field("HairShine.Strength", &ToonComponent::HairShine, &Params::Strength)
        .Describe("Brightness of the shine band on the hair.")
        .AtLeast(0.0)
        .SliderRange(0.0, 1.0)
        .Field("HairShine.Exponent", &ToonComponent::HairShine, &Params::Exponent)
        .Describe("Higher makes the shine band thinner and sharper.")
        .AtLeast(1.0)
        .SliderRange(1.0, 500.0)
        .Field("HairShine.ShiftRatio", &ToonComponent::HairShine, &Params::ShiftRatio)
        .Describe("Moves the shine band along the hair.")
        .SliderRange(-0.5, 0.5)
        .Field("HairShine.StrandSplit", &ToonComponent::HairShine, &Params::StrandSplit)
        .Describe("How far the shine band splits into pointed teeth along the strands.")
        .Range(0.0, 1.0)
        .Field("HairShine.FineStrandStrength", &ToonComponent::HairShine, &Params::FineStrandStrength)
        .Describe("How strongly fine strands show in the shine.")
        .Range(0.0, 1.0)
        .Field("HairShine.SecondaryStrength", &ToonComponent::HairShine, &Params::SecondaryStrength)
        .Describe("Brightness of the wide, soft second band in the hair's own color.")
        .AtLeast(0.0)
        .SliderRange(0.0, 1.0)
        .Advanced()
        .Field("HairShine.SecondaryExponent", &ToonComponent::HairShine, &Params::SecondaryExponent)
        .Describe("Higher makes the second band thinner.")
        .AtLeast(1.0)
        .SliderRange(1.0, 200.0)
        .Advanced()
        .Field("HairShine.SecondaryShiftRatio", &ToonComponent::HairShine, &Params::SecondaryShiftRatio)
        .Describe("Moves the second band along the hair.")
        .SliderRange(-0.5, 0.5)
        .Advanced()
        .Field("HairShine.SphericalBlend", &ToonComponent::HairShine, &Params::SphericalBlend)
        .Describe("How much the shine follows a ball around the head instead of each lock.")
        .Range(0.0, 1.0)
        .Advanced()
        .Field("HairShine.ShadeSphericalBlend", &ToonComponent::HairShine, &Params::ShadeSphericalBlend)
        .Describe("How much the shade on the hair follows a ball around the head instead of each lock.")
        .Range(0.0, 1.0)
        .Advanced()
        .Field("HairShine.ViewLockBlend", &ToonComponent::HairShine, &Params::ViewLockBlend)
        .Describe("How much the shine stays in place when the camera moves.")
        .Range(0.0, 1.0)
        .Advanced();
}

void RegisterToonShine(core::TypeBuilder<ToonComponent>& Builder) {
    using Params = render::ToonShineParams;
    Builder.Field("Shine.SpecularStrength", &ToonComponent::Shine, &Params::SpecularStrength)
        .Describe("Brightness of highlights on skin, cloth and metal.")
        .AtLeast(0.0)
        .SliderRange(0.0, 2.0)
        .Field("Shine.MatCapStrength", &ToonComponent::Shine, &Params::MatCapStrength)
        .Describe("How strongly metal shows its painted reflection.")
        .Range(0.0, 1.0)
        .Field("Shine.FabricSheenStrength", &ToonComponent::Shine, &Params::FabricSheenStrength)
        .Describe("Soft glow on the edges of cloth whose material turns Fabric Sheen on.")
        .Range(0.0, 2.0)
        .Field("Shine.FabricRoughnessLookBlend", &ToonComponent::Shine, &Params::FabricRoughnessLookBlend)
        .Describe(
            "How far cloth takes its feel from its roughness: rough wool gets a soft shade, smooth leather reflects."
        )
        .Range(0.0, 1.0)
        .Field("Shine.FabricFiberRatio", &ToonComponent::Shine, &Params::FabricFiberRatio)
        .Describe("Light that cloth fibers return whatever their color, so that black cloth keeps its form.")
        .Range(0.0, 1.0)
        .Advanced()
        .Field("Shine.MatCapShadowScale", &ToonComponent::Shine, &Params::MatCapShadowScale)
        .Describe("How much of the metal's reflection is left in shadow.")
        .Range(0.0, 1.0)
        .Advanced()
        .Field("Shine.FabricRimDarkeningStrength", &ToonComponent::Shine, &Params::FabricRimDarkeningStrength)
        .Describe("Darkens the edges of that cloth.")
        .Range(0.0, 1.0)
        .Advanced();
}

void RegisterToonEyes(core::TypeBuilder<ToonComponent>& Builder) {
    using Params = render::ToonEyesParams;
    Builder.Field("Eyes.HighlightStrength", &ToonComponent::Eyes, &Params::HighlightStrength)
        .Describe("Brightness of the light spot in the eyes.")
        .AtLeast(0.0)
        .SliderRange(0.0, 4.0)
        .Field("Eyes.AlwaysLitRatio", &ToonComponent::Eyes, &Params::AlwaysLitRatio)
        .Describe("How bright the eyes stay when the face is in shadow.")
        .Range(0.0, 1.0)
        .Field("Eyes.LayersBlend", &ToonComponent::Eyes, &Params::LayersBlend)
        .Describe(
            "How far the eyes are built up of layers as in Japanese animation: the shade of the lid, a deep pupil and "
            "light gathered in the iris."
        )
        .Range(0.0, 1.0)
        .Field("Eyes.HighlightExponent", &ToonComponent::Eyes, &Params::HighlightExponent)
        .Describe("Higher makes the light spot smaller.")
        .AtLeast(1.0)
        .SliderRange(1.0, 500.0)
        .Advanced()
        .Field("Eyes.ParallaxDepthUv", &ToonComponent::Eyes, &Params::ParallaxDepthUv)
        .Describe("How deep the iris seems to lie in the eye, for materials that turn Eye Parallax on.")
        .Range(-0.25, 0.25)
        .SliderRange(-0.05, 0.05)
        .Advanced();
}

void RegisterToonEyesThroughHair(core::TypeBuilder<ToonComponent>& Builder) {
    using Params = render::ToonEyesThroughHairParams;
    Builder.Field("EyesThroughHair.Enabled", &ToonComponent::EyesThroughHair, &Params::Enabled)
        .Describe("Shows the eyes and brows faintly through the hair in front of them.")
        .Field("EyesThroughHair.BrowOpacity", &ToonComponent::EyesThroughHair, &Params::BrowOpacity)
        .Describe("How clearly brows, eyelashes and the eye line show through.")
        .Range(0.0, 1.0)
        .Field("EyesThroughHair.EyeOpacity", &ToonComponent::EyesThroughHair, &Params::EyeOpacity)
        .Describe("How clearly the eyes show through.")
        .Range(0.0, 1.0)
        .Field("EyesThroughHair.MaxDepthM", &ToonComponent::EyesThroughHair, &Params::MaxDepthM)
        .Describe("Hair farther in front of the eyes than this hides them.")
        .Range(0.01, 2.0)
        .Advanced()
        .Field("EyesThroughHair.HorizontalAngleDeg", &ToonComponent::EyesThroughHair, &Params::HorizontalAngleDeg)
        .Describe("How far the face may turn sideways before the eyes stop showing through.")
        .Range(5.0, 90.0)
        .Advanced()
        .Field("EyesThroughHair.VerticalAngleDeg", &ToonComponent::EyesThroughHair, &Params::VerticalAngleDeg)
        .Describe("How far the face may tilt up or down before the eyes stop showing through.")
        .Range(5.0, 90.0)
        .Advanced();
}

void RegisterToonBangsShadow(core::TypeBuilder<ToonComponent>& Builder) {
    using Params = render::ToonBangsShadowParams;
    Builder.Field("BangsShadow.Enabled", &ToonComponent::BangsShadow, &Params::Enabled)
        .Describe("Draws the shadow the bangs cast on the face.")
        .Field("BangsShadow.Strength", &ToonComponent::BangsShadow, &Params::Strength)
        .Describe("How dark that shadow is.")
        .Range(0.0, 1.0)
        .Field("BangsShadow.OffsetPixels", &ToonComponent::BangsShadow, &Params::OffsetPixels)
        .Describe("How far the shadow reaches from the hair, in pixels of a 1080p picture.")
        .Range(0.0, 64.0)
        .SliderRange(0.0, 24.0)
        .Field("BangsShadow.MaxDepthM", &ToonComponent::BangsShadow, &Params::MaxDepthM)
        .Describe("Hair farther in front of the face than this casts no such shadow.")
        .AtLeast(0.001)
        .SliderRange(0.001, 0.5)
        .Advanced();
}

void RegisterToonFace(core::TypeBuilder<ToonComponent>& Builder) {
    using Params = render::ToonFaceParams;
    Builder.Field("Face.SdfSoftnessRatio", &ToonComponent::Face, &Params::SdfSoftnessRatio)
        .Describe("How soft the edge of the shadow on the face is, for faces with a shadow map (face_sdf).")
        .Range(0.0, 1.0)
        .SliderRange(0.0, 0.3)
        .Field("Face.NoseLineStrength", &ToonComponent::Face, &Params::NoseLineStrength)
        .Describe("How strong the drawn line of the nose is, for faces whose map holds one.")
        .Range(0.0, 1.0)
        .Field("Face.SphericalNormalBlend", &ToonComponent::Face, &Params::SphericalNormalBlend)
        .Describe("How much a face without a shadow map is shaded as a ball, which hides bumps.")
        .Range(0.0, 1.0)
        .Advanced()
        .Field("Face.CenterHeightM", &ToonComponent::Face, &Params::CenterHeightM)
        .Describe("Height of the middle of the face above the head bone.")
        .SliderRange(-0.2, 0.3)
        .Advanced()
        .Field("Face.RadiusM", &ToonComponent::Face, &Params::RadiusM)
        .Describe("Size of the face, from its middle to its edge.")
        .AtLeast(0.001)
        .SliderRange(0.05, 0.4)
        .Advanced();
}

void RegisterToonSkinGlow(core::TypeBuilder<ToonComponent>& Builder) {
    using Params = render::ToonSkinGlowParams;
    Builder.Field("SkinGlow.Strength", &ToonComponent::SkinGlow, &Params::Strength)
        .Describe("How much light seems to glow through the skin where a shadow begins.")
        .AtLeast(0.0)
        .SliderRange(0.0, 1.0)
        .Field("SkinGlow.Tint", &ToonComponent::SkinGlow, &Params::Tint)
        .Describe("Color of that glow.")
        .LinearColor();
}

}  // namespace

const core::TypeDescriptor& ToonComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor = []() {
        core::TypeBuilder<ToonComponent> Builder("How toon characters of the scene look, one group per part of them.");
        Builder.Requires<world::EnvironmentComponent>().MarkRootOnly();
        // The Editor lists the groups in this order.
        RegisterToonPart(Builder, "Skin", &ToonComponent::Skin);
        RegisterToonPart(Builder, "Hair", &ToonComponent::Hair);
        RegisterToonPart(Builder, "Cloth", &ToonComponent::Cloth);
        RegisterToonPart(Builder, "Metal", &ToonComponent::Metal);
        RegisterToonPart(Builder, "Other", &ToonComponent::Other);
        RegisterToonOutline(Builder);
        RegisterToonRim(Builder);
        RegisterToonLight(Builder);
        RegisterToonHairShine(Builder);
        RegisterToonShine(Builder);
        RegisterToonEyes(Builder);
        RegisterToonEyesThroughHair(Builder);
        RegisterToonBangsShadow(Builder);
        RegisterToonFace(Builder);
        RegisterToonSkinGlow(Builder);
        return Builder.Build();
    }();
    return Descriptor;
}

render::RenderToonSettings ToonComponent::ToRenderSettings() const {
    using Role = asset::MaterialPartRole;
    render::RenderToonSettings Out{};
    const auto SetRamp = [&Out](Role Part, const render::RenderToonRampRow& Ramp) {
        Out.RampRows.at(static_cast<usize>(Part)) = Ramp;
    };
    Out.RampRows.fill(Other);
    SetRamp(Role::Face, Skin);
    SetRamp(Role::Skin, Skin);
    SetRamp(Role::Hair, Hair);
    SetRamp(Role::Brow, Hair);
    SetRamp(Role::Cloth, Cloth);
    SetRamp(Role::Metal, Metal);
    Out.Shading = {
        .Light = Light,
        .SkinGlow = SkinGlow,
        .Rim = Rim,
        .Face = Face,
        .BangsShadow = BangsShadow,
        .HairShine = HairShine,
        .Eyes = Eyes,
        .EyesThroughHair = EyesThroughHair,
        .Shine = Shine,
        .Outline = Outline,
    };
    return Out;
}

const core::TypeDescriptor& PostProcessComponent::DescribeType() {
    using Self = PostProcessComponent;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<Self>(
            "Cinematic post-processing of the camera (auto-exposure range, Bokeh DoF, motion blur, Mip-chain "
            "Dual-Kawase bloom, color grading + 3D LUT, screen-space AO, vignette, film grain)."
        )
            .Requires<world::CameraComponent>()
            .Field("ExposureCompensationEv", &Self::ExposureCompensationEv)
            .Range(-8.0, 8.0)
            .Field("AutoExposureMinCompensationEv", &Self::AutoExposureMinCompensationEv)
            .Describe("Lowest auto-exposure adjustment in stops relative to the camera's EV100 (darkest)")
            .Range(-16.0, 0.0)
            .Advanced()
            .Field("AutoExposureMaxCompensationEv", &Self::AutoExposureMaxCompensationEv)
            .Describe(
                "Highest auto-exposure adjustment in stops relative to the camera's EV100, local exposure of dark "
                "areas included (brightest; near 0 keeps dark rooms dark)"
            )
            .Range(0.0, 16.0)
            .Advanced()
            .Field("DofMaxCocRadiusPixels", &Self::DofMaxCocRadiusPixels)
            .Range(1.0, 32.0)
            .Advanced()
            .Field("MotionBlur.Enabled", &Self::MotionBlur, &render::RenderMotionBlurSettings::Enabled)
            .Field("MotionBlur.ShutterFraction", &Self::MotionBlur, &render::RenderMotionBlurSettings::ShutterFraction)
            .Range(0.0, 1.0)
            .Field("MotionBlur.MaxRadiusPixels", &Self::MotionBlur, &render::RenderMotionBlurSettings::MaxRadiusPixels)
            .Range(1.0, 64.0)
            .Advanced()
            .Field("MotionBlur.SampleCount", &Self::MotionBlur, &render::RenderMotionBlurSettings::SampleCount)
            .Range(2.0, 32.0)
            .Advanced()
            .Field("Bloom.Enabled", &Self::Bloom, &render::RenderBloomSettings::Enabled)
            .Field("Bloom.ThresholdRatio", &Self::Bloom, &render::RenderBloomSettings::ThresholdRatio)
            .AtLeast(0.0)
            .SliderRange(0.0, 4.0)
            .Field("Bloom.SoftKneeRatio", &Self::Bloom, &render::RenderBloomSettings::SoftKneeRatio)
            .Range(0.0, 1.0)
            .Advanced()
            .Field("Bloom.IntensityScale", &Self::Bloom, &render::RenderBloomSettings::IntensityScale)
            .Range(0.0, 4.0)
            .Field("Bloom.ScatterFraction", &Self::Bloom, &render::RenderBloomSettings::ScatterFraction)
            .Range(0.0, 1.0)
            .Field("Bloom.MipCount", &Self::Bloom, &render::RenderBloomSettings::MipCount)
            .Range(1.0, 6.0)
            .Advanced()
            .Field("Bloom.DiffusionStrength", &Self::Bloom, &render::RenderBloomSettings::DiffusionStrength)
            .Range(0.0, 1.0)
            .Advanced()
            .Field(
                "Bloom.DiffusionScatterFraction",
                &Self::Bloom,
                &render::RenderBloomSettings::DiffusionScatterFraction
            )
            .Range(0.0, 1.0)
            .Advanced()
            .Field("ColorGrading.Enabled", &Self::ColorGrading, &render::RenderColorGradingSettings::Enabled)
            .Field("ColorGrading.ShadowTint", &Self::ColorGrading, &render::RenderColorGradingSettings::ShadowTint)
            .LinearColor()
            .Field("ColorGrading.MidtoneTint", &Self::ColorGrading, &render::RenderColorGradingSettings::MidtoneTint)
            .LinearColor()
            .Field(
                "ColorGrading.HighlightTint",
                &Self::ColorGrading,
                &render::RenderColorGradingSettings::HighlightTint
            )
            .LinearColor()
            .Field(
                "ColorGrading.ShadowMidPivot",
                &Self::ColorGrading,
                &render::RenderColorGradingSettings::ShadowMidPivot
            )
            .Range(0.001, 0.499)
            .Advanced()
            .Field(
                "ColorGrading.MidHighlightPivot",
                &Self::ColorGrading,
                &render::RenderColorGradingSettings::MidHighlightPivot
            )
            .Range(0.5, 0.999)
            .Advanced()
            .Field("ColorGrading.Saturation", &Self::ColorGrading, &render::RenderColorGradingSettings::Saturation)
            .Range(0.0, 4.0)
            .Field("ColorGrading.Contrast", &Self::ColorGrading, &render::RenderColorGradingSettings::Contrast)
            .Range(0.001, 4.0)
            .Field("LutPath", &Self::LutPath)
            .Field("ColorGrading.LutStrength", &Self::ColorGrading, &render::RenderColorGradingSettings::LutStrength)
            .Range(0.0, 1.0)
            .Field("Ao.Enabled", &Self::Ao, &render::RenderAmbientOcclusionSettings::Enabled)
            .Field("Ao.RadiusM", &Self::Ao, &render::RenderAmbientOcclusionSettings::RadiusM)
            .Range(0.001, 8.0)
            .SliderRange(0.001, 3.0)
            .Field("Ao.FalloffRangeFraction", &Self::Ao, &render::RenderAmbientOcclusionSettings::FalloffRangeFraction)
            .Range(0.001, 1.0)
            .Advanced()
            .Field("Ao.PowerExponent", &Self::Ao, &render::RenderAmbientOcclusionSettings::PowerExponent)
            .Range(0.5, 8.0)
            .Field("Ao.SliceCount", &Self::Ao, &render::RenderAmbientOcclusionSettings::SliceCount)
            .Range(1.0, 4.0)
            .Advanced()
            .Field("Ao.StepsPerSlice", &Self::Ao, &render::RenderAmbientOcclusionSettings::StepsPerSlice)
            .Range(1.0, 8.0)
            .Advanced()
            .Field(
                "ScreenEffects.VignetteStrength",
                &Self::ScreenEffects,
                &render::RenderScreenEffectSettings::VignetteStrength
            )
            .Range(0.0, 1.0)
            .Field(
                "ScreenEffects.VignetteStartFraction",
                &Self::ScreenEffects,
                &render::RenderScreenEffectSettings::VignetteStartFraction
            )
            .Range(0.0, 0.99)
            .Field(
                "ScreenEffects.FilmGrainStrength",
                &Self::ScreenEffects,
                &render::RenderScreenEffectSettings::FilmGrainStrength
            )
            .Range(0.0, 1.0)
            .Build();
    return Descriptor;
}

void PostProcessComponent::ApplyTo(render::RenderPostProcessSettings& Settings) const {
    Settings.ExposureCompensationEv = ExposureCompensationEv;
    Settings.AutoExposureMinCompensationEv = AutoExposureMinCompensationEv;
    Settings.AutoExposureMaxCompensationEv = AutoExposureMaxCompensationEv;
    Settings.DepthOfField.MaxCocRadiusPixels = DofMaxCocRadiusPixels;
    Settings.MotionBlur = MotionBlur;
    Settings.Bloom = Bloom;
    Settings.ColorGrading = ColorGrading;
    Settings.AmbientOcclusion = Ao;
    Settings.ScreenEffects = ScreenEffects;
}

const core::TypeDescriptor& FogComponent::DescribeType() {
    using Self = FogComponent;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<Self>(
            "Volumetric fog of the scene: froxel in-scatter (sun + clustered local lights), height fog, spot beams."
        )
            .Requires<world::EnvironmentComponent>()
            .MarkRootOnly()
            .Field("Fog.Enabled", &Self::Fog, &render::RenderVolumetricSettings::Enabled)
            .Field("Fog.DensityPerM", &Self::Fog, &render::RenderVolumetricSettings::DensityPerM)
            .Range(0.0, 10.0)
            .SliderRange(0.0, 0.2)
            .Field("Fog.HeightDensityPerM", &Self::Fog, &render::RenderVolumetricSettings::HeightDensityPerM)
            .Range(0.0, 10.0)
            .SliderRange(0.0, 0.2)
            .Field("Fog.BaseHeightM", &Self::Fog, &render::RenderVolumetricSettings::BaseHeightM)
            .SliderRange(-50.0, 50.0)
            .Field("Fog.HeightFalloffPerM", &Self::Fog, &render::RenderVolumetricSettings::HeightFalloffPerM)
            .Range(0.0, 100.0)
            .SliderRange(0.0, 2.0)
            .Field("Fog.Albedo", &Self::Fog, &render::RenderVolumetricSettings::Albedo)
            .LinearColor()
            .Field("Fog.Anisotropy", &Self::Fog, &render::RenderVolumetricSettings::Anisotropy)
            .Range(-0.95, 0.95)
            .Advanced()
            .Field("Fog.SunScatterScale", &Self::Fog, &render::RenderVolumetricSettings::SunScatterScale)
            .Range(0.0, 100.0)
            .SliderRange(0.0, 10.0)
            .Field("Fog.LocalLightScatterScale", &Self::Fog, &render::RenderVolumetricSettings::LocalLightScatterScale)
            .Range(0.0, 100.0)
            .SliderRange(0.0, 10.0)
            .Advanced()
            .Field("Fog.AmbientRadianceNits", &Self::Fog, &render::RenderVolumetricSettings::AmbientRadianceNits)
            .Advanced()
            .Field("Fog.MaxDistanceM", &Self::Fog, &render::RenderVolumetricSettings::MaxDistanceM)
            .Range(1.0, 2000.0)
            .SliderRange(1.0, 500.0)
            .Field("Fog.FroxelTileSizePixels", &Self::Fog, &render::RenderVolumetricSettings::FroxelTileSizePixels)
            .Range(4.0, 32.0)
            .Advanced()
            .Field("Fog.FroxelSlices", &Self::Fog, &render::RenderVolumetricSettings::FroxelSlices)
            .Range(8.0, 256.0)
            .Advanced()
            .Field("Fog.TemporalBlend", &Self::Fog, &render::RenderVolumetricSettings::TemporalBlend)
            .Range(0.0, 0.98)
            .Advanced()
            .Field("Fog.SpotBeamsEnabled", &Self::Fog, &render::RenderVolumetricSettings::SpotBeamsEnabled)
            .Field("Fog.BeamMaxLights", &Self::Fog, &render::RenderVolumetricSettings::BeamMaxLights)
            .Range(0.0, 64.0)
            .Advanced()
            .Field("Fog.BeamSteps", &Self::Fog, &render::RenderVolumetricSettings::BeamSteps)
            .Range(4.0, 128.0)
            .Advanced()
            .Field("Fog.BeamMethod", &Self::Fog, &render::RenderVolumetricSettings::BeamMethod)
            .Describe("How beams are drawn: Analytic (default) or Raymarch (quality reference)")
            .Advanced()
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SkyAtmosphereComponent::DescribeType() {
    using Self = SkyAtmosphereComponent;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<Self>(
            "Draws the sky from the air of an Earth-like planet and the direction of the sun, which also colors the "
            "sunlight. IlluminanceLux of the sun is then its light above the air (about 128000), and of the "
            "Environment only GroundColor is used."
        )
            .Requires<world::EnvironmentComponent>()
            .MarkRootOnly()
            .Field("HazeScale", &Self::HazeScale)
            .Range(0.0, 50.0)
            .SliderRange(0.0, 10.0)
            .Describe("How much dust and moisture the air holds: 1 = a clear day, 5 = hazy")
            .Field("GroundHeightM", &Self::GroundHeightM)
            .Range(0.0, 20000.0)
            .SliderRange(0.0, 4000.0)
            .Describe("Height of the world's y = 0 above the sea")
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& SkyColorsComponent::DescribeType() {
    using Self = SkyColorsComponent;
    using Factors = render::RenderSkyColorFactors;
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<Self>(
            "Gives the sky of SkyAtmosphere a painted look: its colors are multiplied by these factors, and 1 leaves "
            "them as in nature. HighSun holds from 30 degrees above the horizon, LowSun at 3 degrees and SetSun from "
            "6 degrees below it; between them the factors blend. The light on the ground and on the clouds follows."
        )
            .Requires<SkyAtmosphereComponent>()
            .MarkRootOnly()
            .Field("HighSun.ZenithFactor", &Self::HighSun, &Factors::ZenithFactor)
            .Range(0.0, 8.0)
            .Field("HighSun.HorizonFactor", &Self::HighSun, &Factors::HorizonFactor)
            .Range(0.0, 8.0)
            .Field("HighSun.TowardSunFactor", &Self::HighSun, &Factors::TowardSunFactor)
            .Range(0.0, 8.0)
            .Field("HighSun.SunlightFactor", &Self::HighSun, &Factors::SunlightFactor)
            .Range(0.0, 8.0)
            .Field("LowSun.ZenithFactor", &Self::LowSun, &Factors::ZenithFactor)
            .Range(0.0, 8.0)
            .Field("LowSun.HorizonFactor", &Self::LowSun, &Factors::HorizonFactor)
            .Range(0.0, 8.0)
            .Field("LowSun.TowardSunFactor", &Self::LowSun, &Factors::TowardSunFactor)
            .Range(0.0, 8.0)
            .Field("LowSun.SunlightFactor", &Self::LowSun, &Factors::SunlightFactor)
            .Range(0.0, 8.0)
            .Field("SetSun.ZenithFactor", &Self::SetSun, &Factors::ZenithFactor)
            .Range(0.0, 8.0)
            .Field("SetSun.HorizonFactor", &Self::SetSun, &Factors::HorizonFactor)
            .Range(0.0, 8.0)
            .Field("SetSun.TowardSunFactor", &Self::SetSun, &Factors::TowardSunFactor)
            .Range(0.0, 8.0)
            .Field("SetSun.SunlightFactor", &Self::SetSun, &Factors::SunlightFactor)
            .Range(0.0, 8.0)
            .Build();
    return Descriptor;
}

render::RenderSkyColorFactors SkyColorsComponent::AtSunHeight(core::Degrees Elevation) const noexcept {
    constexpr f32 HighDeg = 30.0f;
    constexpr f32 LowDeg = 3.0f;
    constexpr f32 SetDeg = -6.0f;
    const bool AboveLow = Elevation.Value > LowDeg;
    const render::RenderSkyColorFactors& From = AboveLow ? LowSun : SetSun;
    const render::RenderSkyColorFactors& To = AboveLow ? HighSun : LowSun;
    const f32 Share =
        AboveLow ? glm::smoothstep(LowDeg, HighDeg, Elevation.Value) : glm::smoothstep(SetDeg, LowDeg, Elevation.Value);
    return {
        .ZenithFactor = glm::mix(From.ZenithFactor, To.ZenithFactor, Share),
        .HorizonFactor = glm::mix(From.HorizonFactor, To.HorizonFactor, Share),
        .TowardSunFactor = glm::mix(From.TowardSunFactor, To.TowardSunFactor, Share),
        .SunlightFactor = glm::mix(From.SunlightFactor, To.SunlightFactor, Share),
    };
}

render::RenderVolumetricSettings FogComponent::ToRenderSettings() const {
    render::RenderVolumetricSettings Settings = Fog;
    Settings.Enabled = Fog.Enabled && (Fog.DensityPerM > 0.0f || Fog.HeightDensityPerM > 0.0f);
    return Settings;
}

core::Result<CubeLutStrip> ParseCubeLutToStrip(std::string_view CubeText) {
    const core::Result<CubeLut> Lut = ParseCubeLut(CubeText);
    if (!Lut) {
        return core::Fail(Lut.error());
    }
    // The blue slices stand side by side: each is Size x Size pixels, red to the right and green down.
    const usize Size = Lut->Size;
    CubeLutStrip Strip{.Size = Lut->Size};
    Strip.StripRgba8.reserve(Size * Size * Size * 4u);
    for (usize Green = 0; Green < Size; ++Green) {
        for (usize Blue = 0; Blue < Size; ++Blue) {
            for (usize Red = 0; Red < Size; ++Red) {
                const core::Vec3& Color = Lut->Colors[((Blue * Size) + Green) * Size + Red];
                for (const f32 Channel : {Color.x, Color.y, Color.z, 1.0f}) {
                    Strip.StripRgba8.push_back(static_cast<u8>(std::lround(std::clamp(Channel, 0.0f, 1.0f) * 255.0f)));
                }
            }
        }
    }
    return Strip;
}

void RenderLookLutCache::Resolve(
    const platform::VirtualFileSystem& Vfs,
    const PostProcessComponent& Params,
    u64 HotReloadCount,
    render::RenderColorGradingSettings& OutGrading
) {
    if (!Params.ColorGrading.Enabled || !Params.LutPath.IsSet()) {
        OutGrading.LutSize = 0;
        OutGrading.LutStripRgba8.reset();
        return;
    }

    if (Params.LutPath != LoadedPath || HotReloadCount != LoadedHotReloadCount) {
        LoadedPath = Params.LutPath;
        LoadedHotReloadCount = HotReloadCount;
        LastError.clear();

        const core::Result<std::string> CubeText = Vfs.ReadText(LoadedPath.GetPath());
        if (!CubeText) {
            LastError = CubeText.error().WithContext("color grading LUT").Message;
        } else if (core::Result<CubeLutStrip> Parsed = ParseCubeLutToStrip(*CubeText); !Parsed) {
            LastError = std::move(Parsed).error().Message;
        } else if (Strip == nullptr || Parsed->Size != LutSize || *Strip != Parsed->StripRgba8) {
            Strip = std::make_shared<const std::vector<u8>>(std::move(Parsed->StripRgba8));
            LutSize = Parsed->Size;
            ++LutRevision;
        }
        if (!LastError.empty()) {
            Strip.reset();
            LutSize = 0;
        }
    }

    OutGrading.LutSize = LutSize;
    OutGrading.LutRevision = LutRevision;
    OutGrading.LutStripRgba8 = Strip;
}

core::Json RenderLookLutCache::Inspect() const {
    return core::Json{
        {"LutPath", LoadedPath.GetPath()},
        {"LutSize", LutSize},
        {"LutRevision", LutRevision},
        {"LastError", LastError},
    };
}

}  // namespace plana::render_extract
