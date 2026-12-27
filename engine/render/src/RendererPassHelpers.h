#pragma once

// Draw item records, frustum and shadow-cascade math, and the draw calls the Renderer's passes share.

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <numbers>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include "RendererGpuTypes.h"
#include "RendererPipelines.h"
#include "ShaderLoader.h"
#include "plana/asset/AssetFormat.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/platform/Platform.h"
#include "plana/render/LightClusters.h"
#include "plana/render/LocalLightOrder.h"
#include "plana/render/LocalShadowAtlas.h"
#include "plana/render/MeshLod.h"
#include "plana/render/ProbeGiPlan.h"
#include "plana/render/ReflectionProbePlan.h"
#include "plana/render/Renderer.h"
#include "plana/render/ToneMapLut.h"
#include "plana/render/TransparentOrder.h"

namespace plana::render {

static_assert(static_cast<u32>(asset::ShadingModelId::Toon) <= InstanceOverrideModelMask);
static_assert(static_cast<u32>(RenderShadingModelOverride::Toon) - 1u <= InstanceOverrideModelMask);

struct ScreenReflectionTraceShape {
    u32 ResolutionDivisor = 1;
    u32 StepCount = 0;
    // Rays also trace for surfaces above the roughness limit, at one pixel in four.
    bool RaysTraceRoughSurfaces = false;
};

[[nodiscard]] constexpr ScreenReflectionTraceShape ScreenReflectionTraceShapeFor(ScreenReflectionQuality Quality) {
    switch (Quality) {
        case ScreenReflectionQuality::Off:
            return {.ResolutionDivisor = 1, .StepCount = 0};
        case ScreenReflectionQuality::Low:
            return {.ResolutionDivisor = 2, .StepCount = 16};
        case ScreenReflectionQuality::Medium:
            return {.ResolutionDivisor = 2, .StepCount = 32};
        case ScreenReflectionQuality::High:
            return {.ResolutionDivisor = 1, .StepCount = 48, .RaysTraceRoughSurfaces = true};
    }
    return {.ResolutionDivisor = 1, .StepCount = 0};
}

[[nodiscard]] inline bool IsRawVisualizationMode(VisualizationMode Mode) noexcept {
    return Mode != VisualizationMode::Lit && Mode != VisualizationMode::CsmCascades &&
        Mode != VisualizationMode::LightingOnly && Mode != VisualizationMode::DetailLighting;
}

inline constexpr f32 FogLightResetThreshold = 0.1f;
inline constexpr f32 FogEvenDepthM = 1.0f;

[[nodiscard]] inline f32 BloomDiffusionGlowScale(f32 ScatterFraction, u32 LevelCount) noexcept {
    f32 WeightSum = 0.0f;
    f32 Weight = 1.0f;
    for (u32 Level = 0; Level < LevelCount; ++Level) {
        WeightSum += Weight;
        Weight *= ScatterFraction;
    }
    return 1.0f / std::max(WeightSum, 1.0f);
}

[[nodiscard]] inline const char* SpotBeamMethodName(SpotBeamMethod Method) noexcept {
    switch (Method) {
        case SpotBeamMethod::Analytic:
            return "analytic";
        case SpotBeamMethod::Raymarch:
            break;
    }
    return "raymarch";
}

struct SelectedOutlineDrawItem {
    core::Mat4 CameraRelativeModel{1.0f};
    u32 MaterialIndex = 0;
    core::Vec2 UvScale{1.0f, 1.0f};
    f32 TintAlpha = 1.0f;
    u32 InstanceIndex = 0;
};

// One instance that the CPU draws itself: transparent, custom-shader and see-through surfaces.
struct ExplicitDraw {
    u32 InstanceIndex = 0;
    bool DoubleSided = false;
    bool OpaqueFacePart = false;
    bool CoversEyes = false;
    f32 SeeThroughOpacity = 0.0f;  // How strongly it shows through the hair; 0 = not at all.
    bool Toon = false;
    f32 CameraDistanceSquared = 0.0f;
    u64 TieKey = 0;
    std::string CustomShaderPath;
};

inline void DrawInstance(rhi::CommandList& Command, const GpuInstanceData& Instance) {
    Command.DrawIndexed(Instance.IndexCount, Instance.CopyCount, Instance.FirstIndex, Instance.BaseVertex, 0);
}

[[nodiscard]] constexpr u32 MainBucketOf(u32 InstanceFlags) noexcept {
    return ((InstanceFlags & InstanceFlagDoubleSided) != 0u ? MainBucketDoubleSidedBit : 0u) |
        ((InstanceFlags & InstanceFlagToon) != 0u ? MainBucketToonBit : 0u) |
        ((InstanceFlags & InstanceFlagAlphaMask) != 0u ? MainBucketAlphaMaskBit : 0u);
}

struct PrepassPipelineSet {
    rhi::GraphicsPipelineHandle SingleSided{};
    rhi::GraphicsPipelineHandle DoubleSided{};

    [[nodiscard]] rhi::GraphicsPipelineHandle For(const ExplicitDraw& Draw) const noexcept {
        return Draw.DoubleSided ? DoubleSided : SingleSided;
    }
};

[[nodiscard]] inline PrepassPipelineSet SolidPrepassOf(const RendererPipelines& Pipelines) noexcept {
    return {
        .SingleSided = Pipelines.PrepassSolidSingleSidedPipeline,
        .DoubleSided = Pipelines.PrepassSolidDoubleSidedPipeline,
    };
}

[[nodiscard]] inline PrepassPipelineSet MaskedPrepassOf(const RendererPipelines& Pipelines) noexcept {
    return {.SingleSided = Pipelines.PrepassSingleSidedPipeline, .DoubleSided = Pipelines.PrepassDoubleSidedPipeline};
}

[[nodiscard]] inline PrepassPipelineSet NormalRoughnessPrepassOf(const RendererPipelines& Pipelines) noexcept {
    return {
        .SingleSided = Pipelines.PrepassNormalRoughnessSingleSidedPipeline,
        .DoubleSided = Pipelines.PrepassNormalRoughnessDoubleSidedPipeline,
    };
}

struct CustomSurfacePassPipelines {
    rhi::ShaderHandle FragmentShader{};
    rhi::GraphicsPipelineHandle SingleSided{};
    rhi::GraphicsPipelineHandle DoubleSided{};

    [[nodiscard]] rhi::GraphicsPipelineHandle For(const ExplicitDraw& Draw) const noexcept {
        return Draw.DoubleSided ? DoubleSided : SingleSided;
    }
};

struct CustomSurfacePipelineSet {
    CustomSurfacePassPipelines Opaque;
    CustomSurfacePassPipelines OpaqueWithoutToon;
    CustomSurfacePassPipelines Transparent;
    CustomSurfacePassPipelines DepthOnly;
    CustomSurfacePassPipelines NormalRoughness;
    CustomSurfacePassPipelines GlassNormalRoughness;
    // What they were made of: the SPIR-V in the order of CustomSurfaceEntryPoints.
    std::vector<u64> CodeHashes;
    rhi::ShaderHandle VertexShader{};
    std::string Failures;
};

// By the content path of the shader.
using CustomSurfacePipelineSets = std::map<std::string, CustomSurfacePipelineSet, std::less<>>;

struct CustomSurfacePipelineRequest {
    struct Slot {
        CustomSurfacePipelineSet* Set = nullptr;
        rhi::GraphicsPipelineHandle* Pipeline = nullptr;
    };

    CustomSurfacePipelineSets Sets;
    // One for each description.
    std::vector<Slot> Slots;
    std::vector<rhi::GraphicsPipelineDescription> Descriptions;
};

struct CustomSurfacePipelineBuild {
    CustomSurfacePipelineRequest Request;
    rhi::PipelineBuild Pipelines;
};

[[nodiscard]] inline bool IsSphereInCpuFrustum(
    const std::array<core::Vec4, 6>& Planes,
    const core::Vec4& Sphere
) noexcept {
    for (const core::Vec4& Plane : Planes) {
        const f32 SignedDistance = Plane.x * Sphere.x + Plane.y * Sphere.y + Plane.z * Sphere.z + Plane.w;
        if (SignedDistance < -Sphere.w) {
            return false;
        }
    }
    return true;
}

// The shadow falls away from the sun without end, so a plane rules it out only when the shadow also leads away from it.
[[nodiscard]] inline bool IsSunShadowInCpuFrustum(
    const std::array<core::Vec4, 6>& Planes,
    const core::Vec4& Sphere,
    const core::Vec3& ToSun
) noexcept {
    return std::ranges::none_of(Planes, [&](const core::Vec4& Plane) {
        const core::Vec3 Normal{Plane};
        return glm::dot(Normal, core::Vec3{Sphere}) + Plane.w < -Sphere.w && glm::dot(Normal, ToSun) >= 0.0f;
    });
}

inline f32 HaltonSequence(u32 Index, u32 Base) noexcept {
    f32 Result = 0.0f;
    f32 Fraction = 1.0f / static_cast<f32>(Base);
    u32 Current = Index;
    while (Current > 0u) {
        Result += Fraction * static_cast<f32>(Current % Base);
        Current /= Base;
        Fraction /= static_cast<f32>(Base);
    }
    return Result;
}

// Moves the picture of any projection by the same amount everywhere.
[[nodiscard]] inline core::Mat4 ShiftProjection(const core::Mat4& Projection, core::Vec2 ShiftNdc) noexcept {
    return glm::translate(core::Mat4{1.0f}, core::Vec3{ShiftNdc, 0.0f}) * Projection;
}

inline std::array<core::Vec4, 6> ExtractFrustumPlanesZo(const core::Mat4& ViewProj) noexcept {
    const core::Vec4 Row0{ViewProj[0][0], ViewProj[1][0], ViewProj[2][0], ViewProj[3][0]};
    const core::Vec4 Row1{ViewProj[0][1], ViewProj[1][1], ViewProj[2][1], ViewProj[3][1]};
    const core::Vec4 Row2{ViewProj[0][2], ViewProj[1][2], ViewProj[2][2], ViewProj[3][2]};
    const core::Vec4 Row3{ViewProj[0][3], ViewProj[1][3], ViewProj[2][3], ViewProj[3][3]};

    std::array<core::Vec4, 6> Planes = {
        Row3 + Row0,
        Row3 - Row0,
        Row3 + Row1,
        Row3 - Row1,
        Row2,
        Row3 - Row2,
    };

    for (core::Vec4& Plane : Planes) {
        const f32 NormalLength = glm::length(core::Vec3{Plane.x, Plane.y, Plane.z});
        if (NormalLength > 1e-6f) {
            Plane /= NormalLength;
        }
    }
    return Planes;
}

inline void ComputeCascadedShadowMatrices(
    const CameraData& Camera,
    const core::Vec3& SafeSunDirection,
    const RenderEnvironmentSettings& Environment,
    u32 ShadowResolution,
    u32& OutCascadeCount,
    core::Vec4& OutSplits,
    std::array<core::Mat4, 4>& OutMatrices
) noexcept {
    OutCascadeCount = std::clamp(Environment.ShadowCascadeCount, 1u, 4u);
    const f32 NearDistance = std::max(0.05f, Camera.NearPlane);
    const f32 MaxDistance = std::min(Camera.FarPlane, std::max(Environment.ShadowMaxDistanceM, NearDistance + 4.0f));

    std::array<f32, 4> Splits{MaxDistance, MaxDistance, MaxDistance, MaxDistance};
    for (u32 Index = 0; Index < OutCascadeCount; ++Index) {
        const f32 Ratio = static_cast<f32>(Index + 1u) / static_cast<f32>(OutCascadeCount);
        const f32 LogSplit = NearDistance * std::pow(MaxDistance / NearDistance, Ratio);
        const f32 UniformSplit = NearDistance + (MaxDistance - NearDistance) * Ratio;
        Splits[Index] = UniformSplit + (LogSplit - UniformSplit) * Environment.ShadowCascadeSplitBlend;
    }
    OutSplits = core::Vec4{Splits[0], Splits[1], Splits[2], Splits[3]};

    const core::Vec3 Forward = glm::normalize(Camera.Forward);
    const ViewShape Shape = Camera.ComputeViewShape();
    const auto CornerRadiusSquared = [&Shape](f32 Depth) {
        const core::Vec2 Half = Shape.HalfExtentAt(Depth);
        return glm::dot(Half, Half);
    };

    const core::Vec3 LightUp = (std::abs(SafeSunDirection.y) < 0.98f) ? core::Axis::Up : -core::Axis::Forward;
    const core::Mat4 LightBasis = glm::lookAtRH(SafeSunDirection, core::Vec3{0.0f, 0.0f, 0.0f}, LightUp);
    const glm::dmat3 LightRotationD{glm::mat3(LightBasis)};
    const glm::dvec3 CameraOriginD(Camera.WorldOrigin.X, Camera.WorldOrigin.Y, Camera.WorldOrigin.Z);
    const glm::dvec3 LightCameraOriginD = LightRotationD * CameraOriginD;
    const f64 AnchoredLightZ = std::floor(LightCameraOriginD.z / 64.0 + 0.5) * 64.0;
    const f32 HalfDepth = MaxDistance + 160.0f;

    f32 PreviousSplit = NearDistance;
    for (u32 CascadeIndex = 0; CascadeIndex < OutCascadeCount; ++CascadeIndex) {
        const f32 CurrentSplit = Splits[CascadeIndex];
        const f32 SliceNear =
            std::max(std::min(Shape.NearestDepthAtDistance(PreviousSplit), CurrentSplit * 0.95f), 0.0f);
        const f32 SliceFar = CurrentSplit;
        const f32 NearR2 = CornerRadiusSquared(SliceNear);
        const f32 FarR2 = CornerRadiusSquared(SliceFar);

        const f32 SpanZ = std::max(SliceFar - SliceNear, 1e-3f);
        const f32 ZCenter =
            std::clamp(0.5f * (SliceNear + SliceFar) + (FarR2 - NearR2) / (2.0f * SpanZ), SliceNear, SliceFar);
        const f32 DistanceNearSquared = (ZCenter - SliceNear) * (ZCenter - SliceNear) + NearR2;
        const f32 DistanceFarSquared = (SliceFar - ZCenter) * (SliceFar - ZCenter) + FarR2;
        f32 Radius = std::max(0.5f, std::sqrt(std::max(DistanceNearSquared, DistanceFarSquared)));
        Radius = std::ceil(Radius * 16.0f) / 16.0f;

        const glm::dvec3 SliceWorldCenterD = CameraOriginD + glm::dvec3(Forward) * static_cast<f64>(ZCenter);
        const glm::dvec3 LightSliceCenterD = LightRotationD * SliceWorldCenterD;
        const f64 WorldUnitsPerTexel =
            (2.0 * static_cast<f64>(Radius)) / static_cast<f64>(std::max(1u, ShadowResolution));

        const glm::dvec3 SnappedLightCenterD{
            std::floor(LightSliceCenterD.x / WorldUnitsPerTexel + 0.5) * WorldUnitsPerTexel,
            std::floor(LightSliceCenterD.y / WorldUnitsPerTexel + 0.5) * WorldUnitsPerTexel,
            AnchoredLightZ,
        };
        const core::Vec3 CameraRelativeLightCenter{SnappedLightCenterD - LightCameraOriginD};

        core::Mat4 LightView = LightBasis;
        LightView[3] =
            core::Vec4{-CameraRelativeLightCenter.x, -CameraRelativeLightCenter.y, -CameraRelativeLightCenter.z, 1.0f};
        const core::Mat4 LightProj = glm::orthoRH_ZO(-Radius, Radius, -Radius, Radius, -HalfDepth, HalfDepth);

        OutMatrices[CascadeIndex] = LightProj * LightView;
        PreviousSplit = CurrentSplit;
    }
}

template <typename PushType>
void DrawFullscreen(
    rhi::CommandList& PassCommand,
    rhi::GraphicsPipelineHandle Pipeline,
    u32 Width,
    u32 Height,
    const PushType& Push
) {
    PassCommand.SetFullscreenViewport(Width, Height);
    PassCommand.BindGraphicsPipeline(Pipeline);
    PassCommand.PushConstants(Pipeline, &Push, sizeof(Push), 0);
    PassCommand.Draw(3, 1, 0, 0);
}

template <typename PushType>
void DispatchCompute(
    rhi::CommandList& PassCommand,
    rhi::ComputePipelineHandle Pipeline,
    core::UVec3 Groups,
    const PushType& Push
) {
    PassCommand.BindComputePipeline(Pipeline);
    PassCommand.PushComputeConstants(Pipeline, &Push, sizeof(Push), 0);
    PassCommand.Dispatch(Groups.x, Groups.y, Groups.z);
}

}  // namespace plana::render
