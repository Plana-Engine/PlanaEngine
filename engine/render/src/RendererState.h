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
#include "plana/asset/AssetFormat.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/platform/FileSystem.h"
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
#include "plana/rhi/ShaderCompiler.h"

namespace plana::render {

// GpuInstanceData::Flags carries an override shading model in InstanceOverrideModelMask bits. A new shading model
// past the mask needs more bits there (and in PbrCommon.slang) before it can be overridden per instance.
static_assert(static_cast<u32>(asset::ShadingModelId::Toon) <= interop::InstanceOverrideModelMask);
static_assert(static_cast<u32>(RenderShadingModelOverride::Toon) - 1u <= interop::InstanceOverrideModelMask);

// Visualization modes that show data rather than a lit image. Lit, the tinted CsmCascades and the two lighting modes
// (lighting on gray surfaces) keep exposure and the post chain.
// Trace resolution and ray steps of a screen-space reflection quality level.
struct ScreenReflectionTraceShape {
    // Trace target size = view size / ResolutionDivisor.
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

// GpuFogParams.Flags bits above the beam method (keep in sync with Volumetrics.slang).
inline constexpr u32 FogFlagXyJitter = 1u << 2u;
// A frame whose lights' fog in-scatter changed by more than this fraction drops the froxel history.
// Smooth fades and sweeps stay well below it per frame and keep the temporal accumulation.
inline constexpr f32 FogLightResetThreshold = 0.1f;

// The upsample chain sums mip i with weight Scatter^i, so the diffusion result is rescaled to an average-preserving
// glow before tone mapping lightens toward it.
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
    constexpr f32 Lambda = 0.65f;

    std::array<f32, 4> Splits{MaxDistance, MaxDistance, MaxDistance, MaxDistance};
    for (u32 Index = 0; Index < OutCascadeCount; ++Index) {
        const f32 Ratio = static_cast<f32>(Index + 1u) / static_cast<f32>(OutCascadeCount);
        const f32 LogSplit = NearDistance * std::pow(MaxDistance / NearDistance, Ratio);
        const f32 UniformSplit = NearDistance + (MaxDistance - NearDistance) * Ratio;
        Splits[Index] = UniformSplit + (LogSplit - UniformSplit) * Lambda;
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
    const glm::dmat3 LightRotationD(LightBasis);
    const glm::dvec3 CameraOriginD(Camera.WorldOrigin.X, Camera.WorldOrigin.Y, Camera.WorldOrigin.Z);
    const glm::dvec3 LightCameraOriginD = LightRotationD * CameraOriginD;
    const f64 AnchoredLightZ = std::floor(LightCameraOriginD.z / 64.0 + 0.5) * 64.0;
    const f32 HalfDepth = MaxDistance + 160.0f;

    f32 PreviousSplit = NearDistance;
    for (u32 CascadeIndex = 0; CascadeIndex < OutCascadeCount; ++CascadeIndex) {
        const f32 CurrentSplit = Splits[CascadeIndex];
        // PbrLit selects cascades by radial ViewDistance = length(CameraRelativePosition), so pull SliceNear back
        // by CornerDiagonalRatio to cover off-axis frustum corners cleanly.
        const f32 SliceNear = std::min(PreviousSplit / CornerDiagonalRatio, CurrentSplit * 0.95f);
        const f32 SliceFar = CurrentSplit;
        const f32 NearR2 = SliceNear * SliceNear * HalfFovSlopeSquaredSum;
        const f32 FarR2 = SliceFar * SliceFar * HalfFovSlopeSquaredSum;

        // Rotation- and translation-invariant frustum slice circumsphere in view space.
        const f32 SpanZ = std::max(SliceFar - SliceNear, 1e-3f);
        const f32 ZCenter =
            std::clamp(0.5f * (SliceNear + SliceFar) + (FarR2 - NearR2) / (2.0f * SpanZ), SliceNear, SliceFar);
        const f32 DistanceNearSquared = (ZCenter - SliceNear) * (ZCenter - SliceNear) + NearR2;
        const f32 DistanceFarSquared = (SliceFar - ZCenter) * (SliceFar - ZCenter) + FarR2;
        f32 Radius = std::max(0.5f, std::sqrt(std::max(DistanceNearSquared, DistanceFarSquared)));
        Radius = std::ceil(Radius * 16.0f) / 16.0f;

        // Snap cascade center in 64-bit world light space to exact shadow texel increments while
        // keeping light-space Z locked to CameraOriginD so camera rotation causes zero shadow swim.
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

inline std::filesystem::path ResolveShaderDirectory(const std::string& ConfiguredDirectory) {
    std::error_code Ec;
    if (!ConfiguredDirectory.empty()) {
        const std::filesystem::path Direct(ConfiguredDirectory);
        if (std::filesystem::exists(Direct / "PbrLit.slang", Ec)) {
            return Direct;
        }
    }

    const std::filesystem::path ExecutableDirectory(platform::VirtualFileSystem::GetExecutableDirectory());
    const std::filesystem::path Cwd = std::filesystem::current_path(Ec);
    const std::array<std::filesystem::path, 5> Candidates = {
#if defined(PLANA_SHADER_SOURCE_DIR)
        std::filesystem::path(PLANA_SHADER_SOURCE_DIR),
#else
        Cwd / "engine" / "render" / "shaders",
#endif
        Cwd / "engine" / "render" / "shaders",
        ExecutableDirectory / "shaders",
        Cwd / "shaders",
        Cwd.parent_path() / "shaders",
    };

    for (const auto& Directory : Candidates) {
        if (!Directory.empty() && std::filesystem::exists(Directory / "PbrCommon.slang", Ec)) {
            return Directory;
        }
    }
    return {};
}

// CPU-written storage buffer per frame-ring slot, registered as a Bindless StorageBuffer. Grows (with WaitIdle)
// when a frame needs more bytes.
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

    // Forgets the handles without destroying them (after the device itself shut down).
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
    static constexpr u32 ToonMatCapDimension = 128;
    static constexpr usize InitialMaxDebugLineVertices = 16384;
    static constexpr usize InitialMaxInstances = 4096;
    static constexpr usize InitialOverlayVertices = 16384;
    static constexpr usize InitialOverlayIndices = 32768;
    static constexpr u32 SkyCubeDimension = 128;
    static constexpr u32 SkyCubeMips = 4;
    static constexpr u32 IrradianceCubeDimension = 32;
    static constexpr u32 PrefilterCubeDimension = 64;
    static constexpr u32 PrefilterCubeMips = 5;
    static constexpr u32 BrdfLutDimension = 128;

    RendererConfig Config{};
    asset::AssetManager* Assets = nullptr;
    rhi::Device RhiDevice;
    rhi::ShaderCompiler Compiler;
    // Shader + pipeline recipes (RendererPipelines.h) and what they produced.
    PipelineRegistry PipelineRecipes;
    ShaderCompileEnvironment ShaderEnvironment;
    RendererShaders Shaders;
    RendererPipelines Pipelines;
    // Shader Hot Reload bookkeeping (Inspect()["shader_hot_reload"]).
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

    // One Dual-Kawase mip chain at half resolution and below. The bloom chain is created with the viewport targets;
    // the diffusion chain (unthresholded glow) is created the first frame a profile turns diffusion on.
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

    // Render graph handles of one bloom chain for the current frame; Result is invalid when the chain did not run.
    struct BloomChainFrame {
        std::array<RenderGraphTextureHandle, MaxBloomMips> Down{};
        std::array<RenderGraphTextureHandle, MaxBloomMips> Up{};
        u32 LevelsUsed{0};
        RenderGraphTextureHandle Result{};
        u32 ResultBindless{rhi::Device::InvalidBindlessIndex};
    };

    // Settings of one chain run: Threshold 0 keeps every pixel (diffusion), the bloom chain keeps highlights only.
    struct BloomChainRun {
        std::string_view PassPrefix;
        f32 Threshold = 0.0f;
        f32 SoftKnee = 0.0f;
        f32 Scatter = 0.0f;
        u32 MipCount = 0;
    };

    // Reflection probes (ReflectionProbePlan.h, ReflectionProbes.slang). At most one probe is captured per frame:
    // six faces rendered into the scratch targets (static geometry + sky, lit like the main view), copied into
    // CaptureCube, box-filtered into SourceCube's mips, then filtered into the probe slot's own irradiance and GGX
    // prefiltered cubes with the IBL bake pipeline.
    static constexpr u32 ProbeCaptureDimension = 128;
    static constexpr u32 ProbeSourceMips = 4;
    // Frames the scene content must stay unchanged (no asset uploads, same sky and lights) before a capture.
    static constexpr u32 ProbeQuietFramesBeforeCapture = 3;
    static constexpr u32 ProbeMaxFramesBetweenCaptures = 30;
    struct ReflectionProbeSlot {
        rhi::TextureHandle Irradiance{};
        rhi::TextureHandle Prefiltered{};
        u32 IrradianceBindless = rhi::Device::InvalidBindlessIndex;
        u32 PrefilteredBindless = rhi::Device::InvalidBindlessIndex;
        rhi::ResourceState IrradianceState = rhi::ResourceState::Undefined;
        rhi::ResourceState PrefilteredState = rhi::ResourceState::Undefined;
        // Capture key of the cubemaps' contents (0 = never captured).
        u64 CapturedKey = 0;
    };
    struct ReflectionProbeCapturePlan {
        bool Active = false;
        u32 SlotIndex = 0;
        // Camera-relative capture point, and the face projection's near plane, far plane and tan(half FOV).
        core::Vec3 Center{0.0f, 0.0f, 0.0f};
        core::Vec3 NearFarTangent{0.05f, 100.0f, 1.0f};
        // Camera-relative view-projection of each face (culling and drawing) and the same without the probe
        // translation (cube texel direction -> face image, for the copy).
        std::array<core::Mat4, ReflectionProbeFaceCount> FaceViewProj{};
        std::array<core::Mat4, ReflectionProbeFaceCount> FaceRotationViewProj{};
    };
    struct ReflectionProbeState {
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
        // Frames since the last capture; a scene that never settles (moving sun) still recaptures this often.
        u32 FramesSinceCapture = 0;
        u32 CapturesDone = 0;
        ReflectionProbeCapturePlan Capture{};
    };
    ReflectionProbeState Probes{};

    // Samplers
    rhi::SamplerHandle MaterialAnisotropySampler{};
    rhi::SamplerHandle LinearClampSampler{};
    rhi::SamplerHandle NearestClampSampler{};
    rhi::SamplerHandle ShadowCompareSampler{};

    u64 SelectedEntityId = 0;

    // Two-phase depth pyramid occlusion culling (OcclusionCulling.slang): per-instance visibility from the last late
    // phase, the depth pyramid of this frame's prepass depth (one float buffer), per-frame params and readable
    // counters.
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
        // depth pyramid level layout of this frame (level 0 = half the prepass size, rounded up).
        u32 LevelCount = 0;
        std::array<u32, MaxDepthPyramidLevels> LevelOffsets{};
        std::array<std::array<u32, 2>, MaxDepthPyramidLevels> LevelSizes{};
        // Counters of the frame that last used this ring slot (two frames back).
        u32 LastOccluded = 0;
        u32 LastLateDrawn = 0;
    };
    OcclusionCullState Occlusion{};

    // One tile of the local light shadow atlas (LocalShadowAtlas.h): one depth tile per shadowed spot, six per
    // shadowed point light, rendered every frame.
    struct LocalShadowView {
        core::Mat4 ViewProj{1.0f};
        u32 X = 0;
        u32 Y = 0;
        u32 Size = 0;
    };

    // GPU particles (ParticleSimulate.slang, Particles.slang): MaxParticles persistent slots per emitter key, this
    // frame's emitters, the sprite draw list with its sort pairs, and the live counts read back from the GPU.
    struct ParticleSlotRange {
        u32 Offset = 0;
        u32 Capacity = 0;
        // Next slot a spawn writes (the oldest particle once the range is full).
        u32 SpawnCursor = 0;
        // Particle positions are stored relative to this (the emitter's origin when the range was made).
        core::WorldPosition64 Anchor{0.0, 0.0, 0.0};
        // Emitter origin of the last frame that spawned (a ribbon spreads the next spawns from there).
        core::WorldPosition64 LastSpawnOrigin{0.0, 0.0, 0.0};
        bool HasSpawned = false;
        bool Seen = false;
    };
    // The instances of one mesh emitter's particles in this frame's instance buffer: PerParticle (its drawn
    // submeshes) for each of its slots in a row from First; PerParticle 0 = none (not a mesh emitter, or its mesh is
    // not loaded yet).
    struct ParticleMeshInstanceRange {
        u32 First = 0;
        u32 PerParticle = 0;
        u32 Particles = 0;
    };
    struct ParticleGpuState {
        std::map<u64, ParticleSlotRange> Ranges;
        ParticleSlotAllocator Slots;
        // Slot ranges to zero (dead) before this frame's spawns: {offset, count}.
        std::vector<std::array<u32, 2>> PendingClears;
        rhi::BufferHandle StateBuffer{};
        u32 StateBindless = rhi::Device::InvalidBindlessIndex;
        rhi::ResourceState StateBufferState = rhi::ResourceState::Undefined;
        rhi::BufferHandle DrawBuffer{};
        u32 DrawBindless = rhi::Device::InvalidBindlessIndex;
        rhi::ResourceState DrawBufferState = rhi::ResourceState::Undefined;
        // Ribbon segments, one per sprite slot (made the first frame a ribbon emitter draws).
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
        // Emitter keys in the order of each ring slot's stats words.
        std::array<std::vector<u64>, FrameRingSlots> StatsKeys{};
        std::vector<RenderParticleLiveCount> LiveCounts;
        std::vector<GpuParticleEmitter> CpuEmitters;
        u64 LastSimulatedSerial = ~0ULL;
        // This frame (PrepareParticles): emitters, most spawns and slots of one emitter, slots of all, sort size.
        u32 FrameEmitterCount = 0;
        u32 FrameMaxSpawn = 0;
        u32 FrameMaxCapacity = 0;
        u32 FrameSlotCount = 0;
        u32 FrameSortCount = 0;
        f32 FrameDeltaSec = 0.0f;
        bool FrameHasRibbons = false;
        bool FrameHasMeshes = false;
        // This frame's mesh instances of each RenderScene::ParticleEmitters entry (AppendParticleMeshInstances).
        std::vector<ParticleMeshInstanceRange> MeshInstances;
        // The camera's move since the last frame (current origin relative to the previous one), for the mesh
        // particles' previous models.
        core::Vec3 FrameCameraMove{0.0f, 0.0f, 0.0f};
        // Draw run of each RenderScene::ParticleEmitters entry, and the slots of each run's emitters.
        std::vector<u32> EmitterRuns;
        std::vector<u32> RunSlotCounts;
    };
    ParticleGpuState Particles{};

    // Scene and viewport render targets: final output + readback, HDR / TAA / velocity / LDR, depth prepass, DoF,
    // motion blur, screen occlusion, bloom chains.
    struct RenderTargetState {
        // Final output & readback
        rhi::TextureHandle SceneColor{};
        rhi::TextureHandle SceneDepth{};
        rhi::BufferHandle ReadbackBuffer{};
        u32 SceneColorBindless = rhi::Device::InvalidBindlessIndex;
        rhi::ResourceState SceneColorState = rhi::ResourceState::Undefined;
        rhi::ResourceState SceneDepthState = rhi::ResourceState::Undefined;
        // Viewport-sized HDR / TAA / LDR targets
        rhi::TextureHandle ViewportColor{};
        rhi::TextureHandle ViewportDepth{};
        rhi::TextureHandle HdrSceneColor{};
        rhi::TextureHandle VelocityTexture{};
        rhi::TextureHandle LdrPostTemporary{};
        rhi::TextureHandle SelectionMaskTexture{};
        // Particle coverage this frame (Particles.slang output 1), read by the TAA resolve.
        rhi::TextureHandle ParticleReactiveTexture{};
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
        u32 ViewportColorBindless = rhi::Device::InvalidBindlessIndex;
        u32 HdrSceneBindless = rhi::Device::InvalidBindlessIndex;
        u32 VelocityBindless = rhi::Device::InvalidBindlessIndex;
        u32 LdrPostTemporaryBindless = rhi::Device::InvalidBindlessIndex;
        u32 SelectionMaskBindless = rhi::Device::InvalidBindlessIndex;
        u32 ParticleReactiveBindless = rhi::Device::InvalidBindlessIndex;
        std::array<u32, 2> TaaHistoryBindless{
            rhi::Device::InvalidBindlessIndex,
            rhi::Device::InvalidBindlessIndex,
        };
        bool TaaHistoryValid = false;
        // Depth/stencil prepass (Toon rim / bangs shadow / eye see-through), Bokeh DoF, motion blur
        rhi::TextureHandle PrepassDepth{};
        rhi::TextureHandle DofColor{};
        rhi::TextureHandle MotionBlurColor{};
        rhi::ResourceState PrepassDepthState = rhi::ResourceState::Undefined;
        rhi::ResourceState DofColorState = rhi::ResourceState::Undefined;
        rhi::ResourceState MotionBlurColorState = rhi::ResourceState::Undefined;
        // Screen-space AO + sun contact shadows (ScreenOcclusion.slang): raw noisy result and the denoised one the
        // forward pass samples.
        std::array<rhi::TextureHandle, 2> ScreenOcclusion{};
        std::array<rhi::ResourceState, 2> ScreenOcclusionStates{};
        std::array<u32, 2> ScreenOcclusionBindless{
            rhi::Device::InvalidBindlessIndex,
            rhi::Device::InvalidBindlessIndex,
        };
        u32 PrepassDepthBindless = rhi::Device::InvalidBindlessIndex;
        // Thin normal / roughness target the prepass writes while screen-space reflections run.
        rhi::TextureHandle PrepassNormalRoughness{};
        rhi::ResourceState PrepassNormalRoughnessState = rhi::ResourceState::Undefined;
        u32 PrepassNormalRoughnessBindless = rhi::Device::InvalidBindlessIndex;
        // Screen-space reflections (ScreenReflections.slang): raw trace and the resolved result the forward pass
        // samples, at the trace resolution of the quality level (EnsureScreenReflectionTargets).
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

    // Scene-wide Toon look textures (ramp LUT atlas, procedural MatCap), color-grading LUT and the Tony McMapface LUT.
    struct LookTextureState {
        rhi::TextureHandle ToonRampAtlasTexture{};
        rhi::TextureHandle ToonMatCapTexture{};
        rhi::TextureHandle ColorLutTexture{};
        u32 ToonRampAtlasBindless = rhi::Device::InvalidBindlessIndex;
        u32 ToonMatCapBindless = rhi::Device::InvalidBindlessIndex;
        u32 ColorLutBindless = rhi::Device::InvalidBindlessIndex;
        // The ramp rows the atlas was baked from, and how many bakes there were (inspect).
        std::array<RenderToonRampRow, ToonRampRowCount> BakedToonRampRows{};
        u64 ToonRampBakeCount = 0;
        u64 UploadedLutRevision = 0;
        u32 UploadedLutSize = 0;
        // Tony McMapface display-transform LUT (RGBA16F strip), loaded once from the shader directory.
        rhi::TextureHandle TonyLutTexture{};
        u32 TonyLutBindless = rhi::Device::InvalidBindlessIndex;
        bool TonyLutAttempted = false;
    };
    LookTextureState LookTextures{};

    // Split-sum IBL environment textures baked from the sky.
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
    };
    IblState Ibl{};

    // Sun CSM shadow array and the local light shadow atlas (LocalShadowAtlas.h).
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

    // Per-frame ring buffers of the scene draw: globals, instances, indirect draws, bone palettes, morph weights.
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
    };
    FrameBufferState FrameBuffers{};

    // Clustered local lights (LightClusters.h): per-frame light list, cluster grid and light index buffers.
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

    // Projected decals of this frame (DecalPlan.h order), binned into the local light cluster grid.
    struct DecalState {
        LightClusterResult ClusterScratch{};
        std::vector<GpuDecal> CpuDecals;
        std::vector<LightClusterSphere> CpuSpheres;
        RingStorageBuffer<FrameRingSlots> DecalRing;
        RingStorageBuffer<FrameRingSlots> ClusterGridRing;
        RingStorageBuffer<FrameRingSlots> ClusterIndexRing;
    };
    DecalState Decals{};

    // Volumetric fog: froxel in-scatter (ping-pong history) + integrated volume, per-frame params ring, spot beams.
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
        // Raw (unfiltered) injection, read by the temporal pass as the neighborhood for the clamp.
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
        // In-scatter weight of the sun and each local light last frame (FogLightChange).
        std::vector<f32> FogLightSignature;
        core::Vec4 FogHistoryDepthParams{0.0f, 0.0f, 0.0f, 0.0f};
        std::array<u32, 3> FogHistoryGrid{0u, 0u, 0u};
    };
    VolumetricFogState VolumetricFog{};

    // Realtime probe GI (ProbeGiPlan.h, ProbeGi*.slang), active only on a device with ray queries.
    struct ProbeGiBuffer {
        rhi::BufferHandle Buffer{};
        u32 Bindless = rhi::Device::InvalidBindlessIndex;
        rhi::ResourceState State = rhi::ResourceState::Undefined;
        usize SizeBytes = 0;
    };
    // A drawn mesh slice (one LOD of one submesh) in the GpuAssetCache arenas: one bottom-level structure each.
    struct GiMeshSlice {
        u32 FirstIndex = 0;
        u32 IndexCount = 0;
        i32 BaseVertex = 0;

        auto operator<=>(const GiMeshSlice&) const = default;
    };
    // What the probe grids were laid out from: a change clears every probe's history.
    struct GiVolumeKey {
        u64 EntityId = 0;
        std::array<f64, 3> WorldPosition{};
        core::Vec3 HalfExtentsM{0.0f};
        f32 ProbeSpacingM = 0.0f;

        bool operator==(const GiVolumeKey&) const = default;
    };
    struct ProbeGiState {
        // Persistent probe maps (ProbeGi.slang) and this frame's rays.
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
        bool Active = false;
        // The ray tracing scene: bottom-level structures built once per mesh slice (all dropped when the asset cache
        // moves geometry), the top-level one rebuilt every frame from the static instances.
        std::map<GiMeshSlice, rhi::AccelerationStructureHandle> BottomLevels;
        std::vector<rhi::AccelerationStructureHandle> PendingBottomLevelBuilds;
        u64 GeometryRevision = 0;
        rhi::AccelerationStructureHandle TopLevel{};
        u32 TopLevelCapacity = 0;
        std::vector<rhi::AccelerationStructureInstance> Instances;
    };
    ProbeGiState ProbeGi{};

    // Auto exposure: luminance histogram and the adapted exposure.
    struct AutoExposureState {
        rhi::BufferHandle LuminanceHistogramBuffer{};
        rhi::BufferHandle ExposureStateBuffer{};
        u32 HistogramBindless = rhi::Device::InvalidBindlessIndex;
        u32 ExposureBindless = rhi::Device::InvalidBindlessIndex;
        bool ExposureInitialized = false;
    };
    AutoExposureState AutoExposure{};

    // Debug lines and the 2D overlay: per-frame vertex/index rings and this frame's draw list.
    struct OverlayState {
        std::array<rhi::BufferHandle, FrameRingSlots> DebugLineBuffers{};
        usize DebugLineVertexCapacity = InitialMaxDebugLineVertices;
        std::array<rhi::BufferHandle, FrameRingSlots> OverlayVertexBuffers{};
        std::array<rhi::BufferHandle, FrameRingSlots> OverlayIndexBuffers{};
        usize OverlayVertexCapacity = 0;
        usize OverlayIndexCapacity = 0;
        // What SetUiDrawList submitted, per UiDrawLayer.
        std::array<core::UiDrawList, 2> PendingLayers{};
        // Both layers in one list for the frame's buffers (game first), made by PrepareDebugLinesAndOverlay.
        core::UiDrawList PendingOverlay{};
        usize PendingGameCommandCount = 0;
        std::array<core::Vec2, 2> PendingDisplaySizes{};
        std::vector<core::UiDrawCommand> ActiveOverlayCommands;
        usize ActiveGameCommandCount = 0;
        std::array<core::Vec2, 2> ActiveDisplaySizes{};
        // Textures of the game UI (CreateUiTexture), by bindless index.
        struct UiTexture {
            rhi::TextureHandle Texture{};
            u32 BindlessIndex = rhi::Device::InvalidBindlessIndex;
            usize SizeBytes = 0;
        };
        std::vector<UiTexture> UiTextures;
        // Images of the game UI (ResolveUiImage), by cooked texture key; their textures are in UiTextures.
        struct UiImage {
            asset::TextureLease Lease{};
            std::optional<UiImageTextureInfo> Info;
            // Set once loading failed for good (logged once).
            bool Failed = false;
        };
        std::map<std::string, UiImage, std::less<>> UiImages;
    };
    OverlayState Overlay{};

    // Temporal camera history and camera cuts.
    struct CameraHistoryState {
        core::WorldPosition64 PreviousCameraOrigin{0.0, 1.6, 3.6};
        core::Mat4 PreviousUnjitteredViewProj{1.0f};
        bool HasPreviousCamera = false;
        u64 LastCameraCutKey = 0;
        // RenderedFrames at the last camera cut: jitter and noise sequences count from here, so a cut restarts them.
        u64 TemporalSequenceStart = 0;
        u64 CameraCuts = 0;
    };
    CameraHistoryState CameraHistory{};

    [[nodiscard]] u64 TemporalFrame() const noexcept {
        return RenderedFrames - CameraHistory.TemporalSequenceStart;
    }

    // Drops every history that would blend the old view into the new one (RenderScene::CameraCutKey).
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

    // Creates the half-resolution-and-below mips of one chain, stopping before a mip smaller than 4 pixels.
    void CreateBloomChain(BloomChainTargets& Chain, std::string_view DebugPrefix, u32 ViewWidth, u32 ViewHeight);

    void StoreBloomChainStates(BloomChainTargets& Chain, const BloomChainFrame& Frame) {
        for (u32 Level = 0; Level < Frame.LevelsUsed; ++Level) {
            Chain.DownStates[Level] = Graph.GetFinalTextureState(Frame.Down[Level]);
            Chain.UpStates[Level] = Graph.GetFinalTextureState(Frame.Up[Level]);
        }
    }

    // Replaces a small immutable RGBA8 LUT-style texture, keeping its Bindless slot stable.
    [[nodiscard]] bool ReplaceLutTexture(
        rhi::TextureHandle& Texture,
        u32& BindlessSlot,
        u32 Width,
        u32 Height,
        const std::vector<u8>& PixelsRgba8,
        const char* DebugName
    );

    // Bakes the multi-layer Toon ramp LUT atlas (one row per asset::MaterialPartRole): RGB = tint
    // multiplier (deep shadow -> shadow -> lit), A = lit weight.
    void UpdateToonRampAtlas(const RenderToonSettings& Toon);

    // Procedural studio-light MatCap used when a Toon metal material ships no MatCap texture.
    void EnsureToonMatCap();

    // Loads the Tony McMapface LUT on first use; a missing or bad file leaves the operator on its Neutral fallback.
    void EnsureTonyLut();

    // Uploads the unwrapped color-grading 3D LUT strip when its revision changes.
    void UpdateColorLut(const RenderColorGradingSettings& Grading);

    [[nodiscard]] bool EnsureDebugLineBufferCapacity(usize NeededVertices);

    [[nodiscard]] bool EnsureOverlayBufferCapacity(usize NeededVertices, usize NeededIndices);

    [[nodiscard]] bool EnsureInstanceAndIndirectCapacity(usize NeededInstances);

    [[nodiscard]] bool EnsureBonePaletteCapacity(usize NeededMatrices);

    [[nodiscard]] bool EnsureActiveMorphCapacity(usize NeededChannels);

    [[nodiscard]] bool EnsureLocalShadowAtlas(u32 Resolution);

    // True when light Index's bounding sphere (CpuLightSpheres, view space) can reach the view frustum.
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

    // Spot beams: picks the visible spot lights with VolumetricScale > 0 that get a beam (BeamMethod) this frame
    // (by range / distance, up to BeamMaxLights), marks them as type 2 so the froxels skip them, and lists them in
    // CpuFogParams.
    void MarkBeamLights(const CameraData& Camera);

    [[nodiscard]] bool EnsureFogVolume(usize Cells);

    // Relative change of the lights' fog in-scatter weights since the last call (0 = same lights, 1 = all
    // different or the light list changed), and remembers this frame's weights.
    [[nodiscard]] f32 FogLightChange(const RenderVolumetricSettings& Fog);

    // Fills CpuFogParams (grid, medium, temporal reprojection) and uploads it. FogActive stays false when the scene
    // has no volumetric fog.
    [[nodiscard]] bool PrepareVolumetrics(const CameraData& Camera, u32 RingSlot, u32 ViewW, u32 ViewH);

    // Picks the CastShadows spot and point lights that get atlas tiles this frame and builds their view-projections.
    // Fills LocalShadowViews / CpuLocalShadows and writes each light's first tile index into SpotParams.w (a point
    // light's six cube faces follow in LocalShadowPointFaceCount order).
    [[nodiscard]] bool PrepareLocalShadows(const CameraData& Camera);

    // Camera-relative view-projection of one shadow tile: the spot cone, or one cube face of a point light. Point
    // faces widen past 90 degrees by PointShadowGuardTexels on each edge so 3x3 PCF near a face edge stays inside
    // the face's own tile (LocalLighting.slang uses the same guard).
    [[nodiscard]] static core::Mat4 BuildLocalShadowViewProj(
        const RenderLocalLight& Light,
        const GpuLocalLight& Gpu,
        const LocalShadowTile& Tile
    );

    // Builds the camera-relative light list and its clusters for this frame and fills the Globals light block.
    // No local lights: LocalLightCount stays 0 and nothing is uploaded.
    [[nodiscard]] bool PrepareLocalLights(const CameraData& Camera, u32 RingSlot, GpuSceneGlobals& Globals);
    // After PrepareLocalLights (same cluster grid): uploads this frame's decals and sets the Globals decal block.
    [[nodiscard]] bool PrepareDecals(const CameraData& Camera, u32 RingSlot, GpuSceneGlobals& Globals);

    [[nodiscard]] bool PrepareParticles(const CameraData& Camera, u32 RingSlot);
    void ReadParticleLiveCounts(u32 RingSlot);
    [[nodiscard]] bool LayOutParticleSlots();
    [[nodiscard]] bool EnsureParticleBuffers(u32 SlotCapacity, u32 SortCount);
    [[nodiscard]] bool EnsureParticleRibbonBuffer();
    void BuildParticleEmitters(const CameraData& Camera, bool Simulate, u32 RingSlot);
    // Bindless index of the emitter's texture (loaded on first use), ParticleNoTexture when it has none or the texture
    // cannot be loaded (then it draws round dots).
    [[nodiscard]] u32 ResolveParticleTexture(const RenderParticleEmitter& Emitter);
    // GpuLocalLight::CookieRightAndTexture of a spot light: its right axis made orthogonal to Direction and its
    // cookie's bindless index + 1 (loaded on first use; 0 without a cookie or while it cannot load).
    [[nodiscard]] core::Vec4 MakeCookieRightAndTexture(const RenderLocalLight& Light, const core::Vec3& Direction);
    // Bindless index + 1 of a light's cookie or IES profile texture (loaded on first use; 0 when the path is empty or
    // the texture cannot load).
    [[nodiscard]] f32 ResolveLightTextureSlot(const std::string& TexturePath);

    [[nodiscard]] bool EnsureShadowMapArray(u32 DesiredResolution);

    [[nodiscard]] bool RecreateViewportTargets(u32 NewViewW, u32 NewViewH);

    [[nodiscard]] bool RecreateRenderTargets(u32 NewWidth, u32 NewHeight);

    void BakeIblEnvironmentIfNeeded(const core::Vec3& SafeSunDirection, const RenderEnvironmentSettings& Environment);
    // Scratch face targets and the shared capture / source cubes, created with the first probe.
    [[nodiscard]] bool EnsureReflectionProbeTargets();

    // The probe slot's own irradiance and GGX prefiltered cubes (same sizes as the sky IBL's).
    [[nodiscard]] bool EnsureReflectionProbeSlotTextures(ReflectionProbeSlot& Slot);

    // Bumps Probes.ContentRevision when something a capture sees changes in a way the renderer can tell: asset
    // uploads, the sky, the sun, the IBL scale, or the number of objects and local lights. Moving static objects or
    // lights does not count (owners call ReflectionProbeComponent::MarkRecapture for that).
    void UpdateReflectionProbeContentRevision(const core::Vec3& SafeSun);

    // Fills Globals' probe block with the probes that have cubemaps (smallest boxes first) and plans this frame's
    // capture: the first used probe whose capture key changed, once the scene content has settled.
    void PrepareReflectionProbes(
        const CameraData& Camera,
        u32 RingSlot,
        const core::Vec3& SafeSun,
        GpuSceneGlobals& Globals
    );

    // Face matrices of the probe captured this frame. The faces are a little wider than 90 degrees so the copy into
    // the cube never samples the face image's clamped edge.
    void PlanReflectionProbeCapture(const CameraData& Camera, u32 SlotIndex, const core::Vec3& Center);

    // One globals buffer per capture face: the main view's lighting with the face's camera, no screen-space inputs
    // (prepass depth, AO, light clusters: every local light is tested) and no probes (one bounce).
    void UploadReflectionProbeFaceGlobals(u32 RingSlot, const GpuSceneGlobals& MainGlobals);

    // Creates or grows a GPU-only storage buffer and its bindless slot (old contents are lost).
    [[nodiscard]] bool EnsureGpuStorageBuffer(
        rhi::BufferHandle& Buffer,
        u32& Bindless,
        usize SizeBytes,
        const char* Name
    );

    // Per-frame values RenderFrame's stages share (one instance per RenderFrame call).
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
        // Draw passes after the fog apply pass: runs of TransparentDraws (indices) and of particle emitters.
        std::vector<TransparentRun> TransparentRuns{};
        std::vector<TransparentDrawItem> SeeThroughDraws{};
        std::vector<SelectedOutlineDrawItem> SelectedDraws{};
        u32 ToonInstanceCount{0};
        u32 OutlineInstanceCount{0};
        u32 HairStencilInstanceCount{0};
        bool RunDepthPrepass{false};
        // Two-phase depth pyramid occlusion culling of the main view; it runs the depth prepass even when
        // RunDepthPrepass (prepass depth for shading) is false.
        bool RunOcclusionCulling{false};
        bool RunSeeThrough{false};
        bool RunScreenOcclusion{false};
        // Screen-space reflections this frame: the prepass also writes the thin normal / roughness target.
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
        // Invalid while no emitter is a ribbon.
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
        // Written by the particle pass when particles were drawn this frame.
        RenderGraphTextureHandle RenderGraphParticleReactive{};
        RenderGraphTextureHandle RenderGraphPrepassDepth{};
        std::array<RenderGraphTextureHandle, 2> RenderGraphScreenOcclusion{};
        RenderGraphTextureHandle RenderGraphPrepassNormalRoughness{};
        std::array<RenderGraphTextureHandle, 2> RenderGraphScreenReflection{};
        // Last frame's TAA output, imported by the screen-space reflection pass and reused by the TAA pass.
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
        // Occlusion culling visibility words and depth pyramid (valid only when RunOcclusionCulling).
        RenderGraphBufferHandle RenderGraphOcclusionVisibility{};
        RenderGraphBufferHandle RenderGraphDepthPyramid{};
        // Reflection probe capture targets (valid only on a frame that captures a probe).
        RenderGraphTextureHandle RenderGraphProbeFaceColor{};
        RenderGraphTextureHandle RenderGraphProbeFaceVelocity{};
        RenderGraphTextureHandle RenderGraphProbeFaceDepth{};
        RenderGraphTextureHandle RenderGraphProbeCaptureCube{};
        RenderGraphTextureHandle RenderGraphProbeSourceCube{};
        RenderGraphTextureHandle RenderGraphProbeIrradiance{};
        RenderGraphTextureHandle RenderGraphProbePrefiltered{};
        // Probe GI buffers (valid only while ProbeGi.Active).
        RenderGraphBufferHandle RenderGraphGiIrradiance{};
        RenderGraphBufferHandle RenderGraphGiDistance{};
        RenderGraphBufferHandle RenderGraphGiProbeStates{};
        RenderGraphBufferHandle RenderGraphGiRays{};
        RenderGraphBufferHandle RenderGraphGiVolumes{};
    };

    // Resolves one RenderObject's submeshes and appends its GPU instances, active morph slice, transparent /
    // // see-through / selection draws and Toon counters; objects whose cooked mesh is still loading are skipped.
    void AppendObjectInstances(
        FrameState& F,
        usize ObjectIndex,
        const core::WorldPosition64& EffectivePreviousCameraOrigin,
        const std::array<core::Vec4, 6>& PreparedFrustumPlanes,
        std::vector<GpuSubmeshDrawSlice>& SubmeshSlices
    );
    // Renderer::Initialize steps (RendererInitialize.cpp).
    void CreateSharedSamplers();
    [[nodiscard]] bool CreateIblTextures();
    [[nodiscard]] bool CreateFrameRingBuffers();
    [[nodiscard]] bool CreateAutoExposureBuffers();
    [[nodiscard]] bool CompileShadersAndPipelines(const std::string& ShaderSearchDirectory);

    // Renderer::RenderFrame steps (RendererFrame.cpp).
    void ResizeSwapchainTargetsIfNeeded();
    void ResizeViewportTargetsIfNeeded();
    // Ring slot, view size and the camera of this frame.
    void SetUpFrameView(FrameState& F);
    // Resets the frame stats and the graph, then imports the frame's persistent targets and buffers.
    void BeginFrameGraph(FrameState& F);
    void AddFramePasses(FrameState& F);
    // Keeps each imported target's last state for the next frame's import.
    void StoreFinalResourceStates(const FrameState& F);

    // Uploads assets / IBL / LUTs and builds the CPU instance list, sorted transparent draws and the prepass /
    // // screen-occlusion decisions (uses ImmediateSubmit, so it runs before BeginFrame).
    [[nodiscard]] bool PreparePbrFrame(FrameState& F);
    // Debug line CPU staging and 2D overlay buffer capacity, before BeginFrame.
    [[nodiscard]] bool PrepareDebugLinesAndOverlay(FrameState& F);
    // Copies the debug line and overlay vertices into this frame's ring buffers (after the InFlightFence wait).
    void UploadDebugLinesAndOverlay(FrameState& F);
    // Uploads instances, bone palettes, active morphs and the scene globals (cascades, TAA jitter, Toon look,
    // // local lights) into this frame's ring buffers.
    void UploadInstanceBuffers(const FrameState& F);
    [[nodiscard]] bool UploadPbrFrameData(FrameState& F);
    // Imports the PBR frame resources into the render graph and records the frame stats.
    void ImportPbrResources(FrameState& F);
    // Pass 1-2: reset the indirect draw counts, then GPU frustum culling (CSM cascades, main view, local shadow tiles).
    void AddCullPasses(FrameState& F);
    // Pass 3-6a: directional cascaded shadow maps, then the local light shadow atlas (spot and point lights).
    void AddShadowPasses(FrameState& F);

    void AddReflectionProbeCapturePasses(FrameState& F);

    void AddReflectionProbeFilterPasses(FrameState& F);

    void StoreReflectionProbeStates(const FrameState& F);

    void PrepareOcclusionCulling(FrameState& F);

    void AddOcclusionCullEarlyPass(FrameState& F);

    void AddOcclusionCullLatePasses(FrameState& F);
    // Pass 6b-6c (optional): Toon depth / stencil prepass, then screen-space AO + sun contact shadows.
    void AddPrepassAndOcclusionPasses(FrameState& F);
    // The prepass pipelines of one frame: with the thin normal / roughness target while screen-space reflections
    // run, depth / stencil only otherwise.
    struct PrepassPipelineSet {
        rhi::GraphicsPipelineHandle SingleSided{};
        rhi::GraphicsPipelineHandle DoubleSided{};
        rhi::GraphicsPipelineHandle HairStencil{};
    };
    [[nodiscard]] PrepassPipelineSet SelectPrepassPipelines(const FrameState& F) const;
    // Pass 6d (optional): screen-space reflection trace + resolve from the prepass and last frame's TAA output.
    void AddScreenReflectionPasses(FrameState& F);
    // (Re)creates the two screen-space reflection targets at Width x Height; false when they cannot be created.
    [[nodiscard]] bool EnsureScreenReflectionTargets(u32 Width, u32 Height);
    void DestroyScreenReflectionTargets();
    // Lays out the probe GI volumes, schedules this frame's probes, gathers the static instances the GI rays see
    // and fills the Globals GI block. GI stays off (GiVolumeCount 0) without ray queries, volumes or the setting.
    [[nodiscard]] bool PrepareProbeGi(FrameState& F, GpuSceneGlobals& Globals);
    [[nodiscard]] bool EnsureProbeGiBuffer(ProbeGiBuffer& Target, usize SizeBytes, const char* Name);
    [[nodiscard]] bool EnsureProbeGiTopLevel(u32 InstanceCount);
    // The bottom-level structure of a mesh slice, created (and queued for building this frame) on first use.
    [[nodiscard]] rhi::AccelerationStructureHandle FindOrCreateGiBottomLevel(const GiMeshSlice& Slice);
    void ReleaseProbeGiBottomLevels();
    // Pass 6e (optional): acceleration structures, probe ray trace, irradiance / distance blend, probe relocation.
    void AddProbeGiPasses(FrameState& F);
    // Pass 7: HDR opaque PBR + skybox (MRT: HdrSceneColor + VelocityBuffer + depth).
    void AddOpaquePass(FrameState& F);
    void DrawWireframeOverlay(
        rhi::CommandList& PassCommand,
        PbrPushConstants Push,
        u32 RingSlot,
        u32 PbrInstanceCount,
        u32 IndirectSliceCapacity,
        bool IncludeOcclusionLateViews
    );
    // Pass 7a-7c (optional): Toon outline, eye / eyebrow see-through over bangs.
    void AddOutlineAndSeeThroughPasses(FrameState& F);
    // Pass 7d (optional): volumetric fog and ray-marched spot beams, before TAA.
    void AddVolumetricFogPasses(FrameState& F);
    // Orders the transparent surface draws and the particle emitters into draw runs (TransparentOrder.h).
    void OrderTransparentRuns(FrameState& F);
    // Pass 7e: the particle simulation, then the runs of transparent surfaces and particle sprites, back to front.
    void AddTransparentAndParticlePasses(FrameState& F);
    void AddParticleSimulatePass(FrameState& F);
    // After the scene objects' instances: a template instance (draw range, material, mesh-space bounding sphere) for
    // every slot x drawn submesh of each mesh emitter, which the mesh particle pass fills in.
    void AppendParticleMeshInstances(FrameState& F);
    // After PrepareParticles: no particle passes this frame, so the mesh templates must not draw (IndexCount 0).
    void HideIdleParticleMeshInstances(FrameState& F);
    // Before the culling passes: imports the particle buffers, clears new slot ranges and the sort pairs, then steps
    // the mesh emitters and writes their instances.
    void AddParticleStepPasses(FrameState& F);
    [[nodiscard]] ParticleSimulatePushConstants MakeParticleSimulatePush(const FrameState& F) const;
    void AddTransparentSurfacePass(FrameState& F, const std::vector<TransparentDrawItem>& Draws);
    void AddParticleDrawPass(FrameState& F, u32 Run, bool FirstParticlePass);
    // Pass 8-8b: TAA resolve, visualization mode post settings, then Bokeh depth of field.
    void AddTaaAndDofPasses(FrameState& F);
    // Pass 8c (optional): motion blur along the velocity buffer, after depth of field.
    void AddMotionBlurPass(FrameState& F);
    // Pass 9-10b: auto-exposure histogram + adaptation, then the Dual-Kawase bloom chain.
    void AddExposureAndBloomPasses(FrameState& F);
    void AddBloomChainPasses(
        FrameState& F,
        const BloomChainTargets& Chain,
        BloomChainFrame& Frame,
        const BloomChainRun& Run
    );
    // Pass 11-12: tone mapping + bloom composite + color grading, optional FXAA; remembers the camera for next frame.
    void AddToneMapPasses(FrameState& F);
    // Selected entity silhouette outline (mask + smooth edge composite onto ViewportColor).
    void AddSelectionOutlinePass(FrameState& F);
    // Debug lines drawn onto ViewportColor.
    void AddDebugLinePass(FrameState& F);
    // Appends the game layer and then the tools layer to Overlay.PendingOverlay, offsetting the tools commands past the
    // game's vertices and indices, and empties the layers for the next frame.
    void MergeUiDrawLayers();
    // The 2D draw lists: the game UI onto the game image, then DevTools (Dear ImGui) over the window.
    void AddOverlayCompositionPass(FrameState& F);
    // Draws Commands (display pixels of a DisplaySize display) onto a target of OutW x OutH.
    void DrawUiCommands(
        rhi::CommandList& PassCommand,
        std::span<const core::UiDrawCommand> Commands,
        core::Vec2 DisplaySize,
        u32 OutW,
        u32 OutH,
        u64 UploadedIndexCount
    );
    // Buffers every PBR geometry pass reads.
    void DeclarePbrGeometryReads(const FrameState& F, RenderGraph::PassBuilder& Builder) const;
};

}  // namespace plana::render
