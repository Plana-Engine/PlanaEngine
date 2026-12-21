#pragma once

// Internal state of plana::render::Renderer, shared by the Renderer*.cpp files that implement it (one file per
// group of passes: culling, shadows and probes, surfaces, volumetrics, particles, post-processing, debug and overlay).
// Not part of the public render API.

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
#include "plana/render/LocalShadowAtlas.h"
#include "plana/render/MeshLod.h"
#include "plana/render/ParticleSlots.h"
#include "plana/render/ProbeGiPlan.h"
#include "plana/render/ReflectionProbePlan.h"
#include "plana/render/Renderer.h"
#include "plana/render/ShaderInterop.h"
#include "plana/render/ToneMapLut.h"
#include "plana/render/TransparentOrder.h"

namespace plana::render {

static_assert(static_cast<u32>(asset::ShadingModelId::Toon) <= interop::InstanceOverrideModelMask);
static_assert(static_cast<u32>(RenderShadingModelOverride::Toon) - 1u <= interop::InstanceOverrideModelMask);

struct ScreenReflectionTraceShape {
    u32 ResolutionDivisor = 1;
    u32 StepCount = 0;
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
            return {.ResolutionDivisor = 1, .StepCount = 48};
    }
    return {.ResolutionDivisor = 1, .StepCount = 0};
}

[[nodiscard]] inline bool IsRawVisualizationMode(u32 VisualizationMode) noexcept {
    return VisualizationMode != interop::VisualizationModeLit &&
        VisualizationMode != interop::VisualizationModeCsmCascades &&
        VisualizationMode != interop::VisualizationModeLightingOnly &&
        VisualizationMode != interop::VisualizationModeDetailLighting;
}

inline constexpr u32 FogFlagXyJitter = 1u << 2u;
inline constexpr f32 FogLightResetThreshold = 0.1f;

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
    u32 FirstIndex = 0;
    u32 IndexCount = 0;
    i32 BaseVertex = 0;
    u32 MaterialIndex = 0;
    core::Vec2 UvScale{1.0f, 1.0f};
    f32 TintAlpha = 1.0f;
    u32 InstanceIndex = 0;
};

struct TransparentDrawItem {
    u32 InstanceIndex = 0;
    u32 FirstIndex = 0;
    u32 IndexCount = 0;
    i32 BaseVertex = 0;
    bool DoubleSided = false;
    f32 CameraDepthSquared = 0.0f;
    u64 TieKey = 0;
    std::string CustomShaderPath;
};

struct CustomOpaqueDrawItem {
    u32 InstanceIndex = 0;
    u32 FirstIndex = 0;
    u32 IndexCount = 0;
    i32 BaseVertex = 0;
    bool DoubleSided = false;
    std::string CustomShaderPath;
};

struct CustomSurfacePipelineSet {
    rhi::ShaderHandle OpaqueFs{};
    rhi::ShaderHandle TransparentFs{};
    rhi::GraphicsPipelineHandle OpaqueSingleSided{};
    rhi::GraphicsPipelineHandle OpaqueDoubleSided{};
    rhi::GraphicsPipelineHandle TransparentSingleSided{};
    rhi::GraphicsPipelineHandle TransparentDoubleSided{};
    bool Failed = false;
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

// Extracts 6 inward-pointing Vulkan ZO [0, 1] frustum planes from a column-major ViewProj matrix.
inline std::array<core::Vec4, 6> ExtractFrustumPlanesZo(const core::Mat4& ViewProj) noexcept {
    const core::Vec4 Row0{ViewProj[0][0], ViewProj[1][0], ViewProj[2][0], ViewProj[3][0]};
    const core::Vec4 Row1{ViewProj[0][1], ViewProj[1][1], ViewProj[2][1], ViewProj[3][1]};
    const core::Vec4 Row2{ViewProj[0][2], ViewProj[1][2], ViewProj[2][2], ViewProj[3][2]};
    const core::Vec4 Row3{ViewProj[0][3], ViewProj[1][3], ViewProj[2][3], ViewProj[3][3]};

    std::array<core::Vec4, 6> Planes = {
        Row3 + Row0,  // Left
        Row3 - Row0,  // Right
        Row3 + Row1,  // Bottom
        Row3 - Row1,  // Top
        Row2,  // Near (Vulkan [0, 1])
        Row3 - Row2,  // Far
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
    const f32 HalfFovSlopeY = std::tan(Camera.FovYRadians * 0.5f);
    const f32 HalfFovSlopeX = HalfFovSlopeY * std::max(0.1f, Camera.AspectRatio);
    const f32 CornerDiagonalRatio = std::sqrt(1.0f + HalfFovSlopeX * HalfFovSlopeX + HalfFovSlopeY * HalfFovSlopeY);
    const f32 HalfFovSlopeSquaredSum = HalfFovSlopeX * HalfFovSlopeX + HalfFovSlopeY * HalfFovSlopeY;

    const core::Vec3 LightUp =
        (std::abs(SafeSunDirection.y) < 0.98f) ? core::Vec3{0.0f, 1.0f, 0.0f} : core::Vec3{0.0f, 0.0f, 1.0f};
    const core::Mat4 LightBasis = glm::lookAtRH(SafeSunDirection, core::Vec3{0.0f, 0.0f, 0.0f}, LightUp);
    const glm::dmat3 LightRotationD{glm::mat3(LightBasis)};
    const glm::dvec3 CameraOriginD(Camera.WorldOrigin.X, Camera.WorldOrigin.Y, Camera.WorldOrigin.Z);
    const glm::dvec3 LightCameraOriginD = LightRotationD * CameraOriginD;
    const f64 AnchoredLightZ = std::floor(LightCameraOriginD.z / 64.0 + 0.5) * 64.0;
    const f32 HalfDepth = MaxDistance + 160.0f;

    f32 PreviousSplit = NearDistance;
    for (u32 CascadeIndex = 0; CascadeIndex < OutCascadeCount; ++CascadeIndex) {
        const f32 CurrentSplit = Splits[CascadeIndex];
        const f32 SliceNear = std::min(PreviousSplit / CornerDiagonalRatio, CurrentSplit * 0.95f);
        const f32 SliceFar = CurrentSplit;
        const f32 NearR2 = SliceNear * SliceNear * HalfFovSlopeSquaredSum;
        const f32 FarR2 = SliceFar * SliceFar * HalfFovSlopeSquaredSum;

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

template <u32 SlotCount>
struct RingStorageBuffer {
    std::array<rhi::BufferHandle, SlotCount> Buffers{};
    std::array<u32, SlotCount> Bindless{};
    usize CapacityBytes = 0;

    RingStorageBuffer() {
        Bindless.fill(rhi::Device::InvalidBindlessIndex);
    }

    [[nodiscard]] bool Ensure(rhi::Device& Device, usize NeededBytes, const char* DebugName) {
        const usize Required = std::max<usize>(NeededBytes, 256u);
        if (Required <= CapacityBytes && Buffers[0].IsValid()) {
            return true;
        }
        if (Buffers[0].IsValid()) {
            Device.WaitIdle();
        }
        Release(Device);
        const usize NewCap = std::max<usize>(Required * 2u, 4096u);
        for (u32 Slot = 0; Slot < SlotCount; ++Slot) {
            Buffers[Slot] = Device.CreateBuffer(
                rhi::BufferDescription{
                    .SizeBytes = NewCap,
                    .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
                    .Memory = rhi::MemoryUsage::CpuToGpu,
                    .DebugName = DebugName,
                }
            );
            if (!Buffers[Slot].IsValid()) {
                return false;
            }
            Bindless[Slot] = Device.RegisterBindlessStorageBuffer(Buffers[Slot]);
        }
        CapacityBytes = NewCap;
        return true;
    }

    void Upload(rhi::Device& Device, u32 Slot, const void* Data, usize Bytes) {
        if (Bytes == 0u || !Buffers[Slot].IsValid()) {
            return;
        }
        if (void* Mapped = Device.MapBuffer(Buffers[Slot]); Mapped != nullptr) {
            std::memcpy(Mapped, Data, Bytes);
            Device.UnmapBuffer(Buffers[Slot]);
        }
    }

    void Release(rhi::Device& Device) {
        for (u32 Slot = 0; Slot < SlotCount; ++Slot) {
            if (Bindless[Slot] != rhi::Device::InvalidBindlessIndex) {
                Device.UnregisterBindlessStorageBuffer(Bindless[Slot]);
            }
            if (Buffers[Slot].IsValid()) {
                Device.DestroyBuffer(Buffers[Slot]);
            }
        }
        Reset();
    }

    void Reset() {
        Buffers = {};
        Bindless.fill(rhi::Device::InvalidBindlessIndex);
        CapacityBytes = 0;
    }
};

struct Renderer::ImplState {
    static constexpr u32 FrameRingSlots = 2;
    static constexpr u32 MaxShadowCascades = 4;
    static constexpr u32 MaxBloomMips = 6;
    static constexpr u32 ToonRampAtlasWidth = 256;
    static constexpr u32 ToonRampAtlasHeight = ToonRampRowCount * 2u;
    static constexpr u32 ToonMatCapDimension = 128;
    static constexpr usize InitialMaxDebugLineVertices = 16384;
    static constexpr usize InitialMaxInstances = 4096;
    static constexpr usize InitialOverlayVertices = 16384;
    static constexpr usize InitialOverlayIndices = 32768;
    struct SkyCubeSizes {
        u32 SkyDimension = 0;
        u32 SkyMips = 0;
        u32 PrefilterDimension = 0;

        [[nodiscard]] bool operator==(const SkyCubeSizes&) const = default;
    };
    [[nodiscard]] static SkyCubeSizes GradientSkyCubes(u32 Resolution) {
        const u32 SkyDimension = std::clamp(Resolution, 64u, 1024u);
        return {.SkyDimension = SkyDimension, .SkyMips = 4, .PrefilterDimension = SkyDimension / 2u};
    }
    [[nodiscard]] static SkyCubeSizes PanoramaSkyCubes(u32 Resolution) {
        const u32 SkyDimension = std::clamp(Resolution, 256u, 2048u);
        // The coarsest mip is always about 8 texels wide, so the baked ambient light keeps its brightness.
        const auto SkyMips = static_cast<u32>(std::bit_width(SkyDimension / 8u));
        return {.SkyDimension = SkyDimension, .SkyMips = SkyMips, .PrefilterDimension = SkyDimension / 4u};
    }
    static constexpr u32 IrradianceCubeDimension = 32;
    static constexpr u32 PrefilterCubeMips = 5;
    static constexpr u32 BrdfLutDimension = 128;

    RendererConfig Config{};
    asset::AssetManager* Assets = nullptr;
    rhi::Device RhiDevice;
    ShaderLoader ShaderFiles;
    PipelineRegistry PipelineRecipes;
    RendererShaders Shaders;
    RendererPipelines Pipelines;
    std::map<std::string, CustomSurfacePipelineSet, std::less<>> CustomSurfacePipelines;
    u64 ShaderReloadAttempts = 0;
    u64 ShaderReloadsApplied = 0;
    bool LastShaderReloadOk = true;
    std::string LastShaderReloadDiagnostics;
    GpuAssetCache AssetCache;
    RenderGraph Graph;

    u32 TargetWidth = 0;
    u32 TargetHeight = 0;
    u32 ViewportWidth = 0;
    u32 ViewportHeight = 0;
    u32 RequestedViewportWidth = 0;
    u32 RequestedViewportHeight = 0;
    bool ViewportCompositionMode = false;

    struct BloomChainTargets {
        static constexpr std::array<u32, MaxBloomMips> InvalidBindlessSlots() {
            std::array<u32, MaxBloomMips> Slots{};
            Slots.fill(rhi::Device::InvalidBindlessIndex);
            return Slots;
        }
        std::array<rhi::TextureHandle, MaxBloomMips> Down{};
        std::array<rhi::TextureHandle, MaxBloomMips> Up{};
        std::array<rhi::ResourceState, MaxBloomMips> DownStates{};
        std::array<rhi::ResourceState, MaxBloomMips> UpStates{};
        std::array<u32, MaxBloomMips> DownBindless = InvalidBindlessSlots();
        std::array<u32, MaxBloomMips> UpBindless = InvalidBindlessSlots();
        std::array<core::Vec2, MaxBloomMips> MipSize{};
        u32 MipCount = 0;
    };

    struct BloomChainFrame {
        std::array<RenderGraphTextureHandle, MaxBloomMips> Down{};
        std::array<RenderGraphTextureHandle, MaxBloomMips> Up{};
        u32 LevelsUsed{0};
        RenderGraphTextureHandle Result{};
        u32 ResultBindless{rhi::Device::InvalidBindlessIndex};
    };

    struct BloomChainRun {
        std::string_view PassPrefix;
        f32 Threshold = 0.0f;
        f32 SoftKnee = 0.0f;
        f32 Scatter = 0.0f;
        u32 MipCount = 0;
    };

    static constexpr u32 ProbeSourceMips = 4;
    static constexpr u32 ProbeQuietFramesBeforeCapture = 3;
    static constexpr u32 ProbeMaxFramesBetweenCaptures = 30;
    struct ReflectionProbeSlot {
        rhi::TextureHandle Irradiance{};
        rhi::TextureHandle Prefiltered{};
        u32 IrradianceBindless = rhi::Device::InvalidBindlessIndex;
        u32 PrefilteredBindless = rhi::Device::InvalidBindlessIndex;
        rhi::ResourceState IrradianceState = rhi::ResourceState::Undefined;
        rhi::ResourceState PrefilteredState = rhi::ResourceState::Undefined;
        u64 CapturedKey = 0;
    };
    struct ReflectionProbeCapturePlan {
        bool Active = false;
        u32 SlotIndex = 0;
        core::Vec3 Center{0.0f, 0.0f, 0.0f};
        core::Vec3 NearFarTangent{0.05f, 100.0f, 1.0f};
        std::array<core::Mat4, ReflectionProbeFaceCount> FaceViewProj{};
        std::array<core::Mat4, ReflectionProbeFaceCount> FaceRotationViewProj{};
    };
    struct ReflectionProbeState {
        u32 Resolution = 0;  // of a face of the capture cube; the prefiltered cubes have half of it
        std::array<ReflectionProbeSlot, MaxReflectionProbes> Slots{};
        std::array<u64, MaxReflectionProbes> SlotEntityIds{};
        rhi::TextureHandle FaceColor{};
        rhi::TextureHandle FaceVelocity{};
        rhi::TextureHandle FaceDepth{};
        rhi::TextureHandle CaptureCube{};
        rhi::TextureHandle SourceCube{};
        u32 FaceColorBindless = rhi::Device::InvalidBindlessIndex;
        u32 CaptureCubeBindless = rhi::Device::InvalidBindlessIndex;
        u32 SourceCubeBindless = rhi::Device::InvalidBindlessIndex;
        rhi::ResourceState FaceColorState = rhi::ResourceState::Undefined;
        rhi::ResourceState FaceVelocityState = rhi::ResourceState::Undefined;
        rhi::ResourceState FaceDepthState = rhi::ResourceState::Undefined;
        rhi::ResourceState CaptureCubeState = rhi::ResourceState::Undefined;
        rhi::ResourceState SourceCubeState = rhi::ResourceState::Undefined;
        std::array<RingStorageBuffer<FrameRingSlots>, ReflectionProbeFaceCount> FaceGlobals{};
        RingStorageBuffer<FrameRingSlots> ProbeRing;
        std::vector<GpuReflectionProbe> CpuProbes;
        u64 ContentRevision = 1;
        u64 ContentSignature = 0;
        u32 QuietFrames = 0;
        u32 FramesSinceCapture = 0;
        u32 CapturesDone = 0;
        ReflectionProbeCapturePlan Capture{};
    };
    ReflectionProbeState Probes{};

    std::array<rhi::SamplerHandle, 16> MaterialSamplers{};  // by max anisotropy - 1, made when first used
    rhi::SamplerHandle LinearClampSampler{};
    rhi::SamplerHandle NearestClampSampler{};
    rhi::SamplerHandle ShadowCompareSampler{};

    u64 SelectedEntityId = 0;

    static constexpr u32 MaxDepthPyramidLevels = 16;
    struct OcclusionCullState {
        rhi::BufferHandle Visibility{};
        u32 VisibilityBindless = rhi::Device::InvalidBindlessIndex;
        u32 VisibilityCapacity = 0;
        bool VisibilityNeedsReset = true;
        rhi::BufferHandle DepthPyramid{};
        u32 DepthPyramidBindless = rhi::Device::InvalidBindlessIndex;
        usize DepthPyramidCapacityFloats = 0;
        RingStorageBuffer<FrameRingSlots> Params;
        RingStorageBuffer<FrameRingSlots> Stats;
        u32 LevelCount = 0;
        std::array<u32, MaxDepthPyramidLevels> LevelOffsets{};
        std::array<std::array<u32, 2>, MaxDepthPyramidLevels> LevelSizes{};
        u32 LastOccluded = 0;
        u32 LastLateDrawn = 0;
    };
    OcclusionCullState Occlusion{};

    struct LocalShadowView {
        core::Mat4 ViewProj{1.0f};
        u32 X = 0;
        u32 Y = 0;
        u32 Size = 0;
    };

    struct ParticleSlotRange {
        u32 Offset = 0;
        u32 Capacity = 0;
        u32 SpawnCursor = 0;
        core::WorldPosition64 Anchor{0.0, 0.0, 0.0};
        core::WorldPosition64 LastSpawnOrigin{0.0, 0.0, 0.0};
        bool HasSpawned = false;
        bool Seen = false;
    };
    struct ParticleMeshInstanceRange {
        u32 First = 0;
        u32 PerParticle = 0;
        u32 Particles = 0;
    };
    struct ParticleGpuState {
        std::map<u64, ParticleSlotRange> Ranges;
        ParticleSlotAllocator Slots;
        std::vector<std::array<u32, 2>> PendingClears;
        rhi::BufferHandle StateBuffer{};
        u32 StateBindless = rhi::Device::InvalidBindlessIndex;
        rhi::ResourceState StateBufferState = rhi::ResourceState::Undefined;
        rhi::BufferHandle DrawBuffer{};
        u32 DrawBindless = rhi::Device::InvalidBindlessIndex;
        rhi::ResourceState DrawBufferState = rhi::ResourceState::Undefined;
        rhi::BufferHandle RibbonBuffer{};
        u32 RibbonBindless = rhi::Device::InvalidBindlessIndex;
        rhi::ResourceState RibbonBufferState = rhi::ResourceState::Undefined;
        u32 RibbonCapacity = 0;
        rhi::BufferHandle SortKeyBuffer{};
        u32 SortKeyBindless = rhi::Device::InvalidBindlessIndex;
        rhi::ResourceState SortKeyBufferState = rhi::ResourceState::Undefined;
        u32 SortCapacity = 0;
        RingStorageBuffer<FrameRingSlots> Emitters;
        RingStorageBuffer<FrameRingSlots> Stats;
        std::array<std::vector<u64>, FrameRingSlots> StatsKeys{};
        std::vector<RenderParticleLiveCount> LiveCounts;
        std::vector<GpuParticleEmitter> CpuEmitters;
        u64 LastSimulatedSerial = ~0ULL;
        u32 FrameEmitterCount = 0;
        u32 FrameMaxSpawn = 0;
        u32 FrameMaxCapacity = 0;
        u32 FrameSlotCount = 0;
        u32 FrameSortCount = 0;
        f32 FrameDeltaSec = 0.0f;
        bool FrameHasRibbons = false;
        bool FrameHasMeshes = false;
        bool FrameHasRefraction = false;
        std::vector<ParticleMeshInstanceRange> MeshInstances;
        core::Vec3 FrameCameraMove{0.0f, 0.0f, 0.0f};
        std::vector<u32> EmitterRuns;
        std::vector<u32> RunSlotCounts;
    };
    ParticleGpuState Particles{};

    struct RenderTargetState {
        rhi::TextureHandle SceneColor{};
        rhi::TextureHandle SceneDepth{};
        rhi::BufferHandle ReadbackBuffer{};
        u32 SceneColorBindless = rhi::Device::InvalidBindlessIndex;
        rhi::ResourceState SceneColorState = rhi::ResourceState::Undefined;
        rhi::ResourceState SceneDepthState = rhi::ResourceState::Undefined;
        rhi::TextureHandle ViewportColor{};
        rhi::TextureHandle ViewportDepth{};
        rhi::TextureHandle HdrSceneColor{};
        rhi::TextureHandle VelocityTexture{};
        rhi::TextureHandle LdrPostTemporary{};
        rhi::TextureHandle SelectionMaskTexture{};
        rhi::TextureHandle ParticleReactiveTexture{};
        rhi::TextureHandle ParticleRefractionShift{};
        rhi::TextureHandle RefractedHdrColor{};
        std::array<rhi::TextureHandle, 2> TaaHistory{};
        std::array<rhi::ResourceState, 2> TaaHistoryStates{
            rhi::ResourceState::Undefined,
            rhi::ResourceState::Undefined,
        };
        rhi::ResourceState ViewportColorState = rhi::ResourceState::Undefined;
        rhi::ResourceState ViewportDepthState = rhi::ResourceState::Undefined;
        rhi::ResourceState HdrColorState = rhi::ResourceState::Undefined;
        rhi::ResourceState VelocityState = rhi::ResourceState::Undefined;
        rhi::ResourceState LdrTemporaryState = rhi::ResourceState::Undefined;
        rhi::ResourceState SelectionMaskState = rhi::ResourceState::Undefined;
        rhi::ResourceState ParticleReactiveState = rhi::ResourceState::Undefined;
        rhi::ResourceState ParticleRefractionShiftState = rhi::ResourceState::Undefined;
        rhi::ResourceState RefractedHdrColorState = rhi::ResourceState::Undefined;
        u32 ViewportColorBindless = rhi::Device::InvalidBindlessIndex;
        u32 HdrSceneBindless = rhi::Device::InvalidBindlessIndex;
        u32 VelocityBindless = rhi::Device::InvalidBindlessIndex;
        u32 LdrPostTemporaryBindless = rhi::Device::InvalidBindlessIndex;
        u32 SelectionMaskBindless = rhi::Device::InvalidBindlessIndex;
        u32 ParticleReactiveBindless = rhi::Device::InvalidBindlessIndex;
        u32 ParticleRefractionShiftBindless = rhi::Device::InvalidBindlessIndex;
        u32 RefractedHdrBindless = rhi::Device::InvalidBindlessIndex;
        std::array<u32, 2> TaaHistoryBindless{
            rhi::Device::InvalidBindlessIndex,
            rhi::Device::InvalidBindlessIndex,
        };
        bool TaaHistoryValid = false;
        rhi::TextureHandle PrepassDepth{};
        rhi::TextureHandle DofColor{};
        rhi::TextureHandle MotionBlurColor{};
        rhi::ResourceState PrepassDepthState = rhi::ResourceState::Undefined;
        rhi::ResourceState DofColorState = rhi::ResourceState::Undefined;
        rhi::ResourceState MotionBlurColorState = rhi::ResourceState::Undefined;
        std::array<rhi::TextureHandle, 2> ScreenOcclusion{};
        std::array<rhi::ResourceState, 2> ScreenOcclusionStates{};
        std::array<u32, 2> ScreenOcclusionBindless{
            rhi::Device::InvalidBindlessIndex,
            rhi::Device::InvalidBindlessIndex,
        };
        u32 PrepassDepthBindless = rhi::Device::InvalidBindlessIndex;
        rhi::TextureHandle ToonHairDepth{};
        rhi::ResourceState ToonHairDepthState = rhi::ResourceState::Undefined;
        u32 ToonHairDepthBindless = rhi::Device::InvalidBindlessIndex;
        rhi::TextureHandle PrepassNormalRoughness{};
        rhi::ResourceState PrepassNormalRoughnessState = rhi::ResourceState::Undefined;
        u32 PrepassNormalRoughnessBindless = rhi::Device::InvalidBindlessIndex;
        std::array<rhi::TextureHandle, 2> ScreenReflection{};
        std::array<rhi::ResourceState, 2> ScreenReflectionStates{};
        std::array<u32, 2> ScreenReflectionBindless{
            rhi::Device::InvalidBindlessIndex,
            rhi::Device::InvalidBindlessIndex,
        };
        u32 ScreenReflectionWidth = 0;
        u32 ScreenReflectionHeight = 0;
        u32 DofColorBindless = rhi::Device::InvalidBindlessIndex;
        u32 MotionBlurColorBindless = rhi::Device::InvalidBindlessIndex;
        u32 SceneDepthBindless = rhi::Device::InvalidBindlessIndex;
        u32 ViewportDepthBindless = rhi::Device::InvalidBindlessIndex;
        BloomChainTargets BloomChain{};
        BloomChainTargets DiffusionChain{};
    };
    RenderTargetState Targets{};

    struct LookTextureState {
        rhi::TextureHandle ToonRampAtlasTexture{};
        rhi::TextureHandle ToonMatCapTexture{};
        rhi::TextureHandle ColorLutTexture{};
        u32 ToonRampAtlasBindless = rhi::Device::InvalidBindlessIndex;
        u32 ToonMatCapBindless = rhi::Device::InvalidBindlessIndex;
        u32 ColorLutBindless = rhi::Device::InvalidBindlessIndex;
        std::array<RenderToonRampRow, ToonRampRowCount> BakedToonRampRows{};
        core::Vec3 BakedToonCoolTint{0.78f, 0.84f, 1.0f};
        f32 BakedToonCoolBlend = 0.0f;
        u64 ToonRampBakeCount = 0;
        u64 UploadedLutRevision = 0;
        u32 UploadedLutSize = 0;
        rhi::TextureHandle TonyLutTexture{};
        u32 TonyLutBindless = rhi::Device::InvalidBindlessIndex;
        bool TonyLutAttempted = false;
    };
    LookTextureState LookTextures{};

    struct IblState {
        rhi::TextureHandle SkyCubeTexture{};
        rhi::TextureHandle IrradianceCubeTexture{};
        rhi::TextureHandle PrefilteredCubeTexture{};
        rhi::TextureHandle BrdfLutTexture{};
        u32 SkyCubeBindless = rhi::Device::InvalidBindlessIndex;
        u32 IrradianceCubeBindless = rhi::Device::InvalidBindlessIndex;
        u32 PrefilteredCubeBindless = rhi::Device::InvalidBindlessIndex;
        u32 BrdfLutBindless = rhi::Device::InvalidBindlessIndex;
        bool BrdfLutBaked = false;
        bool IblDirty = true;
        core::Vec3 BakedSunDirection{0.0f, 1.0f, 0.0f};
        core::Vec3 BakedZenith{-1.0f, -1.0f, -1.0f};
        core::Vec3 BakedHorizon{-1.0f, -1.0f, -1.0f};
        core::Vec3 BakedGround{-1.0f, -1.0f, -1.0f};
        u32 BakedSkyTexture = rhi::Device::InvalidBindlessIndex;
        f32 BakedSkyYawRadians = 0.0f;
        u32 BakedSampleCount = 0;
        SkyCubeSizes CubeSizes{};
    };
    IblState Ibl{};

    struct ShadowState {
        u32 ShadowMapResolution = 2048;
        rhi::TextureHandle ShadowArrayTexture{};
        u32 ShadowArrayBindless = rhi::Device::InvalidBindlessIndex;
        rhi::ResourceState ShadowArrayState = rhi::ResourceState::Undefined;
        std::array<f32, 4> LastCascadeSplits{12.0f, 28.0f, 55.0f, 85.0f};
        rhi::TextureHandle LocalShadowAtlasTexture{};
        u32 LocalShadowAtlasBindless = rhi::Device::InvalidBindlessIndex;
        u32 LocalShadowAtlasResolution = 0;
        rhi::ResourceState LocalShadowAtlasState = rhi::ResourceState::Undefined;
        RingStorageBuffer<FrameRingSlots> LocalShadowRing;
        std::vector<LocalShadowCandidate> ShadowCandidates;
        std::vector<LocalShadowTile> ShadowTiles;
        std::vector<GpuLocalShadow> CpuLocalShadows;
        std::vector<LocalShadowView> LocalShadowViews;
    };
    ShadowState Shadows{};

    struct FrameBufferState {
        std::array<rhi::BufferHandle, FrameRingSlots> GlobalsBuffers{};
        std::array<u32, FrameRingSlots> GlobalsBindless{
            rhi::Device::InvalidBindlessIndex,
            rhi::Device::InvalidBindlessIndex,
        };
        std::array<rhi::BufferHandle, FrameRingSlots> InstanceBuffers{};
        std::array<u32, FrameRingSlots> InstanceBindless{
            rhi::Device::InvalidBindlessIndex,
            rhi::Device::InvalidBindlessIndex,
        };
        std::array<rhi::BufferHandle, FrameRingSlots> IndirectBuffers{};
        std::array<u32, FrameRingSlots> IndirectBindless{
            rhi::Device::InvalidBindlessIndex,
            rhi::Device::InvalidBindlessIndex,
        };
        std::array<rhi::BufferHandle, FrameRingSlots> DrawCountBuffers{};
        std::array<u32, FrameRingSlots> DrawCountBindless{
            rhi::Device::InvalidBindlessIndex,
            rhi::Device::InvalidBindlessIndex,
        };
        std::array<rhi::BufferHandle, FrameRingSlots> BonePaletteBuffers{};
        std::array<u32, FrameRingSlots> BonePaletteBindless{
            rhi::Device::InvalidBindlessIndex,
            rhi::Device::InvalidBindlessIndex,
        };
        std::array<rhi::BufferHandle, FrameRingSlots> ActiveMorphBuffers{};
        std::array<u32, FrameRingSlots> ActiveMorphBindless{
            rhi::Device::InvalidBindlessIndex,
            rhi::Device::InvalidBindlessIndex,
        };
        usize InstanceCapacity = 0;
        usize BonePaletteCapacity = 0;
        usize ActiveMorphCapacity = 0;
        RingStorageBuffer<FrameRingSlots> ToneCurveRing;
    };
    FrameBufferState FrameBuffers{};

    struct LightClusterState {
        LightClusterGrid ClusterGrid{};
        LightClusterResult ClusterScratch{};
        std::vector<GpuLocalLight> CpuLocalLights;
        std::vector<LightClusterSphere> CpuLightSpheres;
        RingStorageBuffer<FrameRingSlots> LocalLightRing;
        RingStorageBuffer<FrameRingSlots> ClusterGridRing;
        RingStorageBuffer<FrameRingSlots> ClusterIndexRing;
        LightClusterStats LastClusterStats{};
        u32 LastToonKeyLightIndex = 0xFFFFFFFFu;
    };
    LightClusterState LightClusters{};

    struct DecalState {
        LightClusterResult ClusterScratch{};
        std::vector<GpuDecal> CpuDecals;
        std::vector<LightClusterSphere> CpuSpheres;
        RingStorageBuffer<FrameRingSlots> DecalRing;
        RingStorageBuffer<FrameRingSlots> ClusterGridRing;
        RingStorageBuffer<FrameRingSlots> ClusterIndexRing;
    };
    DecalState Decals{};

    struct VolumetricFogState {
        std::array<rhi::BufferHandle, 2> FogScatter{};
        std::array<u32, 2> FogScatterBindless{rhi::Device::InvalidBindlessIndex, rhi::Device::InvalidBindlessIndex};
        std::array<rhi::ResourceState, 2> FogScatterStates{
            rhi::ResourceState::Undefined,
            rhi::ResourceState::Undefined
        };
        rhi::BufferHandle FogIntegrated{};
        u32 FogIntegratedBindless = rhi::Device::InvalidBindlessIndex;
        rhi::ResourceState FogIntegratedState = rhi::ResourceState::Undefined;
        rhi::BufferHandle FogRaw{};
        u32 FogRawBindless = rhi::Device::InvalidBindlessIndex;
        rhi::ResourceState FogRawState = rhi::ResourceState::Undefined;
        usize FogVolumeCells = 0;
        RingStorageBuffer<FrameRingSlots> FogParamsRing;
        GpuFogParams CpuFogParams{};
        std::vector<LocalShadowCandidate> BeamCandidates;
        u32 FogCurrentIndex = 0;
        bool FogActive = false;
        bool FogHistoryValid = false;
        std::vector<f32> FogLightSignature;
        core::Vec4 FogHistoryDepthParams{0.0f, 0.0f, 0.0f, 0.0f};
        std::array<u32, 3> FogHistoryGrid{0u, 0u, 0u};
    };
    VolumetricFogState VolumetricFog{};

    struct ProbeGiBuffer {
        rhi::BufferHandle Buffer{};
        u32 Bindless = rhi::Device::InvalidBindlessIndex;
        rhi::ResourceState State = rhi::ResourceState::Undefined;
        usize SizeBytes = 0;
    };
    struct GiMeshSlice {
        u32 FirstIndex = 0;
        u32 IndexCount = 0;
        i32 BaseVertex = 0;

        auto operator<=>(const GiMeshSlice&) const = default;
    };
    struct GiVolumeKey {
        u64 EntityId = 0;
        std::array<f64, 3> WorldPosition{};
        core::Vec3 HalfExtentsM{0.0f};
        f32 ProbeSpacingM = 0.0f;

        bool operator==(const GiVolumeKey&) const = default;
    };
    struct ProbeGiState {
        ProbeGiBuffer Irradiance{};
        ProbeGiBuffer Distance{};
        ProbeGiBuffer ProbeStates{};
        ProbeGiBuffer Rays{};
        RingStorageBuffer<FrameRingSlots> VolumeRing;
        std::vector<GpuGiVolume> CpuVolumes;
        std::vector<GiVolumeKey> LayoutKeys;
        bool ResetProbes = false;
        u32 TotalProbes = 0;
        GiProbeUpdateRange Update{};
        u32 RaysPerProbe = 0;
        bool Active = false;
        std::map<GiMeshSlice, rhi::AccelerationStructureHandle> BottomLevels;
        std::vector<rhi::AccelerationStructureHandle> PendingBottomLevelBuilds;
        u64 GeometryRevision = 0;
        rhi::AccelerationStructureHandle TopLevel{};
        u32 TopLevelCapacity = 0;
        std::vector<rhi::AccelerationStructureInstance> Instances;
    };
    ProbeGiState ProbeGi{};

    struct AutoExposureState {
        rhi::BufferHandle LuminanceHistogramBuffer{};
        rhi::BufferHandle ExposureStateBuffer{};
        u32 HistogramBindless = rhi::Device::InvalidBindlessIndex;
        u32 ExposureBindless = rhi::Device::InvalidBindlessIndex;
        bool ExposureInitialized = false;
    };
    AutoExposureState AutoExposure{};

    struct OverlayState {
        std::array<rhi::BufferHandle, FrameRingSlots> DebugLineBuffers{};
        usize DebugLineVertexCapacity = InitialMaxDebugLineVertices;
        std::array<rhi::BufferHandle, FrameRingSlots> OverlayVertexBuffers{};
        std::array<rhi::BufferHandle, FrameRingSlots> OverlayIndexBuffers{};
        usize OverlayVertexCapacity = 0;
        usize OverlayIndexCapacity = 0;
        std::array<core::UiDrawList, 2> PendingLayers{};
        core::UiDrawList PendingOverlay{};
        usize PendingGameCommandCount = 0;
        std::array<core::Vec2, 2> PendingDisplaySizes{};
        std::vector<core::UiDrawCommand> ActiveOverlayCommands;
        usize ActiveGameCommandCount = 0;
        std::array<core::Vec2, 2> ActiveDisplaySizes{};
        struct UiTexture {
            rhi::TextureHandle Texture{};
            u32 BindlessIndex = rhi::Device::InvalidBindlessIndex;
            usize SizeBytes = 0;
        };
        std::vector<UiTexture> UiTextures;
        struct UiImage {
            asset::TextureLease Lease{};
            std::optional<UiImageTextureInfo> Info;
            bool Failed = false;
        };
        std::map<std::string, UiImage, std::less<>> UiImages;
    };
    OverlayState Overlay{};

    struct CameraHistoryState {
        core::WorldPosition64 PreviousCameraOrigin{0.0, 1.6, 3.6};
        core::Mat4 PreviousUnjitteredViewProj{1.0f};
        bool HasPreviousCamera = false;
        u64 LastCameraCutKey = 0;
        u64 TemporalSequenceStart = 0;
        u64 CameraCuts = 0;
    };
    CameraHistoryState CameraHistory{};

    [[nodiscard]] u64 TemporalFrame() const noexcept {
        return RenderedFrames - CameraHistory.TemporalSequenceStart;
    }

    void ApplyCameraCutIfNeeded() {
        const u64 Key = ActiveScene.CameraCutKey;
        if (Key == CameraHistory.LastCameraCutKey) {
            return;
        }
        CameraHistory.LastCameraCutKey = Key;
        if (RenderedFrames > 0) {
            ++CameraHistory.CameraCuts;
        }
        CameraHistory.HasPreviousCamera = false;
        Targets.TaaHistoryValid = false;
        VolumetricFog.FogHistoryValid = false;
        AutoExposure.ExposureInitialized = false;
        CameraHistory.TemporalSequenceStart = RenderedFrames;
    }

    RenderScene ActiveScene{};
    RenderFrameStats LastStats{};
    u64 RenderedFrames = 0;
    bool LastFrameCaptured = false;
    bool Initialized = false;

    void UnregisterAndDestroyTexture(rhi::TextureHandle& Texture, u32& BindlessSlot) {
        if (BindlessSlot != rhi::Device::InvalidBindlessIndex) {
            RhiDevice.UnregisterBindlessTexture(BindlessSlot);
            BindlessSlot = rhi::Device::InvalidBindlessIndex;
        }
        if (Texture.IsValid()) {
            RhiDevice.DestroyTexture(Texture);
            Texture = {};
        }
    }

    void DestroyBloomChain(BloomChainTargets& Chain) {
        for (u32 Index = 0; Index < MaxBloomMips; ++Index) {
            UnregisterAndDestroyTexture(Chain.Down[Index], Chain.DownBindless[Index]);
            UnregisterAndDestroyTexture(Chain.Up[Index], Chain.UpBindless[Index]);
            Chain.DownStates[Index] = rhi::ResourceState::Undefined;
            Chain.UpStates[Index] = rhi::ResourceState::Undefined;
        }
        Chain.MipCount = 0;
    }

    void CreateBloomChain(BloomChainTargets& Chain, std::string_view DebugPrefix, u32 ViewWidth, u32 ViewHeight);

    void StoreBloomChainStates(BloomChainTargets& Chain, const BloomChainFrame& Frame) {
        for (u32 Level = 0; Level < Frame.LevelsUsed; ++Level) {
            Chain.DownStates[Level] = Graph.GetFinalTextureState(Frame.Down[Level]);
            Chain.UpStates[Level] = Graph.GetFinalTextureState(Frame.Up[Level]);
        }
    }

    [[nodiscard]] bool ReplaceLutTexture(
        rhi::TextureHandle& Texture,
        u32& BindlessSlot,
        u32 Width,
        u32 Height,
        const std::vector<u8>& PixelsRgba8,
        const char* DebugName
    );

    void UpdateToonRampAtlas(const RenderToonSettings& Toon);

    void EnsureToonMatCap();

    void EnsureTonyLut();

    [[nodiscard]] const CustomSurfacePipelineSet* ResolveCustomSurfacePipelines(std::string_view CustomShaderPath);
    void DestroyCustomSurfacePipelines();

    void UpdateColorLut(const RenderColorGradingSettings& Grading);

    [[nodiscard]] bool EnsureDebugLineBufferCapacity(usize NeededVertices);

    [[nodiscard]] bool EnsureOverlayBufferCapacity(usize NeededVertices, usize NeededIndices);

    [[nodiscard]] bool EnsureInstanceAndIndirectCapacity(usize NeededInstances);

    [[nodiscard]] bool EnsureBonePaletteCapacity(usize NeededMatrices);

    [[nodiscard]] bool EnsureActiveMorphCapacity(usize NeededChannels);

    [[nodiscard]] bool EnsureLocalShadowAtlas(u32 Resolution);

    [[nodiscard]] bool IsLightSphereInFrustum(u32 Index, const CameraData& Camera) const {
        const f32 HalfFovSlopeY = std::tan(Camera.FovYRadians * 0.5f);
        const f32 HalfFovSlopeX = HalfFovSlopeY * ((Camera.AspectRatio > 1.0e-4f) ? Camera.AspectRatio : 1.0f);
        const f32 SecantX = std::sqrt(1.0f + (HalfFovSlopeX * HalfFovSlopeX));
        const f32 SecantY = std::sqrt(1.0f + (HalfFovSlopeY * HalfFovSlopeY));
        const LightClusterSphere& Sphere = LightClusters.CpuLightSpheres[Index];
        const f32 Depth = -Sphere.ViewCenter.z;
        return !(
            Depth + Sphere.Radius < Camera.NearPlane || Depth - Sphere.Radius > Camera.FarPlane ||
            std::abs(Sphere.ViewCenter.x) - (HalfFovSlopeX * Depth) > Sphere.Radius * SecantX ||
            std::abs(Sphere.ViewCenter.y) - (HalfFovSlopeY * Depth) > Sphere.Radius * SecantY
        );
    }

    void MarkBeamLights(const CameraData& Camera);

    [[nodiscard]] bool EnsureFogVolume(usize Cells);

    [[nodiscard]] f32 FogLightChange(const RenderVolumetricSettings& Fog);

    [[nodiscard]] bool PrepareVolumetrics(const CameraData& Camera, u32 RingSlot, u32 ViewW, u32 ViewH);

    [[nodiscard]] bool PrepareLocalShadows(const CameraData& Camera);

    [[nodiscard]] static core::Mat4 BuildLocalShadowViewProj(
        const RenderLocalLight& Light,
        const GpuLocalLight& Gpu,
        const LocalShadowTile& Tile
    );

    [[nodiscard]] bool PrepareLocalLights(const CameraData& Camera, u32 RingSlot, GpuSceneGlobals& Globals);
    [[nodiscard]] bool PrepareDecals(const CameraData& Camera, u32 RingSlot, GpuSceneGlobals& Globals);

    [[nodiscard]] bool PrepareParticles(const CameraData& Camera, u32 RingSlot);
    void ReadParticleLiveCounts(u32 RingSlot);
    [[nodiscard]] bool LayOutParticleSlots();
    [[nodiscard]] bool EnsureParticleBuffers(u32 SlotCapacity, u32 SortCount);
    [[nodiscard]] bool EnsureParticleRibbonBuffer();
    void BuildParticleEmitters(const CameraData& Camera, bool Simulate, u32 RingSlot);
    [[nodiscard]] u32 ResolveParticleTexture(const std::string& TexturePath);
    [[nodiscard]] core::Vec4 MakeCookieRightAndTexture(const RenderLocalLight& Light, const core::Vec3& Direction);
    [[nodiscard]] f32 ResolveLightTextureSlot(const std::string& TexturePath);

    [[nodiscard]] bool EnsureShadowMapArray(u32 DesiredResolution);

    void DestroyViewportTargets();
    void CreateViewportPrepassTargets(u32 NewViewW, u32 NewViewH);
    [[nodiscard]] bool RecreateViewportTargets(u32 NewViewW, u32 NewViewH);

    [[nodiscard]] bool RecreateRenderTargets(u32 NewWidth, u32 NewHeight);

    void BakeIblEnvironmentIfNeeded(const core::Vec3& SafeSunDirection, const RenderEnvironmentSettings& Environment);
    void DestroyReflectionProbeTextures();
    [[nodiscard]] bool EnsureReflectionProbeTargets(u32 Resolution);

    [[nodiscard]] bool EnsureReflectionProbeSlotTextures(ReflectionProbeSlot& Slot);

    void UpdateReflectionProbeContentRevision(const core::Vec3& SafeSun);

    void PrepareReflectionProbes(
        const CameraData& Camera,
        u32 RingSlot,
        const core::Vec3& SafeSun,
        GpuSceneGlobals& Globals
    );

    void PlanReflectionProbeCapture(const CameraData& Camera, u32 SlotIndex, const core::Vec3& Center);

    void UploadReflectionProbeFaceGlobals(u32 RingSlot, const GpuSceneGlobals& MainGlobals);

    [[nodiscard]] bool EnsureGpuStorageBuffer(
        rhi::BufferHandle& Buffer,
        u32& Bindless,
        usize SizeBytes,
        const char* Name
    );

    struct FrameState {
        bool DoCapture{false};
        u32 DepthLineVertexCount{0};
        u32 OverlayLineVertexCount{0};
        std::vector<DebugLineGpuVertex> DepthVertices{};
        std::vector<DebugLineGpuVertex> OverlayVertices{};
        bool HasDebugLines{false};
        bool HasOverlay{false};
        core::Vec3 SafeSun{0.0f, 1.0f, 0.0f};
        u32 PbrInstanceCount{0};
        u32 TotalPbrTriangles{0};
        bool HasDoubleSidedInstances{false};
        std::vector<GpuInstanceData> CpuInstances{};
        std::vector<GpuActiveMorphChannel> CpuActiveMorphs{};
        std::vector<TransparentDrawItem> TransparentDraws{};
        std::vector<CustomOpaqueDrawItem> CustomOpaqueDraws{};
        std::vector<TransparentRun> TransparentRuns{};
        std::vector<TransparentDrawItem> SeeThroughDraws{};
        std::vector<SelectedOutlineDrawItem> SelectedDraws{};
        u32 ToonInstanceCount{0};
        u32 OutlineInstanceCount{0};
        u32 HairStencilInstanceCount{0};
        bool RunDepthPrepass{false};
        bool RunHairDepth{false};
        bool RunOcclusionCulling{false};
        bool RunSeeThrough{false};
        bool RunScreenOcclusion{false};
        bool RunScreenReflections{false};
        core::Vec2 ScreenJitterNdc{0.0f, 0.0f};
        RenderToonSettings ToonConfig{};
        u32 RingSlot{0};
        u32 ViewW{0};
        u32 ViewH{0};
        CameraData Camera{};
        rhi::BufferHandle ActiveLineBuffer{};
        rhi::BufferHandle ActiveOverlayVb{};
        rhi::BufferHandle ActiveOverlayIb{};
        u32 ActiveCascadeCount{0};
        std::array<core::Mat4, 4> CascadeMatrices{};
        core::Mat4 UnjitteredViewProj{1.0f};
        RenderGraphTextureHandle RenderGraphSceneColor{};
        RenderGraphTextureHandle RenderGraphSceneDepth{};
        RenderGraphBufferHandle RenderGraphReadback{};
        RenderGraphTextureHandle RenderGraphViewportColor{};
        RenderGraphTextureHandle RenderGraphViewportDepth{};
        bool HasSelectionOutline{false};
        RenderGraphBufferHandle RenderGraphGlobals{};
        RenderGraphBufferHandle RenderGraphParticleState{};
        RenderGraphBufferHandle RenderGraphParticleEmitters{};
        RenderGraphBufferHandle RenderGraphParticleSprites{};
        RenderGraphBufferHandle RenderGraphParticleSortPairs{};
        RenderGraphBufferHandle RenderGraphParticleRibbons{};
        RenderGraphBufferHandle RenderGraphParticleStats{};
        RenderGraphBufferHandle RenderGraphInstances{};
        RenderGraphBufferHandle RenderGraphMaterials{};
        RenderGraphBufferHandle RenderGraphSkinVertex{};
        RenderGraphBufferHandle RenderGraphBones{};
        RenderGraphBufferHandle RenderGraphMorphDeltas{};
        RenderGraphBufferHandle RenderGraphActiveMorphs{};
        RenderGraphTextureHandle RenderGraphHdrColor{};
        RenderGraphTextureHandle RenderGraphVelocity{};
        RenderGraphTextureHandle RenderGraphShadowArray{};
        RenderGraphTextureHandle RenderGraphLocalShadowAtlas{};
        RenderGraphTextureHandle RenderGraphLdrTemporary{};
        RenderGraphTextureHandle RenderGraphSelectionMask{};
        RenderGraphTextureHandle RenderGraphParticleReactive{};
        RenderGraphTextureHandle RenderGraphParticleRefractionShift{};
        RenderGraphTextureHandle RenderGraphRefractedHdr{};
        RenderGraphTextureHandle RenderGraphPrepassDepth{};
        RenderGraphTextureHandle RenderGraphToonHairDepth{};
        std::array<RenderGraphTextureHandle, 2> RenderGraphScreenOcclusion{};
        RenderGraphTextureHandle RenderGraphPrepassNormalRoughness{};
        std::array<RenderGraphTextureHandle, 2> RenderGraphScreenReflection{};
        RenderGraphTextureHandle RenderGraphTaaPrevious{};
        RenderGraphTextureHandle RenderGraphDofColor{};
        RenderGraphTextureHandle RenderGraphMotionBlurColor{};
        BloomChainFrame BloomFrame{};
        BloomChainFrame DiffusionFrame{};
        RenderGraphBufferHandle RenderGraphIndirect{};
        RenderGraphBufferHandle RenderGraphCounts{};
        RenderGraphBufferHandle RenderGraphExtraVertex{};
        RenderGraphBufferHandle RenderGraphHistogram{};
        RenderGraphBufferHandle RenderGraphExposure{};
        u32 IndirectSliceCapacity{0};
        std::vector<LocalShadowView> FrameLocalShadowViews{};
        bool GpuCullOn{false};
        RenderGraphTextureHandle RenderGraphResolvedHdr{};
        u32 ResolvedHdrBindless{0};
        AntiAliasingMode AaMode{};
        RenderPostProcessSettings PostConfig{};
        bool RawVisualizationMode{false};
        RenderGraphBufferHandle RenderGraphOcclusionVisibility{};
        RenderGraphBufferHandle RenderGraphDepthPyramid{};
        RenderGraphTextureHandle RenderGraphProbeFaceColor{};
        RenderGraphTextureHandle RenderGraphProbeFaceVelocity{};
        RenderGraphTextureHandle RenderGraphProbeFaceDepth{};
        RenderGraphTextureHandle RenderGraphProbeCaptureCube{};
        RenderGraphTextureHandle RenderGraphProbeSourceCube{};
        RenderGraphTextureHandle RenderGraphProbeIrradiance{};
        RenderGraphTextureHandle RenderGraphProbePrefiltered{};
        RenderGraphBufferHandle RenderGraphGiIrradiance{};
        RenderGraphBufferHandle RenderGraphGiDistance{};
        RenderGraphBufferHandle RenderGraphGiProbeStates{};
        RenderGraphBufferHandle RenderGraphGiRays{};
        RenderGraphBufferHandle RenderGraphGiVolumes{};
    };

    void AppendObjectInstances(
        FrameState& F,
        usize ObjectIndex,
        const core::WorldPosition64& EffectivePreviousCameraOrigin,
        const std::array<core::Vec4, 6>& PreparedFrustumPlanes,
        std::vector<GpuSubmeshDrawSlice>& SubmeshSlices
    );
    // AppendObjectInstances's steps.
    struct ActiveMorphRange {
        u32 Offset = 0u;
        u32 Count = 0u;
    };
    [[nodiscard]] bool ResolveObjectSlices(const RenderObject& Object, std::vector<GpuSubmeshDrawSlice>& SubmeshSlices);
    [[nodiscard]] ActiveMorphRange AppendObjectMorphChannels(
        FrameState& F,
        const RenderObject& Object,
        u32 MeshMorphTargetCount
    );
    void AppendSliceDrawItems(
        FrameState& F,
        const RenderObject& Object,
        const GpuSubmeshDrawSlice& Slice,
        const GpuInstanceData& Instance,
        u32 InstanceIndex,
        u64 TieKey,
        bool DrawSeeThrough,
        const std::array<core::Vec4, 6>& PreparedFrustumPlanes
    );
    void CreateSharedSamplers();
    [[nodiscard]] rhi::SamplerHandle EnsureMaterialSampler(u32 MaxAnisotropy);
    [[nodiscard]] bool CreateIblTextures();
    [[nodiscard]] bool CreateSkyCubes(const SkyCubeSizes& Sizes);
    [[nodiscard]] bool CreateFrameRingBuffers();
    [[nodiscard]] bool CreateAutoExposureBuffers();
    [[nodiscard]] core::Result<void> LoadShadersAndPipelines();

    void ResizeSwapchainTargetsIfNeeded();
    void ResizeViewportTargetsIfNeeded();
    void SetUpFrameView(FrameState& F);
    void BeginFrameGraph(FrameState& F);
    void AddFramePasses(FrameState& F);
    void StoreFinalResourceStates(const FrameState& F);

    [[nodiscard]] bool PreparePbrFrame(FrameState& F);
    [[nodiscard]] bool PrepareDebugLinesAndOverlay(FrameState& F);
    void UploadDebugLinesAndOverlay(FrameState& F);
    void UploadInstanceBuffers(const FrameState& F);
    void PopulateToonSceneGlobals(const FrameState& F, f32 PixelScale, GpuSceneGlobals& Globals) const;
    [[nodiscard]] bool UploadPbrFrameData(FrameState& F);
    void ImportPbrResources(FrameState& F);
    void AddCullPasses(FrameState& F);
    void AddShadowPasses(FrameState& F);

    void AddReflectionProbeCapturePasses(FrameState& F);

    void AddReflectionProbeFilterPasses(FrameState& F);

    void StoreReflectionProbeStates(const FrameState& F);

    void PrepareOcclusionCulling(FrameState& F);

    void AddOcclusionCullEarlyPass(FrameState& F);

    void AddOcclusionCullLatePasses(FrameState& F);
    void AddToonHairDepthPass(FrameState& F);
    void AddPrepassAndOcclusionPasses(FrameState& F);
    struct PrepassPipelineSet {
        rhi::GraphicsPipelineHandle SingleSided{};
        rhi::GraphicsPipelineHandle DoubleSided{};
        rhi::GraphicsPipelineHandle HairStencil{};
    };
    [[nodiscard]] PrepassPipelineSet SelectPrepassPipelines(const FrameState& F) const;
    void AddScreenReflectionPasses(FrameState& F);
    [[nodiscard]] bool EnsureScreenReflectionTargets(u32 Width, u32 Height);
    void DestroyScreenReflectionTargets();
    [[nodiscard]] bool PrepareProbeGi(FrameState& F, GpuSceneGlobals& Globals);
    [[nodiscard]] bool EnsureProbeGiBuffer(ProbeGiBuffer& Target, usize SizeBytes, const char* Name);
    [[nodiscard]] bool EnsureProbeGiTopLevel(u32 InstanceCount);
    [[nodiscard]] rhi::AccelerationStructureHandle FindOrCreateGiBottomLevel(const GiMeshSlice& Slice);
    void ReleaseProbeGiBottomLevels();
    void AddProbeGiPasses(FrameState& F);
    void AddOpaquePass(FrameState& F);
    void DrawWireframeOverlay(
        rhi::CommandList& PassCommand,
        PbrPushConstants Push,
        u32 RingSlot,
        u32 PbrInstanceCount,
        u32 IndirectSliceCapacity,
        bool IncludeOcclusionLateViews
    );
    void AddOutlineAndSeeThroughPasses(FrameState& F);
    void AddVolumetricFogPasses(FrameState& F);
    void OrderTransparentRuns(FrameState& F);
    void AddTransparentAndParticlePasses(FrameState& F);
    void AddParticleSimulatePass(FrameState& F);
    void AppendParticleMeshInstances(FrameState& F);
    void HideIdleParticleMeshInstances(FrameState& F);
    void AddParticleStepPasses(FrameState& F);
    [[nodiscard]] ParticleSimulatePushConstants MakeParticleSimulatePush(const FrameState& F) const;
    void AddTransparentSurfacePass(FrameState& F, const std::vector<TransparentDrawItem>& Draws);
    void AddParticleRefractionPass(FrameState& F);
    void AddParticleDrawPass(FrameState& F, u32 Run, bool FirstParticlePass);
    void AddTaaAndDofPasses(FrameState& F);
    void AddMotionBlurPass(FrameState& F);
    void AddExposureAndBloomPasses(FrameState& F);
    void AddBloomChainPasses(
        FrameState& F,
        const BloomChainTargets& Chain,
        BloomChainFrame& Frame,
        const BloomChainRun& Run
    );
    void AddToneMapPasses(FrameState& F);
    void AddSelectionOutlinePass(FrameState& F);
    void AddDebugLinePass(FrameState& F);
    void MergeUiDrawLayers();
    // The 2D draw lists: the game UI onto the game image, then the Editor over the window.
    void AddOverlayCompositionPass(FrameState& F);
    void DrawUiCommands(
        rhi::CommandList& PassCommand,
        std::span<const core::UiDrawCommand> Commands,
        core::Vec2 DisplaySize,
        u32 OutW,
        u32 OutH,
        u64 UploadedIndexCount
    );
    void DeclarePbrGeometryReads(const FrameState& F, RenderGraph::PassBuilder& Builder) const;
};

}  // namespace plana::render
