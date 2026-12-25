#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"
#include "plana/render/RenderSettings.h"

namespace plana::platform {
class VirtualFileSystem;
}

namespace plana::render_extract {

struct RenderTuningParams {
    static constexpr std::string_view TuningName = "render";

    render::ToneMapOperator ToneMapper = render::ToneMapOperator::Gt7;
    render::AntiAliasingMode AntiAliasing = render::AntiAliasingMode::Taa;
    f32 TaaReactiveCurrentWeight = 0.75f;

    bool AutoExposureEnabled = true;
    f32 ExposureAdaptationPerSec = 3.0f;

    bool GpuCullingEnabled = true;
    bool OcclusionCullingEnabled = true;

    bool RayTracedShadows = true;
    i32 SunShadowMapResolution = 2048;
    f32 SunShadowCascadeSplitBlend = 0.65f;
    i32 LocalShadowMaxLights = 8;
    i32 LocalShadowAtlasResolution = 2048;
    i32 MaxDecals = 256;
    f32 MeshLodDistanceScale = 1.0f;
    i32 ForceMeshLod = -1;
    i32 TextureMaxAnisotropy = 8;
    i32 ReflectionProbeResolution = 128;

    render::RenderScreenReflectionSettings ScreenReflection{};
    render::RenderGiSettings Gi{};
    render::RenderAdvancedSettings Advanced{};
    render::RenderToneCurveSettings ToneCurve{};

    render::VisualizationMode VisualizationMode = render::VisualizationMode::Lit;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();

    void ApplyTo(render::RenderPostProcessSettings& Settings) const;
};

struct ToonComponent {
    render::RenderToonRampRow OtherShadow{};
    render::RenderToonRampRow SkinShadow{
        .AmountRatio = 0.50f,
        .SoftnessRatio = 0.035f,
        .DeepAmountRatio = 0.14f,
        .DeepSoftnessRatio = 0.10f,
        .Tint = {0.88f, 0.66f, 0.66f},
        .DeepTint = {0.70f, 0.50f, 0.56f},
    };
    render::RenderToonRampRow HairShadow{
        .AmountRatio = 0.48f,
        .SoftnessRatio = 0.06f,
        .DeepAmountRatio = 0.16f,
        .DeepSoftnessRatio = 0.12f,
        .Tint = {0.62f, 0.56f, 0.70f},
        .DeepTint = {0.42f, 0.38f, 0.54f},
    };
    render::RenderToonRampRow ClothShadow{
        .AmountRatio = 0.50f,
        .SoftnessRatio = 0.045f,
        .DeepAmountRatio = 0.18f,
        .DeepSoftnessRatio = 0.10f,
        .Tint = {0.60f, 0.58f, 0.72f},
        .DeepTint = {0.40f, 0.38f, 0.55f},
    };
    render::RenderToonRampRow MetalShadow{
        .AmountRatio = 0.48f,
        .SoftnessRatio = 0.025f,
        .DeepAmountRatio = 0.18f,
        .DeepSoftnessRatio = 0.06f,
        .Tint = {0.56f, 0.56f, 0.68f},
        .DeepTint = {0.36f, 0.36f, 0.50f},
    };

    render::ToonLightParams Light{};
    render::ToonSkinGlowParams SkinGlow{};
    render::ToonRimParams Rim{};
    render::ToonFaceParams Face{};
    render::ToonBangsShadowParams BangsShadow{};
    render::ToonHairShineParams HairShine{};
    render::ToonEyesParams Eyes{};
    render::ToonEyesThroughHairParams EyesThroughHair{};
    render::ToonShineParams Shine{};
    render::ToonOutlineParams Outline{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();

    [[nodiscard]] render::RenderToonSettings ToRenderSettings() const;
};

struct PostProcessComponent {
    f32 ExposureCompensationEv = 0.0f;
    f32 AutoExposureMinCompensationEv = -2.737f;
    f32 AutoExposureMaxCompensationEv = 2.0f;

    f32 DofMaxCocRadiusPixels = 14.0f;

    render::RenderMotionBlurSettings MotionBlur{};
    render::RenderBloomSettings Bloom{};
    render::RenderColorGradingSettings ColorGrading{};
    core::ColorLutPath LutPath;
    render::RenderAmbientOcclusionSettings Ao{};
    render::RenderScreenEffectSettings ScreenEffects{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();

    void ApplyTo(render::RenderPostProcessSettings& Settings) const;
};

struct FogComponent {
    render::RenderVolumetricSettings Fog{};

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();

    [[nodiscard]] render::RenderVolumetricSettings ToRenderSettings() const;
};

struct CubeLutStrip {
    u32 Size = 0;
    std::vector<u8> StripRgba8;
};
[[nodiscard]] core::Result<CubeLutStrip> ParseCubeLutToStrip(std::string_view CubeText);

class RenderLookLutCache {
public:
    void Resolve(
        const platform::VirtualFileSystem& Vfs,
        const PostProcessComponent& Params,
        u64 HotReloadCount,
        render::RenderColorGradingSettings& OutGrading
    );

    [[nodiscard]] core::Json Inspect() const;

private:
    core::ColorLutPath LoadedPath;
    u64 LoadedHotReloadCount = 0;
    u64 LutRevision = 0;
    u32 LutSize = 0;
    std::shared_ptr<const std::vector<u8>> Strip;
    std::string LastError;
};

}  // namespace plana::render_extract
