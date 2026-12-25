#pragma once

#include <optional>

#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"
#include "plana/render_extract/RenderLookTuning.h"
#include "plana/world/Components.h"

namespace plana::render_extract {

// The post-process look of an area. An unset value leaves the camera's own PostProcess value alone; a set one has the
// name, meaning and limits of the PostProcess field it replaces.
struct PostProcessVolumeComponent {
    struct MotionBlurOverrides {
        std::optional<f32> ShutterFraction;
    };
    struct BloomOverrides {
        std::optional<f32> ThresholdRatio;
        std::optional<f32> SoftKneeRatio;
        std::optional<f32> IntensityScale;
        std::optional<f32> ScatterFraction;
        std::optional<f32> DiffusionStrength;
        std::optional<f32> DiffusionScatterFraction;
    };
    struct ColorGradingOverrides {
        std::optional<core::Vec3> ShadowTint;
        std::optional<core::Vec3> MidtoneTint;
        std::optional<core::Vec3> HighlightTint;
        std::optional<f32> ShadowMidPivot;
        std::optional<f32> MidHighlightPivot;
        std::optional<f32> Saturation;
        std::optional<f32> Contrast;

        bool operator==(const ColorGradingOverrides&) const = default;
    };
    struct AmbientOcclusionOverrides {
        std::optional<f32> RadiusM;
        std::optional<f32> PowerExponent;
    };
    struct ScreenEffectOverrides {
        std::optional<f32> VignetteStrength;
        std::optional<f32> VignetteStartFraction;
        std::optional<f32> FilmGrainStrength;
    };

    bool InfiniteExtent = false;
    core::Vec3 HalfExtentsM{5.0f, 3.0f, 5.0f};
    f32 OuterBlendDistanceM = 1.0f;
    i32 Priority = 0;
    f32 BlendWeight = 1.0f;

    std::optional<f32> ExposureCompensationEv;
    std::optional<f32> AutoExposureMinCompensationEv;
    std::optional<f32> AutoExposureMaxCompensationEv;
    MotionBlurOverrides MotionBlur;
    BloomOverrides Bloom;
    ColorGradingOverrides ColorGrading;
    AmbientOcclusionOverrides Ao;
    ScreenEffectOverrides ScreenEffects;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();

    // How much the volume counts for a camera at CameraPosition: 0 = not at all, BlendWeight = inside the box.
    [[nodiscard]] f32 WeightAt(
        const world::GlobalTransformComponent& Transform,
        const core::WorldPosition64& CameraPosition
    ) const;

    // Moves every set value of Look toward this volume's by Weight. An effect that Look has off starts from zero
    // strength, so it fades in instead of appearing at the border.
    void BlendOver(PostProcessComponent& Look, f32 Weight) const;
};

}  // namespace plana::render_extract
