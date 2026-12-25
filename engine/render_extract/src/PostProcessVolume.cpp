#include "plana/render_extract/PostProcessVolume.h"

#include <algorithm>

#include "plana/core/Assert.h"

namespace plana::render_extract {

namespace {

template <typename ValueType>
void BlendValue(ValueType& Value, const std::optional<ValueType>& Override, f32 Weight) {
    if (Override.has_value()) {
        Value = glm::mix(Value, *Override, Weight);
    }
}

// An override is described once, by the PostProcess field it replaces, so the two cannot drift apart.
void DescribeOverridesAsPostProcess(core::TypeDescriptor& Volume) {
    const core::TypeDescriptor& PostProcess = PostProcessComponent::DescribeType();
    const PostProcessComponent Defaults{};
    for (core::FieldDescriptor& Override : Volume.Fields) {
        if (!Override.ValueWhenSet.has_value()) {
            continue;
        }
        const core::FieldDescriptor* const Replaced = PostProcess.FindField(Override.JsonKey);
        PLANA_VERIFY(Replaced != nullptr, "{}.{}: PostProcess has no such field", Volume.Name, Override.CppName);
        Override.Description = Replaced->Description;
        Override.Flags = Replaced->Flags;
        Override.Minimum = Replaced->Minimum;
        Override.Maximum = Replaced->Maximum;
        Override.Step = Replaced->Step;
        Override.SliderMinimum = Replaced->SliderMinimum;
        Override.SliderMaximum = Replaced->SliderMaximum;
        Override.ValueWhenSet = Replaced->ReadJson(&Defaults, core::FieldFilter::Saved);
    }
}

core::TypeDescriptor DescribePostProcessVolume() {
    using Self = PostProcessVolumeComponent;
    core::TypeDescriptor Descriptor =
        core::TypeBuilder<Self>(
            "Box that changes the camera's PostProcess values while the camera is in or near it. Only the values set "
            "here change; the rest stay the camera's. Volumes blend in order of Priority"
        )
            .Requires<world::TransformComponent>()
            .Field("InfiniteExtent", &Self::InfiniteExtent)
            .Describe("Cover the whole scene instead of the box")
            .Field("HalfExtentsM", &Self::HalfExtentsM)
            .Describe("Half size of the box in meters, before the entity's rotation and scale")
            .AtLeast(0.0)
            .Step(0.1)
            .Field("OuterBlendDistanceM", &Self::OuterBlendDistanceM)
            .Describe("Distance outside the box over which the volume fades out (0 = a hard border)")
            .AtLeast(0.0)
            .Step(0.05)
            .Field("Priority", &Self::Priority)
            .Describe("Where volumes overlap, the higher priority blends last and wins")
            .Field("BlendWeight", &Self::BlendWeight)
            .Describe("How far the values move from the camera's to the volume's inside the box (0 = off, 1 = fully)")
            .Range(0.0, 1.0)
            .Field("ExposureCompensationEv", &Self::ExposureCompensationEv)
            .Field("AutoExposureMinCompensationEv", &Self::AutoExposureMinCompensationEv)
            .Field("AutoExposureMaxCompensationEv", &Self::AutoExposureMaxCompensationEv)
            .Field("MotionBlur.ShutterFraction", &Self::MotionBlur, &Self::MotionBlurOverrides::ShutterFraction)
            .Field("Bloom.ThresholdRatio", &Self::Bloom, &Self::BloomOverrides::ThresholdRatio)
            .Field("Bloom.SoftKneeRatio", &Self::Bloom, &Self::BloomOverrides::SoftKneeRatio)
            .Field("Bloom.IntensityScale", &Self::Bloom, &Self::BloomOverrides::IntensityScale)
            .Field("Bloom.ScatterFraction", &Self::Bloom, &Self::BloomOverrides::ScatterFraction)
            .Field("Bloom.DiffusionStrength", &Self::Bloom, &Self::BloomOverrides::DiffusionStrength)
            .Field("Bloom.DiffusionScatterFraction", &Self::Bloom, &Self::BloomOverrides::DiffusionScatterFraction)
            .Field("ColorGrading.ShadowTint", &Self::ColorGrading, &Self::ColorGradingOverrides::ShadowTint)
            .Field("ColorGrading.MidtoneTint", &Self::ColorGrading, &Self::ColorGradingOverrides::MidtoneTint)
            .Field("ColorGrading.HighlightTint", &Self::ColorGrading, &Self::ColorGradingOverrides::HighlightTint)
            .Field("ColorGrading.ShadowMidPivot", &Self::ColorGrading, &Self::ColorGradingOverrides::ShadowMidPivot)
            .Field(
                "ColorGrading.MidHighlightPivot",
                &Self::ColorGrading,
                &Self::ColorGradingOverrides::MidHighlightPivot
            )
            .Field("ColorGrading.Saturation", &Self::ColorGrading, &Self::ColorGradingOverrides::Saturation)
            .Field("ColorGrading.Contrast", &Self::ColorGrading, &Self::ColorGradingOverrides::Contrast)
            .Field("Ao.RadiusM", &Self::Ao, &Self::AmbientOcclusionOverrides::RadiusM)
            .Field("Ao.PowerExponent", &Self::Ao, &Self::AmbientOcclusionOverrides::PowerExponent)
            .Field(
                "ScreenEffects.VignetteStrength",
                &Self::ScreenEffects,
                &Self::ScreenEffectOverrides::VignetteStrength
            )
            .Field(
                "ScreenEffects.VignetteStartFraction",
                &Self::ScreenEffects,
                &Self::ScreenEffectOverrides::VignetteStartFraction
            )
            .Field(
                "ScreenEffects.FilmGrainStrength",
                &Self::ScreenEffects,
                &Self::ScreenEffectOverrides::FilmGrainStrength
            )
            .Build();
    DescribeOverridesAsPostProcess(Descriptor);
    return Descriptor;
}

void TurnOnAtZeroStrength(const PostProcessVolumeComponent& Volume, PostProcessComponent& Look) {
    if (!Look.MotionBlur.Enabled && Volume.MotionBlur.ShutterFraction.has_value()) {
        Look.MotionBlur.Enabled = true;
        Look.MotionBlur.ShutterFraction = 0.0f;
    }
    if (!Look.Bloom.Enabled &&
        (Volume.Bloom.IntensityScale.has_value() || Volume.Bloom.DiffusionStrength.has_value())) {
        Look.Bloom.Enabled = true;
        Look.Bloom.IntensityScale = 0.0f;
        Look.Bloom.DiffusionStrength = 0.0f;
    }
    if (!Look.ColorGrading.Enabled && Volume.ColorGrading != PostProcessVolumeComponent::ColorGradingOverrides{}) {
        // The default values of the settings change no color.
        Look.ColorGrading = render::RenderColorGradingSettings{};
        Look.ColorGrading.Enabled = true;
        Look.ColorGrading.LutStrength = 0.0f;
    }
    if (!Look.Ao.Enabled && Volume.Ao.PowerExponent.has_value()) {
        Look.Ao.Enabled = true;
        Look.Ao.PowerExponent = 0.0f;
    }
}

}  // namespace

const core::TypeDescriptor& PostProcessVolumeComponent::DescribeType() {
    static const core::TypeDescriptor Descriptor = DescribePostProcessVolume();
    return Descriptor;
}

f32 PostProcessVolumeComponent::WeightAt(
    const world::GlobalTransformComponent& Transform,
    const core::WorldPosition64& CameraPosition
) const {
    if (InfiniteExtent) {
        return BlendWeight;
    }
    const core::Vec3 FromCenter = CameraPosition.ToCameraRelative(Transform.Position);
    const core::Vec3 InBox = glm::inverse(Transform.Rotation) * FromCenter;
    const core::Vec3 HalfExtents = HalfExtentsM * glm::abs(Transform.Scale);
    const f32 OutsideM = glm::length(glm::max(glm::abs(InBox) - HalfExtents, core::Vec3{0.0f}));
    if (OutsideM <= 0.0f) {
        return BlendWeight;
    }
    return OutsideM < OuterBlendDistanceM ? BlendWeight * (1.0f - (OutsideM / OuterBlendDistanceM)) : 0.0f;
}

void PostProcessVolumeComponent::BlendOver(PostProcessComponent& Look, f32 Weight) const {
    TurnOnAtZeroStrength(*this, Look);

    BlendValue(Look.ExposureCompensationEv, ExposureCompensationEv, Weight);
    BlendValue(Look.AutoExposureMinCompensationEv, AutoExposureMinCompensationEv, Weight);
    BlendValue(Look.AutoExposureMaxCompensationEv, AutoExposureMaxCompensationEv, Weight);

    BlendValue(Look.MotionBlur.ShutterFraction, MotionBlur.ShutterFraction, Weight);

    BlendValue(Look.Bloom.ThresholdRatio, Bloom.ThresholdRatio, Weight);
    BlendValue(Look.Bloom.SoftKneeRatio, Bloom.SoftKneeRatio, Weight);
    BlendValue(Look.Bloom.IntensityScale, Bloom.IntensityScale, Weight);
    BlendValue(Look.Bloom.ScatterFraction, Bloom.ScatterFraction, Weight);
    BlendValue(Look.Bloom.DiffusionStrength, Bloom.DiffusionStrength, Weight);
    BlendValue(Look.Bloom.DiffusionScatterFraction, Bloom.DiffusionScatterFraction, Weight);

    BlendValue(Look.ColorGrading.ShadowTint, ColorGrading.ShadowTint, Weight);
    BlendValue(Look.ColorGrading.MidtoneTint, ColorGrading.MidtoneTint, Weight);
    BlendValue(Look.ColorGrading.HighlightTint, ColorGrading.HighlightTint, Weight);
    BlendValue(Look.ColorGrading.ShadowMidPivot, ColorGrading.ShadowMidPivot, Weight);
    BlendValue(Look.ColorGrading.MidHighlightPivot, ColorGrading.MidHighlightPivot, Weight);
    BlendValue(Look.ColorGrading.Saturation, ColorGrading.Saturation, Weight);
    BlendValue(Look.ColorGrading.Contrast, ColorGrading.Contrast, Weight);

    BlendValue(Look.Ao.RadiusM, Ao.RadiusM, Weight);
    BlendValue(Look.Ao.PowerExponent, Ao.PowerExponent, Weight);

    BlendValue(Look.ScreenEffects.VignetteStrength, ScreenEffects.VignetteStrength, Weight);
    BlendValue(Look.ScreenEffects.VignetteStartFraction, ScreenEffects.VignetteStartFraction, Weight);
    BlendValue(Look.ScreenEffects.FilmGrainStrength, ScreenEffects.FilmGrainStrength, Weight);
}

}  // namespace plana::render_extract
