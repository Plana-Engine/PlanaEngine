#include "plana/render/Renderer.h"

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
#include <nlohmann/json.hpp>
#include <optional>
#include <utility>
#include <vector>

#include "RendererGpuTypes.h"
#include "RendererPipelines.h"
#include "plana/asset/AssetFormat.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/Platform.h"
#include "plana/render/LightClusters.h"
#include "plana/render/LocalShadowAtlas.h"
#include "plana/render/MeshLod.h"
#include "plana/render/ParticleSlots.h"
#include "plana/render/ProceduralGeometry.h"
#include "plana/render/ReflectionProbePlan.h"
#include "plana/render/ShaderInterop.h"
#include "plana/render/ToneMapLut.h"
#include "plana/render/TransparentOrder.h"
#include "plana/rhi/ShaderCompiler.h"

namespace plana::render {

namespace {

// GpuInstanceData::Flags carries an override shading model in InstanceOverrideModelMask bits. A new shading model
// past the mask needs more bits there (and in PbrCommon.slang) before it can be overridden per instance.
static_assert(static_cast<u32>(asset::ShadingModelId::Toon) <= interop::InstanceOverrideModelMask);
static_assert(static_cast<u32>(RenderShadingModelOverride::Toon) - 1u <= interop::InstanceOverrideModelMask);

// Visualization modes that show data rather than a lit image. Lit, the tinted CsmCascades and the two lighting modes
// (lighting on gray surfaces) keep exposure and the post chain.
bool IsRawVisualizationMode(u32 VisualizationMode) noexcept {
    return VisualizationMode != interop::VisualizationModeLit &&
        VisualizationMode != interop::VisualizationModeCsmCascades &&
        VisualizationMode != interop::VisualizationModeLightingOnly &&
        VisualizationMode != interop::VisualizationModeDetailLighting;
}

// GpuFogParams.Flags bits above the beam method (keep in sync with Volumetrics.slang).
constexpr u32 FogFlagStableFroxels = 1u << 2u;
constexpr u32 FogFlagXyJitter = 1u << 3u;
// StableFroxels: a frame whose lights' fog in-scatter changed by more than this fraction drops the froxel history.
// Smooth fades and sweeps stay well below it per frame and keep the temporal accumulation.
constexpr f32 FogLightResetThreshold = 0.1f;

// The upsample chain sums mip i with weight Scatter^i, so the diffusion result is rescaled to an average-preserving
// glow before tone mapping lightens toward it.
[[nodiscard]] f32 BloomDiffusionGlowScale(f32 ScatterFraction, u32 LevelCount) noexcept {
    f32 WeightSum = 0.0f;
    f32 Weight = 1.0f;
    for (u32 Level = 0; Level < LevelCount; ++Level) {
        WeightSum += Weight;
        Weight *= ScatterFraction;
    }
    return 1.0f / std::max(WeightSum, 1.0f);
}

[[nodiscard]] const char* SpotBeamMethodName(SpotBeamMethod Method) noexcept {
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
    bool UsePbrInstance = false;
    bool UseMaterialAlphaMask = false;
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

[[nodiscard]] bool IsSphereInCpuFrustum(const std::array<core::Vec4, 6>& Planes, const core::Vec4& Sphere) noexcept {
    for (const core::Vec4& Plane : Planes) {
        const f32 SignedDistance = Plane.x * Sphere.x + Plane.y * Sphere.y + Plane.z * Sphere.z + Plane.w;
        if (SignedDistance < -Sphere.w) {
            return false;
        }
    }
    return true;
}

u32 PackColorRgba8(const core::Vec4& Color) noexcept {
    const auto ClampByte = [](f32 Value) -> u32 {
        const f32 Clamped = std::clamp(Value, 0.0f, 1.0f);
        return static_cast<u32>(std::lround(Clamped * 255.0f));
    };
    return (ClampByte(Color.x) << 0u) | (ClampByte(Color.y) << 8u) | (ClampByte(Color.z) << 16u) |
        (ClampByte(Color.w) << 24u);
}

// LitCube.slang draw flag bits (DrawFlagSampleTexture / DrawFlagMultiplyPalette there).
constexpr u32 DrawFlagSampleTexture = 1u;
constexpr u32 DrawFlagMultiplyPalette = 2u;

// UseBindlessChecker turns on both the checker texture and the palette multiply; bits 8+ carry a non-default UV
// scale.
u32 PackDrawFlags(bool UseBindlessChecker, const core::Vec2& UvScale) noexcept {
    u32 Result = UseBindlessChecker ? (DrawFlagSampleTexture | DrawFlagMultiplyPalette) : 0u;
    const bool DefaultUv = (std::abs(UvScale.x - 1.0f) < 1e-4f) && (std::abs(UvScale.y - 1.0f) < 1e-4f);
    if (!DefaultUv) {
        const auto Quantize = [](f32 Value) -> u32 {
            const f32 Scaled = std::clamp(Value * 16.0f, 1.0f, 4095.0f);
            return static_cast<u32>(std::lround(Scaled)) & 0xFFFu;
        };
        Result |= (Quantize(UvScale.x) << 8u) | (Quantize(UvScale.y) << 20u);
    }
    return Result;
}

f32 HaltonSequence(u32 Index, u32 Base) noexcept {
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
std::array<core::Vec4, 6> ExtractFrustumPlanesZo(const core::Mat4& ViewProj) noexcept {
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

void ComputeCascadedShadowMatrices(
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
    const f32 MaxDistance = std::min(Camera.FarPlane, std::max(Environment.ShadowMaxDistance, NearDistance + 4.0f));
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

std::filesystem::path ResolveShaderDirectory(const std::string& ConfiguredDirectory) {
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
        if (!Directory.empty() && std::filesystem::exists(Directory / "Common.slang", Ec) &&
            std::filesystem::exists(Directory / "PbrLit.slang", Ec)) {
            return Directory;
        }
    }
    for (const auto& Directory : Candidates) {
        if (!Directory.empty() && std::filesystem::exists(Directory / "Common.slang", Ec)) {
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

    bool Ensure(rhi::Device& Device, usize NeededBytes, const char* DebugName) {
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

}  // namespace

// The shadow cascades fill the indirect view slots below the main-view slots.
static_assert(interop::IndirectViewShadowCascade0 + 4u <= interop::IndirectViewMainSingleSided);
static_assert(interop::ProbeFaceViewCount == ReflectionProbeFaceCount);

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
    rhi::ResourceState ShadowArrayState = rhi::ResourceState::Undefined;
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

    // Depth/stencil prepass (Toon rim / bangs shadow / eye see-through), Bokeh DoF, bloom chain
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
    u32 DofColorBindless = rhi::Device::InvalidBindlessIndex;
    u32 MotionBlurColorBindless = rhi::Device::InvalidBindlessIndex;
    u32 SceneDepthBindless = rhi::Device::InvalidBindlessIndex;
    u32 ViewportDepthBindless = rhi::Device::InvalidBindlessIndex;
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
    BloomChainTargets BloomChain{};
    BloomChainTargets DiffusionChain{};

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

    // Scene-wide Toon look textures (ramp LUT atlas, procedural MatCap) and color-grading LUT
    rhi::TextureHandle ToonRampAtlasTexture{};
    rhi::TextureHandle ToonMatCapTexture{};
    rhi::TextureHandle ColorLutTexture{};
    u32 ToonRampAtlasBindless = rhi::Device::InvalidBindlessIndex;
    u32 ToonMatCapBindless = rhi::Device::InvalidBindlessIndex;
    u32 ColorLutBindless = rhi::Device::InvalidBindlessIndex;
    u64 UploadedToonRampRevision = 0;
    u64 UploadedLutRevision = 0;
    u32 UploadedLutSize = 0;
    // Tony McMapface display-transform LUT (RGBA16F strip), loaded once from the shader directory.
    rhi::TextureHandle TonyLutTexture{};
    u32 TonyLutBindless = rhi::Device::InvalidBindlessIndex;
    bool TonyLutAttempted = false;

    // CSM Shadow Array
    u32 ShadowMapResolution = 1024;
    rhi::TextureHandle ShadowArrayTexture{};
    u32 ShadowArrayBindless = rhi::Device::InvalidBindlessIndex;

    // Split-Sum IBL Environment Textures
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
    rhi::SamplerHandle NearestRepeatSampler{};
    rhi::SamplerHandle MaterialAnisotropySampler{};
    rhi::SamplerHandle LinearClampSampler{};
    rhi::SamplerHandle NearestClampSampler{};
    rhi::SamplerHandle ShadowCompareSampler{};

    // Procedural triangle / cube resources (kept bit-exact for the triangle and cube golden tests)
    rhi::BufferHandle TriangleVertexBuffer{};

    ProceduralGeometryAtlas GeometryAtlas{};
    rhi::BufferHandle MeshVertexBuffer{};
    rhi::BufferHandle MeshIndexBuffer{};
    rhi::TextureHandle CheckerTexture{};
    rhi::BufferHandle PaletteStorageBuffer{};
    u32 CheckerBindlessIndex = rhi::Device::InvalidBindlessIndex;
    u32 PaletteBindlessIndex = rhi::Device::InvalidBindlessIndex;

    // Debug Line pipelines & buffers
    std::array<rhi::BufferHandle, FrameRingSlots> DebugLineBuffers{};
    usize DebugLineVertexCapacity = InitialMaxDebugLineVertices;

    // PBR / Compute / PostProcess / Overlay shaders & pipelines

    // Character passes

    // Cinematic post-processing

    u64 SelectedEntityId = 0;

    // GPU Per-Frame Ring & Persistent Buffers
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

    // Clustered local lights (LightClusters.h): per-frame light list, cluster grid and light index buffers.
    LightClusterGrid ClusterGrid{};
    LightClusterResult ClusterScratch{};
    std::vector<GpuLocalLight> CpuLocalLights;
    std::vector<LightClusterSphere> CpuLightSpheres;
    RingStorageBuffer<FrameRingSlots> LocalLightRing;
    RingStorageBuffer<FrameRingSlots> ClusterGridRing;
    RingStorageBuffer<FrameRingSlots> ClusterIndexRing;
    LightClusterStats LastClusterStats{};
    u32 LastToonKeyLightIndex = 0xFFFFFFFFu;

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

    // Local light shadow atlas (LocalShadowAtlas.h): one depth tile per shadowed spot, six per shadowed point light,
    // rendered every frame.
    struct LocalShadowView {
        core::Mat4 ViewProj{1.0f};
        u32 X = 0;
        u32 Y = 0;
        u32 Size = 0;
    };
    rhi::TextureHandle LocalShadowAtlasTexture{};
    u32 LocalShadowAtlasBindless = rhi::Device::InvalidBindlessIndex;
    u32 LocalShadowAtlasResolution = 0;
    rhi::ResourceState LocalShadowAtlasState = rhi::ResourceState::Undefined;
    RingStorageBuffer<FrameRingSlots> LocalShadowRing;
    std::vector<LocalShadowCandidate> ShadowCandidates;
    std::vector<LocalShadowTile> ShadowTiles;
    std::vector<GpuLocalShadow> CpuLocalShadows;
    std::vector<LocalShadowView> LocalShadowViews;

    // Volumetric fog: froxel in-scatter (ping-pong history) + integrated volume, per-frame params ring.
    std::array<rhi::BufferHandle, 2> FogScatter{};
    std::array<u32, 2> FogScatterBindless{rhi::Device::InvalidBindlessIndex, rhi::Device::InvalidBindlessIndex};
    std::array<rhi::ResourceState, 2> FogScatterStates{rhi::ResourceState::Undefined, rhi::ResourceState::Undefined};
    rhi::BufferHandle FogIntegrated{};
    u32 FogIntegratedBindless = rhi::Device::InvalidBindlessIndex;
    rhi::ResourceState FogIntegratedState = rhi::ResourceState::Undefined;
    // StableFroxels: raw (unfiltered) injection, read by the temporal pass as the neighborhood for the clamp.
    rhi::BufferHandle FogRaw{};
    u32 FogRawBindless = rhi::Device::InvalidBindlessIndex;
    rhi::ResourceState FogRawState = rhi::ResourceState::Undefined;
    usize FogVolumeCells = 0;
    RingStorageBuffer<FrameRingSlots> FogParamsRing;
    GpuFogParams CpuFogParams{};

    // GPU particles (ParticleSimulate.slang, Particles.slang): MaxParticles persistent slots per emitter key, this
    // frame's emitters, the sprite draw list with its sort pairs, and the live counts read back from the GPU.
    struct ParticleSlotRange {
        u32 Offset = 0;
        u32 Capacity = 0;
        // Next slot a spawn writes (the oldest particle once the range is full).
        u32 SpawnCursor = 0;
        // Particle positions are stored relative to this (the emitter's origin when the range was made).
        core::WorldPosition64 Anchor{0.0, 0.0, 0.0};
        bool Seen = false;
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
        // Draw run of each RenderScene::ParticleEmitters entry, and the slots of each run's emitters.
        std::vector<u32> EmitterRuns;
        std::vector<u32> RunSlotCounts;
    };
    ParticleGpuState Particles{};
    std::vector<LocalShadowCandidate> BeamCandidates;
    u32 FogCurrentIndex = 0;
    bool FogActive = false;
    bool FogHistoryValid = false;
    // StableFroxels: in-scatter weight of the sun and each local light last frame (FogLightChange).
    std::vector<f32> FogLightSignature;
    core::Vec4 FogHistoryDepthParams{0.0f, 0.0f, 0.0f, 0.0f};
    std::array<u32, 3> FogHistoryGrid{0u, 0u, 0u};

    rhi::BufferHandle LuminanceHistogramBuffer{};
    rhi::BufferHandle ExposureStateBuffer{};
    u32 HistogramBindless = rhi::Device::InvalidBindlessIndex;
    u32 ExposureBindless = rhi::Device::InvalidBindlessIndex;
    bool ExposureInitialized = false;

    std::array<rhi::BufferHandle, FrameRingSlots> OverlayVertexBuffers{};
    std::array<rhi::BufferHandle, FrameRingSlots> OverlayIndexBuffers{};
    usize OverlayVertexCapacity = 0;
    usize OverlayIndexCapacity = 0;

    // Temporal Camera History
    core::WorldPosition64 PreviousCameraOrigin{0.0, 1.6, 3.6};
    core::Mat4 PreviousUnjitteredViewProj{1.0f};
    bool HasPreviousCamera = false;
    u64 LastCameraCutKey = 0;
    // RenderedFrames at the last camera cut: jitter and noise sequences count from here, so a cut restarts them.
    u64 TemporalSequenceStart = 0;
    u64 CameraCuts = 0;

    [[nodiscard]] u64 TemporalFrame() const noexcept {
        return RenderedFrames - TemporalSequenceStart;
    }

    // Drops every history that would blend the old view into the new one (RenderScene::CameraCutKey).
    void ApplyCameraCutIfNeeded() {
        const u64 Key = ActiveScene.CameraCutKey;
        if (Key == LastCameraCutKey) {
            return;
        }
        LastCameraCutKey = Key;
        if (RenderedFrames > 0) {
            ++CameraCuts;
        }
        HasPreviousCamera = false;
        TaaHistoryValid = false;
        FogHistoryValid = false;
        ExposureInitialized = false;
        TemporalSequenceStart = RenderedFrames;
    }

    OverlayDrawList PendingOverlay{};
    std::vector<OverlayDrawCommand> ActiveOverlayCommands;
    u32 ActiveOverlayDisplayW = 0;
    u32 ActiveOverlayDisplayH = 0;
    RenderScene ActiveScene{};
    RenderFrameStats LastStats{};
    std::array<f32, 4> LastCascadeSplits{12.0f, 28.0f, 55.0f, 85.0f};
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
    void CreateBloomChain(BloomChainTargets& Chain, std::string_view DebugPrefix, u32 ViewWidth, u32 ViewHeight) {
        for (u32 Index = 0; Index < MaxBloomMips; ++Index) {
            const u32 MipW = std::max(1u, ViewWidth >> (Index + 1u));
            const u32 MipH = std::max(1u, ViewHeight >> (Index + 1u));
            if (Index > 0u && std::min(MipW, MipH) < 4u) {
                break;
            }
            const std::string Suffix = std::to_string(Index);
            Chain.Down[Index] = RhiDevice.CreateTexture(
                rhi::TextureDescription{
                    .Width = MipW,
                    .Height = MipH,
                    .PixelFormat = rhi::Format::RGBA16Float,
                    .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                    .DebugName = std::string(DebugPrefix) + "DownMip" + Suffix,
                }
            );
            Chain.Up[Index] = RhiDevice.CreateTexture(
                rhi::TextureDescription{
                    .Width = MipW,
                    .Height = MipH,
                    .PixelFormat = rhi::Format::RGBA16Float,
                    .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                    .DebugName = std::string(DebugPrefix) + "UpMip" + Suffix,
                }
            );
            if (!Chain.Down[Index].IsValid() || !Chain.Up[Index].IsValid()) {
                break;
            }
            Chain.DownBindless[Index] = RhiDevice.RegisterBindlessTexture(Chain.Down[Index], LinearClampSampler);
            Chain.UpBindless[Index] = RhiDevice.RegisterBindlessTexture(Chain.Up[Index], LinearClampSampler);
            Chain.MipSize[Index] = core::Vec2{static_cast<f32>(MipW), static_cast<f32>(MipH)};
            Chain.MipCount = Index + 1u;
        }
    }

    void StoreBloomChainStates(BloomChainTargets& Chain, const BloomChainFrame& Frame) {
        for (u32 Level = 0; Level < Frame.LevelsUsed; ++Level) {
            Chain.DownStates[Level] = Graph.GetFinalTextureState(Frame.Down[Level]);
            Chain.UpStates[Level] = Graph.GetFinalTextureState(Frame.Up[Level]);
        }
    }

    // Replaces a small immutable RGBA8 LUT-style texture, keeping its Bindless slot stable.
    bool ReplaceLutTexture(
        rhi::TextureHandle& Texture,
        u32& BindlessSlot,
        u32 Width,
        u32 Height,
        const std::vector<u8>& PixelsRgba8,
        const char* DebugName
    ) {
        if (PixelsRgba8.size() != static_cast<usize>(Width) * Height * 4ULL || Width == 0u || Height == 0u) {
            return false;
        }
        const rhi::TextureHandle NewTexture = RhiDevice.CreateTexture(
            rhi::TextureDescription{
                .Width = Width,
                .Height = Height,
                .PixelFormat = rhi::Format::RGBA8Unorm,
                .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination,
                .DebugName = DebugName,
            }
        );
        if (!NewTexture.IsValid() ||
            !RhiDevice.UploadTextureData(
                NewTexture,
                PixelsRgba8.data(),
                PixelsRgba8.size(),
                rhi::ResourceState::ShaderRead
            )) {
            if (NewTexture.IsValid()) {
                RhiDevice.DestroyTexture(NewTexture);
            }
            return false;
        }
        if (BindlessSlot == rhi::Device::InvalidBindlessIndex) {
            BindlessSlot = RhiDevice.RegisterBindlessTexture(NewTexture, LinearClampSampler);
        } else {
            RhiDevice.UpdateBindlessTexture(BindlessSlot, NewTexture, LinearClampSampler);
        }
        if (Texture.IsValid()) {
            RhiDevice.DestroyTexture(Texture);
        }
        Texture = NewTexture;
        return BindlessSlot != rhi::Device::InvalidBindlessIndex;
    }

    // Bakes the multi-layer Toon ramp LUT atlas (one row per asset::MaterialPartRole): RGB = tint
    // multiplier (deep shadow -> shadow -> lit), A = lit weight.
    void UpdateToonRampAtlas(const RenderToonSettings& Toon) {
        if (ToonRampAtlasTexture.IsValid() && UploadedToonRampRevision == Toon.RampRevision) {
            return;
        }
        const auto SmoothStep = [](f32 Edge0, f32 Edge1, f32 Value) {
            const f32 Range = std::max(Edge1 - Edge0, 1e-5f);
            const f32 T = std::clamp((Value - Edge0) / Range, 0.0f, 1.0f);
            return T * T * (3.0f - 2.0f * T);
        };
        const auto ToByte = [](f32 Value) {
            return static_cast<u8>(std::lround(std::clamp(Value, 0.0f, 1.0f) * 255.0f));
        };
        std::vector<u8> Pixels(static_cast<usize>(ToonRampAtlasWidth) * ToonRampRowCount * 4ULL, 255u);
        for (u32 Row = 0; Row < ToonRampRowCount; ++Row) {
            const RenderToonRampRow& RampRow = Toon.RampRows[Row];
            const f32 Soft = std::max(RampRow.ShadowSoftness, 1e-3f);
            const f32 DeepSoft = std::max(RampRow.DeepShadowSoftness, 1e-3f);
            for (u32 Px = 0; Px < ToonRampAtlasWidth; ++Px) {
                const f32 U = (static_cast<f32>(Px) + 0.5f) / static_cast<f32>(ToonRampAtlasWidth);
                const f32 Lit = SmoothStep(RampRow.ShadowThreshold - Soft, RampRow.ShadowThreshold + Soft, U);
                const f32 Deep =
                    SmoothStep(RampRow.DeepShadowThreshold - DeepSoft, RampRow.DeepShadowThreshold + DeepSoft, U);
                const core::Vec3 ShadowMix = glm::mix(RampRow.DeepShadowTint, RampRow.ShadowTint, Deep);
                const core::Vec3 Tint = glm::mix(ShadowMix, core::Vec3{1.0f, 1.0f, 1.0f}, Lit);
                const usize Base = (static_cast<usize>(Row) * ToonRampAtlasWidth + Px) * 4ULL;
                Pixels[Base + 0] = ToByte(Tint.x);
                Pixels[Base + 1] = ToByte(Tint.y);
                Pixels[Base + 2] = ToByte(Tint.z);
                Pixels[Base + 3] = ToByte(Lit);
            }
        }
        if (ReplaceLutTexture(
                ToonRampAtlasTexture,
                ToonRampAtlasBindless,
                ToonRampAtlasWidth,
                ToonRampRowCount,
                Pixels,
                "ToonRampLutAtlas"
            )) {
            UploadedToonRampRevision = Toon.RampRevision;
        }
    }

    // Procedural studio-light MatCap used when a Toon metal material ships no MatCap texture.
    void EnsureToonMatCap() {
        if (ToonMatCapTexture.IsValid()) {
            return;
        }
        const core::Vec3 KeyLight = glm::normalize(core::Vec3{-0.45f, 0.55f, 0.70f});
        std::vector<u8> Pixels(static_cast<usize>(ToonMatCapDimension) * ToonMatCapDimension * 4ULL, 255u);
        for (u32 Py = 0; Py < ToonMatCapDimension; ++Py) {
            for (u32 Px = 0; Px < ToonMatCapDimension; ++Px) {
                const f32 Nx = ((static_cast<f32>(Px) + 0.5f) / static_cast<f32>(ToonMatCapDimension)) * 2.0f - 1.0f;
                const f32 Ny = 1.0f - ((static_cast<f32>(Py) + 0.5f) / static_cast<f32>(ToonMatCapDimension)) * 2.0f;
                const f32 RadiusSquared = std::min(Nx * Nx + Ny * Ny, 1.0f);
                const core::Vec3 Normal{Nx, Ny, std::sqrt(1.0f - RadiusSquared)};
                const f32 Diffuse = std::max(glm::dot(Normal, KeyLight), 0.0f);
                const core::Vec3 Reflected = glm::reflect(core::Vec3{0.0f, 0.0f, -1.0f}, Normal);
                const f32 Highlight = std::pow(std::max(glm::dot(Reflected, KeyLight), 0.0f), 24.0f);
                const f32 Fresnel = std::pow(1.0f - Normal.z, 3.0f);
                const f32 Value = std::clamp(0.16f + 0.34f * Diffuse + 0.55f * Highlight + 0.22f * Fresnel, 0.0f, 1.0f);
                const auto Byte = static_cast<u8>(std::lround(Value * 255.0f));
                const usize Base = (static_cast<usize>(Py) * ToonMatCapDimension + Px) * 4ULL;
                Pixels[Base + 0] = Byte;
                Pixels[Base + 1] = Byte;
                Pixels[Base + 2] = Byte;
            }
        }
        (void)ReplaceLutTexture(
            ToonMatCapTexture,
            ToonMatCapBindless,
            ToonMatCapDimension,
            ToonMatCapDimension,
            Pixels,
            "ToonProceduralMatCap"
        );
    }

    // Loads the Tony McMapface LUT on first use; a missing or bad file leaves the operator on its Neutral fallback.
    void EnsureTonyLut() {
        if (TonyLutAttempted) {
            return;
        }
        TonyLutAttempted = true;
        const std::filesystem::path LutPath = ShaderEnvironment.ShaderDirectory / TonyMcMapfaceLutFileName;
        std::vector<u8> Bytes;
        if (std::ifstream File(LutPath, std::ios::binary); File) {
            Bytes.assign(std::istreambuf_iterator<char>(File), std::istreambuf_iterator<char>());
        }
        DecodedLut3D Lut;
        std::string Error;
        if (Bytes.empty()) {
            Error = "file not found";
        } else if (DecodeRgb9e5DdsLut(Bytes, Lut, Error)) {
            const std::vector<u16> Strip = BuildLutStripRgba16F(Lut);
            const rhi::TextureHandle NewTexture = RhiDevice.CreateTexture(
                rhi::TextureDescription{
                    .Width = Lut.Size * Lut.Size,
                    .Height = Lut.Size,
                    .PixelFormat = rhi::Format::RGBA16Float,
                    .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination,
                    .DebugName = "TonyMcMapfaceLutStrip",
                }
            );
            if (NewTexture.IsValid() &&
                RhiDevice.UploadTextureData(
                    NewTexture,
                    Strip.data(),
                    Strip.size() * sizeof(u16),
                    rhi::ResourceState::ShaderRead
                )) {
                TonyLutTexture = NewTexture;
                TonyLutBindless = RhiDevice.RegisterBindlessTexture(NewTexture, LinearClampSampler);
                return;
            }
            if (NewTexture.IsValid()) {
                RhiDevice.DestroyTexture(NewTexture);
            }
            Error = "GPU upload failed";
        }
        PLANA_LOG_WARN(
            "Renderer",
            "Tony McMapface LUT '{}' unavailable ({}); TonyMcMapface falls back to Neutral",
            LutPath.generic_string(),
            Error
        );
    }

    // Uploads the unwrapped color-grading 3D LUT strip when its revision changes.
    void UpdateColorLut(const RenderColorGradingSettings& Grading) {
        const bool HasLut = Grading.Enabled && Grading.LutSize >= 2u && Grading.LutStripRgba8 != nullptr &&
            Grading.LutStripRgba8->size() ==
                static_cast<usize>(Grading.LutSize) * Grading.LutSize * Grading.LutSize * 4ULL;
        if (!HasLut) {
            UploadedLutSize = 0;
            return;
        }
        if (ColorLutTexture.IsValid() && UploadedLutRevision == Grading.LutRevision &&
            UploadedLutSize == Grading.LutSize) {
            return;
        }
        if (ReplaceLutTexture(
                ColorLutTexture,
                ColorLutBindless,
                Grading.LutSize * Grading.LutSize,
                Grading.LutSize,
                *Grading.LutStripRgba8,
                "ColorGradingLutStrip"
            )) {
            UploadedLutRevision = Grading.LutRevision;
            UploadedLutSize = Grading.LutSize;
        } else {
            UploadedLutSize = 0;
        }
    }

    bool EnsureDebugLineBufferCapacity(usize NeededVertices) {
        if (NeededVertices <= DebugLineVertexCapacity && DebugLineBuffers[0].IsValid()) {
            return true;
        }
        PLANA_PROFILE_SCOPE("Renderer::EnsureDebugLineBufferCapacity::Grow");

        if (DebugLineBuffers[0].IsValid()) {
            RhiDevice.WaitIdle();
        }
        const usize NewCap = std::max<usize>(NeededVertices * 2ULL, InitialMaxDebugLineVertices);
        for (rhi::BufferHandle& Buffer : DebugLineBuffers) {
            if (Buffer.IsValid()) {
                RhiDevice.DestroyBuffer(Buffer);
                Buffer = {};
            }
            Buffer = RhiDevice.CreateBuffer(
                rhi::BufferDescription{
                    .SizeBytes = NewCap * sizeof(DebugLineGpuVertex),
                    .Usage = rhi::BufferUsage::Vertex,
                    .Memory = rhi::MemoryUsage::CpuToGpu,
                    .DebugName = "DebugLineDynamicVB",
                }
            );
            if (!Buffer.IsValid()) {
                return false;
            }
        }
        DebugLineVertexCapacity = NewCap;
        return true;
    }

    bool EnsureOverlayBufferCapacity(usize NeededVertices, usize NeededIndices) {
        if (NeededVertices <= OverlayVertexCapacity && NeededIndices <= OverlayIndexCapacity &&
            OverlayVertexBuffers[0].IsValid() && OverlayIndexBuffers[0].IsValid()) {
            return true;
        }
        PLANA_PROFILE_SCOPE("Renderer::EnsureOverlayBufferCapacity::Grow");

        if (OverlayVertexBuffers[0].IsValid() || OverlayIndexBuffers[0].IsValid()) {
            RhiDevice.WaitIdle();
        }
        const usize NewVertexCap = std::max<usize>(NeededVertices * 2ULL, InitialOverlayVertices);
        const usize NewIndexCap = std::max<usize>(NeededIndices * 2ULL, InitialOverlayIndices);
        for (u32 Slot = 0; Slot < FrameRingSlots; ++Slot) {
            if (OverlayVertexBuffers[Slot].IsValid()) {
                RhiDevice.DestroyBuffer(OverlayVertexBuffers[Slot]);
            }
            if (OverlayIndexBuffers[Slot].IsValid()) {
                RhiDevice.DestroyBuffer(OverlayIndexBuffers[Slot]);
            }
            OverlayVertexBuffers[Slot] = RhiDevice.CreateBuffer(
                rhi::BufferDescription{
                    .SizeBytes = NewVertexCap * sizeof(OverlayVertex),
                    .Usage = rhi::BufferUsage::Vertex,
                    .Memory = rhi::MemoryUsage::CpuToGpu,
                    .DebugName = "OverlayDynamicVB",
                }
            );
            OverlayIndexBuffers[Slot] = RhiDevice.CreateBuffer(
                rhi::BufferDescription{
                    .SizeBytes = NewIndexCap * sizeof(u32),
                    .Usage = rhi::BufferUsage::Index,
                    .Memory = rhi::MemoryUsage::CpuToGpu,
                    .DebugName = "OverlayDynamicIB",
                }
            );
            if (!OverlayVertexBuffers[Slot].IsValid() || !OverlayIndexBuffers[Slot].IsValid()) {
                return false;
            }
        }
        OverlayVertexCapacity = NewVertexCap;
        OverlayIndexCapacity = NewIndexCap;
        return true;
    }

    bool EnsureInstanceAndIndirectCapacity(usize NeededInstances) {
        const usize Required = std::max<usize>(NeededInstances, 1u);
        if (Required <= InstanceCapacity && InstanceBuffers[0].IsValid() && IndirectBuffers[0].IsValid()) {
            return true;
        }
        PLANA_PROFILE_SCOPE("Renderer::EnsureInstanceAndIndirectCapacity::Grow");

        if (InstanceBuffers[0].IsValid() || IndirectBuffers[0].IsValid()) {
            RhiDevice.WaitIdle();
        }
        const usize NewCap = std::max<usize>(Required * 2ULL, InitialMaxInstances);
        for (u32 Slot = 0; Slot < FrameRingSlots; ++Slot) {
            if (InstanceBindless[Slot] != rhi::Device::InvalidBindlessIndex) {
                RhiDevice.UnregisterBindlessStorageBuffer(InstanceBindless[Slot]);
                InstanceBindless[Slot] = rhi::Device::InvalidBindlessIndex;
            }
            if (IndirectBindless[Slot] != rhi::Device::InvalidBindlessIndex) {
                RhiDevice.UnregisterBindlessStorageBuffer(IndirectBindless[Slot]);
                IndirectBindless[Slot] = rhi::Device::InvalidBindlessIndex;
            }
            if (InstanceBuffers[Slot].IsValid()) {
                RhiDevice.DestroyBuffer(InstanceBuffers[Slot]);
            }
            if (IndirectBuffers[Slot].IsValid()) {
                RhiDevice.DestroyBuffer(IndirectBuffers[Slot]);
            }

            InstanceBuffers[Slot] = RhiDevice.CreateBuffer(
                rhi::BufferDescription{
                    .SizeBytes = NewCap * sizeof(GpuInstanceData),
                    .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
                    .Memory = rhi::MemoryUsage::CpuToGpu,
                    .DebugName = "PbrInstanceBuffer",
                }
            );
            IndirectBuffers[Slot] = RhiDevice.CreateBuffer(
                rhi::BufferDescription{
                    .SizeBytes = NewCap * interop::IndirectViewCount * sizeof(rhi::DrawIndexedIndirectCommand),
                    .Usage =
                        rhi::BufferUsage::Storage | rhi::BufferUsage::Indirect | rhi::BufferUsage::ShaderDeviceAddress,
                    .Memory = rhi::MemoryUsage::GpuOnly,
                    .DebugName = "PbrIndirectCommandBuffer",
                }
            );
            if (!InstanceBuffers[Slot].IsValid() || !IndirectBuffers[Slot].IsValid()) {
                return false;
            }

            InstanceBindless[Slot] = RhiDevice.RegisterBindlessStorageBuffer(InstanceBuffers[Slot]);
            IndirectBindless[Slot] = RhiDevice.RegisterBindlessStorageBuffer(IndirectBuffers[Slot]);
        }

        InstanceCapacity = NewCap;
        return true;
    }

    bool EnsureBonePaletteCapacity(usize NeededMatrices) {
        const usize Required = std::max<usize>(NeededMatrices, 64u);
        if (Required <= BonePaletteCapacity && BonePaletteBuffers[0].IsValid()) {
            return true;
        }
        PLANA_PROFILE_SCOPE("Renderer::EnsureBonePaletteCapacity::Grow");
        if (BonePaletteBuffers[0].IsValid()) {
            RhiDevice.WaitIdle();
        }
        const usize NewCap = std::max<usize>(Required * 2ULL, 512ULL);
        for (u32 Slot = 0; Slot < FrameRingSlots; ++Slot) {
            if (BonePaletteBindless[Slot] != rhi::Device::InvalidBindlessIndex) {
                RhiDevice.UnregisterBindlessStorageBuffer(BonePaletteBindless[Slot]);
                BonePaletteBindless[Slot] = rhi::Device::InvalidBindlessIndex;
            }
            if (BonePaletteBuffers[Slot].IsValid()) {
                RhiDevice.DestroyBuffer(BonePaletteBuffers[Slot]);
            }
            BonePaletteBuffers[Slot] = RhiDevice.CreateBuffer(
                rhi::BufferDescription{
                    .SizeBytes = NewCap * sizeof(core::Mat4),
                    .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
                    .Memory = rhi::MemoryUsage::CpuToGpu,
                    .DebugName = "PbrBonePaletteBuffer",
                }
            );
            if (!BonePaletteBuffers[Slot].IsValid()) {
                return false;
            }
            BonePaletteBindless[Slot] = RhiDevice.RegisterBindlessStorageBuffer(BonePaletteBuffers[Slot]);
        }
        BonePaletteCapacity = NewCap;
        return true;
    }

    bool EnsureActiveMorphCapacity(usize NeededChannels) {
        const usize Required = std::max<usize>(NeededChannels, 64u);
        if (Required <= ActiveMorphCapacity && ActiveMorphBuffers[0].IsValid()) {
            return true;
        }
        PLANA_PROFILE_SCOPE("Renderer::EnsureActiveMorphCapacity::Grow");
        if (ActiveMorphBuffers[0].IsValid()) {
            RhiDevice.WaitIdle();
        }
        const usize NewCap = std::max<usize>(Required * 2ULL, 256ULL);
        for (u32 Slot = 0; Slot < FrameRingSlots; ++Slot) {
            if (ActiveMorphBindless[Slot] != rhi::Device::InvalidBindlessIndex) {
                RhiDevice.UnregisterBindlessStorageBuffer(ActiveMorphBindless[Slot]);
                ActiveMorphBindless[Slot] = rhi::Device::InvalidBindlessIndex;
            }
            if (ActiveMorphBuffers[Slot].IsValid()) {
                RhiDevice.DestroyBuffer(ActiveMorphBuffers[Slot]);
            }
            ActiveMorphBuffers[Slot] = RhiDevice.CreateBuffer(
                rhi::BufferDescription{
                    .SizeBytes = NewCap * sizeof(GpuActiveMorphChannel),
                    .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
                    .Memory = rhi::MemoryUsage::CpuToGpu,
                    .DebugName = "PbrActiveMorphBuffer",
                }
            );
            if (!ActiveMorphBuffers[Slot].IsValid()) {
                return false;
            }
            ActiveMorphBindless[Slot] = RhiDevice.RegisterBindlessStorageBuffer(ActiveMorphBuffers[Slot]);
        }
        ActiveMorphCapacity = NewCap;
        return true;
    }

    bool EnsureLocalShadowAtlas(u32 Resolution) {
        if (LocalShadowAtlasTexture.IsValid() && LocalShadowAtlasResolution == Resolution) {
            return true;
        }
        PLANA_PROFILE_SCOPE("Renderer::EnsureLocalShadowAtlas");
        if (LocalShadowAtlasTexture.IsValid()) {
            RhiDevice.WaitIdle();
        }
        if (LocalShadowAtlasBindless != rhi::Device::InvalidBindlessIndex) {
            RhiDevice.UnregisterBindlessShadowArray(LocalShadowAtlasBindless);
            LocalShadowAtlasBindless = rhi::Device::InvalidBindlessIndex;
        }
        if (LocalShadowAtlasTexture.IsValid()) {
            RhiDevice.DestroyTexture(LocalShadowAtlasTexture);
            LocalShadowAtlasTexture = {};
        }
        LocalShadowAtlasTexture = RhiDevice.CreateTexture(
            rhi::TextureDescription{
                .Width = Resolution,
                .Height = Resolution,
                .MipLevels = 1,
                .ArrayLayers = 1,
                .Dimension = rhi::TextureDimension::Texture2DArray,
                .PixelFormat = rhi::Format::D32Float,
                .Usage = rhi::TextureUsage::DepthStencilAttachment | rhi::TextureUsage::Sampled,
                .DebugName = "LocalShadowAtlas",
            }
        );
        if (!LocalShadowAtlasTexture.IsValid()) {
            LocalShadowAtlasResolution = 0;
            return false;
        }
        LocalShadowAtlasBindless = RhiDevice.RegisterBindlessShadowArray(LocalShadowAtlasTexture, ShadowCompareSampler);
        LocalShadowAtlasResolution = Resolution;
        LocalShadowAtlasState = rhi::ResourceState::Undefined;
        return LocalShadowAtlasBindless != rhi::Device::InvalidBindlessIndex;
    }

    // True when light Index's bounding sphere (CpuLightSpheres, view space) can reach the view frustum.
    [[nodiscard]] bool IsLightSphereInFrustum(u32 Index, const CameraData& Camera) const {
        const f32 HalfFovSlopeY = std::tan(Camera.FovYRadians * 0.5f);
        const f32 HalfFovSlopeX = HalfFovSlopeY * ((Camera.AspectRatio > 1.0e-4f) ? Camera.AspectRatio : 1.0f);
        const f32 SecantX = std::sqrt(1.0f + (HalfFovSlopeX * HalfFovSlopeX));
        const f32 SecantY = std::sqrt(1.0f + (HalfFovSlopeY * HalfFovSlopeY));
        const LightClusterSphere& Sphere = CpuLightSpheres[Index];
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
    void MarkBeamLights(const CameraData& Camera) {
        CpuFogParams.BeamCount = 0;
        const RenderVolumetricSettings& Fog = ActiveScene.Volumetrics;
        if (!Fog.Enabled || !Fog.SpotBeamsEnabled || Fog.BeamMaxLights == 0u) {
            return;
        }
        const std::vector<RenderLocalLight>& Lights = ActiveScene.LocalLights;
        BeamCandidates.clear();
        for (u32 Index = 0; Index < static_cast<u32>(Lights.size()); ++Index) {
            const RenderLocalLight& Light = Lights[Index];
            if (Light.Type != RenderLocalLightType::Spot || Light.VolumetricScale <= 0.0f ||
                !IsLightSphereInFrustum(Index, Camera)) {
                continue;
            }
            const f32 Distance = std::max(glm::length(core::Vec3(CpuLocalLights[Index].PositionAndRange)), 0.5f);
            BeamCandidates.push_back(
                LocalShadowCandidate{.LightIndex = Index, .Priority = std::max(Light.RangeM, 0.01f) / Distance}
            );
        }
        std::ranges::stable_sort(BeamCandidates, [](const LocalShadowCandidate& Lhs, const LocalShadowCandidate& Rhs) {
            return Lhs.Priority > Rhs.Priority;
        });
        const u32 MaxBeams = std::min<u32>(Fog.BeamMaxLights, static_cast<u32>(CpuFogParams.BeamLightIndices.size()));
        for (const LocalShadowCandidate& Candidate : BeamCandidates) {
            if (CpuFogParams.BeamCount >= MaxBeams) {
                break;
            }
            CpuLocalLights[Candidate.LightIndex].RadianceAndType.w = 2.0f;
            CpuFogParams.BeamLightIndices[CpuFogParams.BeamCount++] = Candidate.LightIndex;
        }
    }

    bool EnsureFogVolume(usize Cells) {
        if (Cells <= FogVolumeCells && FogIntegrated.IsValid()) {
            return true;
        }
        PLANA_PROFILE_SCOPE("Renderer::EnsureFogVolume");
        if (FogIntegrated.IsValid()) {
            RhiDevice.WaitIdle();
        }
        const auto ReleaseBuffer = [this](rhi::BufferHandle& Buffer, u32& Bindless) {
            if (Bindless != rhi::Device::InvalidBindlessIndex) {
                RhiDevice.UnregisterBindlessStorageBuffer(Bindless);
                Bindless = rhi::Device::InvalidBindlessIndex;
            }
            if (Buffer.IsValid()) {
                RhiDevice.DestroyBuffer(Buffer);
                Buffer = {};
            }
        };
        const auto CreateBuffer = [this, Cells](rhi::BufferHandle& Buffer, u32& Bindless, const char* Name) {
            Buffer = RhiDevice.CreateBuffer(
                rhi::BufferDescription{
                    .SizeBytes = Cells * sizeof(core::Vec4),
                    .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
                    .Memory = rhi::MemoryUsage::GpuOnly,
                    .DebugName = Name,
                }
            );
            if (!Buffer.IsValid()) {
                return false;
            }
            Bindless = RhiDevice.RegisterBindlessStorageBuffer(Buffer);
            return Bindless != rhi::Device::InvalidBindlessIndex;
        };
        for (u32 Index = 0; Index < 2u; ++Index) {
            ReleaseBuffer(FogScatter[Index], FogScatterBindless[Index]);
        }
        ReleaseBuffer(FogIntegrated, FogIntegratedBindless);
        ReleaseBuffer(FogRaw, FogRawBindless);
        FogVolumeCells = 0;
        FogHistoryValid = false;
        if (!CreateBuffer(FogScatter[0], FogScatterBindless[0], "FogScatter0") ||
            !CreateBuffer(FogScatter[1], FogScatterBindless[1], "FogScatter1") ||
            !CreateBuffer(FogIntegrated, FogIntegratedBindless, "FogIntegrated") ||
            !CreateBuffer(FogRaw, FogRawBindless, "FogRaw")) {
            return false;
        }
        FogScatterStates = {rhi::ResourceState::Undefined, rhi::ResourceState::Undefined};
        FogIntegratedState = rhi::ResourceState::Undefined;
        FogRawState = rhi::ResourceState::Undefined;
        FogVolumeCells = Cells;
        return true;
    }

    // Relative change of the lights' fog in-scatter weights since the last call (0 = same lights, 1 = all
    // different or the light list changed), and remembers this frame's weights.
    [[nodiscard]] f32 FogLightChange(const RenderVolumetricSettings& Fog) {
        const auto Luma = [](const core::Vec3& Color) {
            return (0.2126f * Color.x) + (0.7152f * Color.y) + (0.0722f * Color.z);
        };
        std::vector<f32> Signature;
        Signature.reserve(ActiveScene.LocalLights.size() + 1u);
        Signature.push_back(
            std::max(Luma(ActiveScene.Environment.SunColor) * ActiveScene.Environment.SunIntensity, 0.0f) *
            Fog.SunScatterScale
        );
        for (const RenderLocalLight& Light : ActiveScene.LocalLights) {
            Signature.push_back(
                std::max(Luma(Light.Color) * Light.Intensity * Light.VolumetricScale, 0.0f) * Fog.LocalLightScatterScale
            );
        }
        f32 Change = 1.0f;
        if (Signature.size() == FogLightSignature.size()) {
            f32 Diff = 0.0f;
            f32 Total = 0.0f;
            for (usize Index = 0; Index < Signature.size(); ++Index) {
                Diff += std::abs(Signature[Index] - FogLightSignature[Index]);
                Total += std::max(Signature[Index], FogLightSignature[Index]);
            }
            Change = (Total > 1e-6f) ? (Diff / Total) : 0.0f;
        }
        FogLightSignature = std::move(Signature);
        return Change;
    }

    // Fills CpuFogParams (grid, medium, temporal reprojection) and uploads it. FogActive stays false when the scene
    // has no volumetric fog.
    bool PrepareVolumetrics(const CameraData& Camera, u32 RingSlot, u32 ViewW, u32 ViewH) {
        FogActive = false;
        const RenderVolumetricSettings& Fog = ActiveScene.Volumetrics;
        if (!Fog.Enabled || IsRawVisualizationMode(ActiveScene.PostProcess.VisualizationMode)) {
            FogHistoryValid = false;
            return true;
        }
        const u32 Tile = std::clamp(Fog.FroxelTileSizePixels, 4u, 32u);
        const u32 GridX = (std::max(ViewW, 1u) + Tile - 1u) / Tile;
        const u32 GridY = (std::max(ViewH, 1u) + Tile - 1u) / Tile;
        const u32 GridZ = std::clamp(Fog.FroxelSlices, 8u, 256u);
        if (!EnsureFogVolume(static_cast<usize>(GridX) * GridY * GridZ)) {
            return false;
        }
        const f32 Near = std::max(Camera.NearPlane, 0.05f);
        const f32 Far = std::max(std::min(Fog.MaxDistanceM, Camera.FarPlane), Near * 2.0f);
        const f32 LogRatio = std::log(Far / Near);
        const core::Vec4 DepthParams{Near, Far, LogRatio, 1.0f / LogRatio};
        const bool SameLayout =
            FogHistoryGrid == std::array<u32, 3>{GridX, GridY, GridZ} && FogHistoryDepthParams == DepthParams;
        bool HistoryValid = FogHistoryValid && SameLayout && HasPreviousCamera && Fog.TemporalBlend > 0.0f;
        // StableFroxels: a light switched, flashed or dimmed this frame (a stage cue) drops the history outright.
        // The neighborhood clamp alone leaves a tail where the beam's spatial gradient widens the clamp box.
        const f32 LightChange = FogLightChange(Fog);
        if (Fog.StableFroxels && LightChange > FogLightResetThreshold) {
            HistoryValid = false;
        }

        const glm::dvec3 OriginDelta(
            Camera.WorldOrigin.X - PreviousCameraOrigin.X,
            Camera.WorldOrigin.Y - PreviousCameraOrigin.Y,
            Camera.WorldOrigin.Z - PreviousCameraOrigin.Z
        );
        const u32 JitterIndex = static_cast<u32>((TemporalFrame() % 16ULL) + 1ULL);
        CpuFogParams.ViewToCameraRelative = glm::inverse(Camera.ComputeCameraRelativeView());
        CpuFogParams.PreviousViewProjFromCurrent =
            PreviousUnjitteredViewProj * glm::translate(core::Mat4{1.0f}, core::Vec3(OriginDelta));
        CpuFogParams.GridX = GridX;
        CpuFogParams.GridY = GridY;
        CpuFogParams.GridZ = GridZ;
        CpuFogParams.TilePixels = Tile;
        CpuFogParams.DepthParams = DepthParams;
        CpuFogParams.AlbedoAndDensity = core::Vec4{Fog.Albedo, Fog.Density};
        CpuFogParams.HeightFog = core::Vec4{
            Fog.HeightDensity,
            static_cast<f32>(Fog.HeightBaseY - Camera.WorldOrigin.Y),
            Fog.HeightFalloff,
            std::clamp(Fog.Anisotropy, -0.95f, 0.95f),
        };
        CpuFogParams.LightScales = core::Vec4{
            Fog.SunScatterScale,
            Fog.LocalLightScatterScale,
            HistoryValid ? std::clamp(Fog.TemporalBlend, 0.0f, 0.98f) : 0.0f,
            HistoryValid ? 1.0f : 0.0f,
        };
        CpuFogParams.AmbientAndJitter =
            core::Vec4{Fog.AmbientRadiance, (Fog.TemporalBlend > 0.0f) ? HaltonSequence(JitterIndex, 2u) : 0.5f};
        CpuFogParams.BeamSteps = std::clamp(Fog.BeamSteps, 4u, 128u);
        CpuFogParams.Flags = static_cast<u32>(Fog.BeamMethod) & 3u;
        if (Fog.StableFroxels) {
            CpuFogParams.Flags |= FogFlagStableFroxels;
            if (Fog.TemporalBlend > 0.0f) {
                CpuFogParams.Flags |= FogFlagXyJitter;
            }
        }
        CpuFogParams.FrameIndex = static_cast<u32>(TemporalFrame() & 0xFFFFFFFFULL);
        if (!FogParamsRing.Ensure(RhiDevice, sizeof(GpuFogParams), "FogParams")) {
            return false;
        }
        FogParamsRing.Upload(RhiDevice, RingSlot, &CpuFogParams, sizeof(GpuFogParams));

        FogCurrentIndex = static_cast<u32>(RenderedFrames % 2ULL);
        FogHistoryGrid = {GridX, GridY, GridZ};
        FogHistoryDepthParams = DepthParams;
        FogActive = true;
        return true;
    }

    // Picks the CastShadows spot and point lights that get atlas tiles this frame and builds their view-projections.
    // Fills LocalShadowViews / CpuLocalShadows and writes each light's first tile index into SpotParams.w (a point
    // light's six cube faces follow in LocalShadowPointFaceCount order).
    bool PrepareLocalShadows(const CameraData& Camera) {
        LocalShadowViews.clear();
        CpuLocalShadows.clear();
        ShadowCandidates.clear();
        const RenderLocalLightSettings& Settings = ActiveScene.LocalLightSettings;
        if (Settings.MaxShadowedLights == 0u) {
            return true;
        }
        const std::vector<RenderLocalLight>& Lights = ActiveScene.LocalLights;
        for (u32 Index = 0; Index < static_cast<u32>(Lights.size()); ++Index) {
            const RenderLocalLight& Light = Lights[Index];
            // Skip lights whose reach cannot touch the view frustum.
            if (!Light.CastShadows || !IsLightSphereInFrustum(Index, Camera)) {
                continue;
            }
            const core::Vec3 Position = core::Vec3(CpuLocalLights[Index].PositionAndRange);
            const f32 Distance = std::max(glm::length(Position), 0.5f);
            ShadowCandidates.push_back(
                LocalShadowCandidate{
                    .LightIndex = Index,
                    .Priority = std::max(Light.RangeM, 0.01f) / Distance,
                    .IsPoint = Light.Type == RenderLocalLightType::Point,
                }
            );
        }
        AllocateLocalShadowTiles(
            ShadowCandidates,
            Settings.MaxShadowedLights,
            interop::LocalShadowViewCount,
            Settings.ShadowAtlasResolution,
            ShadowTiles
        );
        if (ShadowTiles.empty()) {
            return true;
        }
        if (!EnsureLocalShadowAtlas(Settings.ShadowAtlasResolution)) {
            return false;
        }

        const f32 AtlasF = static_cast<f32>(LocalShadowAtlasResolution);
        for (const LocalShadowTile& Tile : ShadowTiles) {
            GpuLocalLight& Gpu = CpuLocalLights[Tile.LightIndex];
            const core::Mat4 ViewProj = BuildLocalShadowViewProj(Lights[Tile.LightIndex], Gpu, Tile);
            if (Tile.Face == 0u) {
                Gpu.SpotParams.w = static_cast<f32>(LocalShadowViews.size());
            }
            CpuLocalShadows.push_back(
                GpuLocalShadow{
                    .CameraRelativeViewProj = ViewProj,
                    .AtlasRect = core::Vec4{
                        static_cast<f32>(Tile.X) / AtlasF,
                        static_cast<f32>(Tile.Y) / AtlasF,
                        static_cast<f32>(Tile.Size) / AtlasF,
                        static_cast<f32>(Tile.Size) / AtlasF,
                    },
                }
            );
            LocalShadowViews.push_back(
                LocalShadowView{.ViewProj = ViewProj, .X = Tile.X, .Y = Tile.Y, .Size = Tile.Size}
            );
        }
        return true;
    }

    // Camera-relative view-projection of one shadow tile: the spot cone, or one cube face of a point light. Point
    // faces widen past 90 degrees by PointShadowGuardTexels on each edge so 3x3 PCF near a face edge stays inside
    // the face's own tile (LocalLighting.slang uses the same guard).
    [[nodiscard]] static core::Mat4 BuildLocalShadowViewProj(
        const RenderLocalLight& Light,
        const GpuLocalLight& Gpu,
        const LocalShadowTile& Tile
    ) {
        constexpr f32 PointShadowGuardTexels = 3.0f;
        const core::Vec3 Position = core::Vec3(Gpu.PositionAndRange);
        const f32 Range = Gpu.PositionAndRange.w;
        const f32 NearPlane = std::max(0.05f, Range * 0.002f);
        if (Light.Type == RenderLocalLightType::Point) {
            static constexpr std::array<core::Vec3, LocalShadowPointFaceCount> FaceDirections{
                core::Vec3{1.0f, 0.0f, 0.0f},
                core::Vec3{-1.0f, 0.0f, 0.0f},
                core::Vec3{0.0f, 1.0f, 0.0f},
                core::Vec3{0.0f, -1.0f, 0.0f},
                core::Vec3{0.0f, 0.0f, 1.0f},
                core::Vec3{0.0f, 0.0f, -1.0f},
            };
            const core::Vec3 Direction = FaceDirections[std::min(Tile.Face, LocalShadowPointFaceCount - 1u)];
            const core::Vec3 Up =
                (std::abs(Direction.y) > 0.5f) ? core::Vec3{0.0f, 0.0f, 1.0f} : core::Vec3{0.0f, 1.0f, 0.0f};
            const f32 TangentHalfFov =
                1.0f + (2.0f * PointShadowGuardTexels / static_cast<f32>(std::max(Tile.Size, 8u)));
            return glm::perspectiveRH_ZO(2.0f * std::atan(TangentHalfFov), 1.0f, NearPlane, Range) *
                glm::lookAtRH(Position, Position + Direction, Up);
        }
        const core::Vec3 Direction = core::Vec3(Gpu.DirectionAndCosOuter);
        const core::Vec3 Up =
            (std::abs(Direction.y) > 0.99f) ? core::Vec3{0.0f, 0.0f, 1.0f} : core::Vec3{0.0f, 1.0f, 0.0f};
        const f32 FovY = std::min((Light.OuterConeRadians * 2.0f) + glm::radians(2.0f), glm::radians(176.0f));
        return glm::perspectiveRH_ZO(FovY, 1.0f, NearPlane, Range) * glm::lookAtRH(Position, Position + Direction, Up);
    }

    // Builds the camera-relative light list and its clusters for this frame and fills the Globals light block.
    // No local lights: LocalLightCount stays 0 and nothing is uploaded.
    bool PrepareLocalLights(const CameraData& Camera, u32 RingSlot, GpuSceneGlobals& Globals) {
        const std::vector<RenderLocalLight>& Lights = ActiveScene.LocalLights;
        LastToonKeyLightIndex = 0xFFFFFFFFu;
        CpuFogParams.BeamCount = 0;
        CpuLocalLights.clear();
        CpuLightSpheres.clear();
        const core::Mat4 View = Camera.ComputeCameraRelativeView();
        for (const RenderLocalLight& Light : Lights) {
            const core::Vec3 Position = Light.WorldPosition.ToCameraRelative(Camera.WorldOrigin);
            const f32 Range = std::max(Light.RangeM, 0.01f);
            const f32 LengthSquared = glm::dot(Light.Direction, Light.Direction);
            const core::Vec3 Direction =
                (LengthSquared > 1e-8f) ? (Light.Direction / std::sqrt(LengthSquared)) : core::Vec3{0.0f, 0.0f, 1.0f};
            const bool IsSpot = Light.Type == RenderLocalLightType::Spot;
            const f32 CosOuter = IsSpot ? std::cos(Light.OuterConeRadians) : -1.0f;
            const f32 CosInner = IsSpot ? std::cos(Light.InnerConeRadians) : 1.0f;
            if (IsSpot && Light.ToonKeyLight && LastToonKeyLightIndex == 0xFFFFFFFFu) {
                LastToonKeyLightIndex = static_cast<u32>(CpuLocalLights.size());
            }
            CpuLocalLights.push_back(
                GpuLocalLight{
                    .PositionAndRange = core::Vec4{Position, Range},
                    .RadianceAndType = core::Vec4{Light.Color * std::max(Light.Intensity, 0.0f), IsSpot ? 1.0f : 0.0f},
                    .DirectionAndCosOuter = core::Vec4{Direction, CosOuter},
                    .SpotParams = core::Vec4{
                        CosInner,
                        1.0f / std::max(CosInner - CosOuter, 1.0e-4f),
                        Light.VolumetricScale,
                        -1.0f,
                    },
                }
            );
            LightClusterSphere Sphere{.ViewCenter = Position, .Radius = Range};
            if (IsSpot) {
                Sphere = ComputeSpotBoundingSphere(Position, Direction, Range, Light.OuterConeRadians);
            }
            Sphere.ViewCenter = core::Vec3(View * core::Vec4{Sphere.ViewCenter, 1.0f});
            CpuLightSpheres.push_back(Sphere);
        }

        const LightClusterView ClusterView{
            .HalfFovSlopeY = std::tan(Camera.FovYRadians * 0.5f),
            .AspectRatio = Camera.AspectRatio,
            .NearPlane = Camera.NearPlane,
            .FarPlane = Camera.FarPlane,
        };
        BuildLightClusters(ClusterGrid, ClusterView, CpuLightSpheres, ClusterScratch);
        LastClusterStats = ClusterScratch.Stats;

        Globals.ClusterTilesX = ClusterGrid.TilesX;
        Globals.ClusterTilesY = ClusterGrid.TilesY;
        Globals.ClusterSlices = ClusterGrid.Slices;
        Globals.ClusterZParams = core::Vec4{ClusterScratch.ZScale, ClusterScratch.ZBias, 0.0f, 0.0f};
        if (CpuLocalLights.empty()) {
            LocalShadowViews.clear();
            return true;
        }
        if (!PrepareLocalShadows(Camera)) {
            return false;
        }
        if (!LocalShadowViews.empty()) {
            const usize ShadowBytes = CpuLocalShadows.size() * sizeof(GpuLocalShadow);
            if (!LocalShadowRing.Ensure(RhiDevice, ShadowBytes, "LocalShadowBuffer")) {
                return false;
            }
            LocalShadowRing.Upload(RhiDevice, RingSlot, CpuLocalShadows.data(), ShadowBytes);
            Globals.LocalShadowBufferBindless = LocalShadowRing.Bindless[RingSlot];
            Globals.LocalShadowAtlasBindless = LocalShadowAtlasBindless;
            Globals.LocalShadowCount = static_cast<u32>(LocalShadowViews.size());
            Globals.LocalShadowAtlasTexel = 1.0f / static_cast<f32>(LocalShadowAtlasResolution);
        }

        MarkBeamLights(Camera);
        const usize LightBytes = CpuLocalLights.size() * sizeof(GpuLocalLight);
        const usize GridBytes = ClusterScratch.ClusterOffsetCount.size() * sizeof(u32);
        const usize IndexBytes = std::max<usize>(ClusterScratch.LightIndices.size(), 1u) * sizeof(u32);
        if (!LocalLightRing.Ensure(RhiDevice, LightBytes, "LocalLightBuffer") ||
            !ClusterGridRing.Ensure(RhiDevice, GridBytes, "LightClusterGrid") ||
            !ClusterIndexRing.Ensure(RhiDevice, IndexBytes, "LightClusterIndices")) {
            return false;
        }
        LocalLightRing.Upload(RhiDevice, RingSlot, CpuLocalLights.data(), LightBytes);
        ClusterGridRing.Upload(RhiDevice, RingSlot, ClusterScratch.ClusterOffsetCount.data(), GridBytes);
        ClusterIndexRing.Upload(
            RhiDevice,
            RingSlot,
            ClusterScratch.LightIndices.data(),
            ClusterScratch.LightIndices.size() * sizeof(u32)
        );

        Globals.LocalLightBufferBindless = LocalLightRing.Bindless[RingSlot];
        Globals.ClusterGridBindless = ClusterGridRing.Bindless[RingSlot];
        Globals.ClusterLightIndexBindless = ClusterIndexRing.Bindless[RingSlot];
        Globals.LocalLightCount = static_cast<u32>(CpuLocalLights.size());
        Globals.ToonKeyLightIndex = LastToonKeyLightIndex;
        return true;
    }

    bool PrepareParticles(const CameraData& Camera, u32 RingSlot);
    void ReadParticleLiveCounts(u32 RingSlot);
    [[nodiscard]] bool LayOutParticleSlots();
    [[nodiscard]] bool EnsureParticleBuffers(u32 SlotCapacity, u32 SortCount);
    void BuildParticleEmitters(const CameraData& Camera, bool Simulate, u32 RingSlot);
    // Bindless index of the emitter's texture (loaded on first use), ParticleNoTexture when it has none or the texture
    // cannot be loaded (then it draws round dots).
    [[nodiscard]] u32 ResolveParticleTexture(const RenderParticleEmitter& Emitter);

    bool EnsureShadowMapArray(u32 DesiredResolution) {
        const u32 ClampedResolution = std::clamp(DesiredResolution, 256u, 4096u);
        if (ShadowArrayTexture.IsValid() && ShadowMapResolution == ClampedResolution) {
            return true;
        }
        PLANA_PROFILE_SCOPE("Renderer::EnsureShadowMapArray::Recreate");

        if (ShadowArrayBindless != rhi::Device::InvalidBindlessIndex) {
            RhiDevice.UnregisterBindlessShadowArray(ShadowArrayBindless);
            ShadowArrayBindless = rhi::Device::InvalidBindlessIndex;
        }
        if (ShadowArrayTexture.IsValid()) {
            RhiDevice.DestroyTexture(ShadowArrayTexture);
            ShadowArrayTexture = {};
        }

        ShadowArrayTexture = RhiDevice.CreateTexture(
            rhi::TextureDescription{
                .Width = ClampedResolution,
                .Height = ClampedResolution,
                .MipLevels = 1,
                .ArrayLayers = 4,
                .Dimension = rhi::TextureDimension::Texture2DArray,
                .PixelFormat = rhi::Format::D32Float,
                .Usage = rhi::TextureUsage::DepthStencilAttachment | rhi::TextureUsage::Sampled,
                .DebugName = "CsmShadowDepthArray",
            }
        );
        if (!ShadowArrayTexture.IsValid()) {
            return false;
        }

        ShadowArrayBindless = RhiDevice.RegisterBindlessShadowArray(ShadowArrayTexture, ShadowCompareSampler);
        ShadowMapResolution = ClampedResolution;
        ShadowArrayState = rhi::ResourceState::Undefined;
        return ShadowArrayBindless != rhi::Device::InvalidBindlessIndex;
    }

    // NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
    bool RecreateViewportTargets(u32 NewViewW, u32 NewViewH) {
        NewViewW = std::max(1u, NewViewW);
        NewViewH = std::max(1u, NewViewH);
        if (HdrSceneColor.IsValid() && ViewportWidth == NewViewW && ViewportHeight == NewViewH) {
            return true;
        }
        PLANA_PROFILE_SCOPE("Renderer::RecreateViewportTargets");

        if (ViewportColor.IsValid() || HdrSceneColor.IsValid()) {
            RhiDevice.WaitIdle();
        }
        // Keep ViewportColorBindless stable across docked viewport resizes so UI draw commands
        // recorded during RenderSync never sample a swapped Bindless slot.
        if (ViewportColor.IsValid()) {
            RhiDevice.DestroyTexture(ViewportColor);
            ViewportColor = {};
        }
        if (ViewportDepth.IsValid()) {
            RhiDevice.DestroyTexture(ViewportDepth);
            ViewportDepth = {};
        }
        UnregisterAndDestroyTexture(HdrSceneColor, HdrSceneBindless);
        UnregisterAndDestroyTexture(VelocityTexture, VelocityBindless);
        UnregisterAndDestroyTexture(LdrPostTemporary, LdrPostTemporaryBindless);
        UnregisterAndDestroyTexture(SelectionMaskTexture, SelectionMaskBindless);
        UnregisterAndDestroyTexture(ParticleReactiveTexture, ParticleReactiveBindless);
        for (u32 Index = 0; Index < 2u; ++Index) {
            UnregisterAndDestroyTexture(TaaHistory[Index], TaaHistoryBindless[Index]);
            TaaHistoryStates[Index] = rhi::ResourceState::Undefined;
        }
        UnregisterAndDestroyTexture(PrepassDepth, PrepassDepthBindless);
        for (u32 Index = 0; Index < 2u; ++Index) {
            UnregisterAndDestroyTexture(ScreenOcclusion[Index], ScreenOcclusionBindless[Index]);
            ScreenOcclusionStates[Index] = rhi::ResourceState::Undefined;
        }
        UnregisterAndDestroyTexture(DofColor, DofColorBindless);
        UnregisterAndDestroyTexture(MotionBlurColor, MotionBlurColorBindless);
        DestroyBloomChain(BloomChain);
        DestroyBloomChain(DiffusionChain);
        PrepassDepthState = rhi::ResourceState::Undefined;
        DofColorState = rhi::ResourceState::Undefined;
        MotionBlurColorState = rhi::ResourceState::Undefined;
        ViewportColorState = rhi::ResourceState::Undefined;
        ViewportDepthState = rhi::ResourceState::Undefined;
        HdrColorState = rhi::ResourceState::Undefined;
        VelocityState = rhi::ResourceState::Undefined;
        LdrTemporaryState = rhi::ResourceState::Undefined;
        SelectionMaskState = rhi::ResourceState::Undefined;
        ParticleReactiveState = rhi::ResourceState::Undefined;
        TaaHistoryValid = false;
        HasPreviousCamera = false;

        ViewportColor = RhiDevice.CreateTexture(
            rhi::TextureDescription{
                .Width = NewViewW,
                .Height = NewViewH,
                .PixelFormat = rhi::Format::RGBA8Unorm,
                .Usage =
                    rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferSource,
                .DebugName = "ViewportColorTarget",
            }
        );
        ViewportDepth = RhiDevice.CreateTexture(
            rhi::TextureDescription{
                .Width = NewViewW,
                .Height = NewViewH,
                .PixelFormat = rhi::Format::D32Float,
                .Usage = rhi::TextureUsage::DepthStencilAttachment | rhi::TextureUsage::Sampled,
                .DebugName = "ViewportDepthTarget",
            }
        );
        if (ViewportDepthBindless == rhi::Device::InvalidBindlessIndex) {
            ViewportDepthBindless = RhiDevice.RegisterBindlessTexture(ViewportDepth, NearestClampSampler);
        } else {
            RhiDevice.UpdateBindlessTexture(ViewportDepthBindless, ViewportDepth, NearestClampSampler);
        }

        // Optional targets: failure only disables the dependent effect, never the renderer.
        PrepassDepth = RhiDevice.CreateTexture(
            rhi::TextureDescription{
                .Width = NewViewW,
                .Height = NewViewH,
                .PixelFormat = rhi::Format::D32FloatS8Uint,
                .Usage = rhi::TextureUsage::DepthStencilAttachment | rhi::TextureUsage::Sampled,
                .DebugName = "DepthStencilPrepassTarget",
            }
        );
        if (PrepassDepth.IsValid()) {
            PrepassDepthBindless = RhiDevice.RegisterBindlessTexture(PrepassDepth, NearestClampSampler);
        }
        for (u32 Index = 0; Index < 2u; ++Index) {
            ScreenOcclusion[Index] = RhiDevice.CreateTexture(
                rhi::TextureDescription{
                    .Width = NewViewW,
                    .Height = NewViewH,
                    .PixelFormat = rhi::Format::RG16Float,
                    .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                    .DebugName = (Index == 0u) ? "ScreenOcclusionRawTarget" : "ScreenOcclusionTarget",
                }
            );
            if (ScreenOcclusion[Index].IsValid()) {
                ScreenOcclusionBindless[Index] =
                    RhiDevice.RegisterBindlessTexture(ScreenOcclusion[Index], NearestClampSampler);
            }
        }
        DofColor = RhiDevice.CreateTexture(
            rhi::TextureDescription{
                .Width = NewViewW,
                .Height = NewViewH,
                .PixelFormat = rhi::Format::RGBA16Float,
                .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                .DebugName = "BokehDofColorTarget",
            }
        );
        if (DofColor.IsValid()) {
            DofColorBindless = RhiDevice.RegisterBindlessTexture(DofColor, LinearClampSampler);
        }
        MotionBlurColor = RhiDevice.CreateTexture(
            rhi::TextureDescription{
                .Width = NewViewW,
                .Height = NewViewH,
                .PixelFormat = rhi::Format::RGBA16Float,
                .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                .DebugName = "MotionBlurColorTarget",
            }
        );
        if (MotionBlurColor.IsValid()) {
            MotionBlurColorBindless = RhiDevice.RegisterBindlessTexture(MotionBlurColor, LinearClampSampler);
        }
        CreateBloomChain(BloomChain, "Bloom", NewViewW, NewViewH);
        HdrSceneColor = RhiDevice.CreateTexture(
            rhi::TextureDescription{
                .Width = NewViewW,
                .Height = NewViewH,
                .PixelFormat = rhi::Format::RGBA16Float,
                .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                .DebugName = "HdrSceneColorTarget",
            }
        );
        VelocityTexture = RhiDevice.CreateTexture(
            rhi::TextureDescription{
                .Width = NewViewW,
                .Height = NewViewH,
                .PixelFormat = rhi::Format::RG16Float,
                .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                .DebugName = "VelocityBufferTarget",
            }
        );
        LdrPostTemporary = RhiDevice.CreateTexture(
            rhi::TextureDescription{
                .Width = NewViewW,
                .Height = NewViewH,
                .PixelFormat = rhi::Format::RGBA8Unorm,
                .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                .DebugName = "LdrToneMappedTemporary",
            }
        );
        SelectionMaskTexture = RhiDevice.CreateTexture(
            rhi::TextureDescription{
                .Width = NewViewW,
                .Height = NewViewH,
                .PixelFormat = rhi::Format::R8Unorm,
                .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                .DebugName = "SelectionMaskTarget",
            }
        );
        ParticleReactiveTexture = RhiDevice.CreateTexture(
            rhi::TextureDescription{
                .Width = NewViewW,
                .Height = NewViewH,
                .PixelFormat = rhi::Format::R8Unorm,
                .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                .DebugName = "ParticleReactiveTarget",
            }
        );

        for (u32 Index = 0; Index < 2u; ++Index) {
            TaaHistory[Index] = RhiDevice.CreateTexture(
                rhi::TextureDescription{
                    .Width = NewViewW,
                    .Height = NewViewH,
                    .PixelFormat = rhi::Format::RGBA16Float,
                    .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                    .DebugName = Index == 0u ? "TaaHistoryA" : "TaaHistoryB",
                }
            );
            TaaHistoryBindless[Index] = RhiDevice.RegisterBindlessTexture(TaaHistory[Index], LinearClampSampler);
        }

        if (ViewportColorBindless == rhi::Device::InvalidBindlessIndex) {
            ViewportColorBindless = RhiDevice.RegisterBindlessTexture(ViewportColor, LinearClampSampler);
        } else {
            RhiDevice.UpdateBindlessTexture(ViewportColorBindless, ViewportColor, LinearClampSampler);
        }
        HdrSceneBindless = RhiDevice.RegisterBindlessTexture(HdrSceneColor, LinearClampSampler);
        VelocityBindless = RhiDevice.RegisterBindlessTexture(VelocityTexture, LinearClampSampler);
        LdrPostTemporaryBindless = RhiDevice.RegisterBindlessTexture(LdrPostTemporary, LinearClampSampler);
        SelectionMaskBindless = RhiDevice.RegisterBindlessTexture(SelectionMaskTexture, LinearClampSampler);
        ParticleReactiveBindless = RhiDevice.RegisterBindlessTexture(ParticleReactiveTexture, LinearClampSampler);

        ViewportWidth = NewViewW;
        ViewportHeight = NewViewH;

        return ViewportColor.IsValid() && ViewportDepth.IsValid() && HdrSceneColor.IsValid() &&
            VelocityTexture.IsValid() && LdrPostTemporary.IsValid() && SelectionMaskTexture.IsValid() &&
            ParticleReactiveTexture.IsValid() && TaaHistory[0].IsValid() && TaaHistory[1].IsValid();
    }

    bool RecreateRenderTargets(u32 NewWidth, u32 NewHeight) {
        if (NewWidth == 0 || NewHeight == 0) {
            return false;
        }
        if (SceneColor.IsValid() && TargetWidth == NewWidth && TargetHeight == NewHeight) {
            return true;
        }

        RhiDevice.WaitIdle();
        if (SceneColor.IsValid()) {
            RhiDevice.DestroyTexture(SceneColor);
            SceneColor = {};
        }
        if (SceneDepth.IsValid()) {
            RhiDevice.DestroyTexture(SceneDepth);
            SceneDepth = {};
        }
        if (ReadbackBuffer.IsValid()) {
            RhiDevice.DestroyBuffer(ReadbackBuffer);
            ReadbackBuffer = {};
        }
        SceneColorState = rhi::ResourceState::Undefined;
        SceneDepthState = rhi::ResourceState::Undefined;

        SceneColor = RhiDevice.CreateTexture(
            rhi::TextureDescription{
                .Width = NewWidth,
                .Height = NewHeight,
                .PixelFormat = rhi::Format::RGBA8Unorm,
                .Usage =
                    rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::TransferSource | rhi::TextureUsage::Sampled,
                .DebugName = "SceneColorTarget",
            }
        );
        SceneDepth = RhiDevice.CreateTexture(
            rhi::TextureDescription{
                .Width = NewWidth,
                .Height = NewHeight,
                .PixelFormat = rhi::Format::D32Float,
                .Usage = rhi::TextureUsage::DepthStencilAttachment | rhi::TextureUsage::Sampled,
                .DebugName = "SceneDepthTarget",
            }
        );
        if (SceneDepthBindless == rhi::Device::InvalidBindlessIndex) {
            SceneDepthBindless = RhiDevice.RegisterBindlessTexture(SceneDepth, NearestClampSampler);
        } else {
            RhiDevice.UpdateBindlessTexture(SceneDepthBindless, SceneDepth, NearestClampSampler);
        }
        if (SceneColorBindless == rhi::Device::InvalidBindlessIndex) {
            SceneColorBindless = RhiDevice.RegisterBindlessTexture(SceneColor, LinearClampSampler);
        } else {
            RhiDevice.UpdateBindlessTexture(SceneColorBindless, SceneColor, LinearClampSampler);
        }

        const u64 ReadbackBytes = static_cast<u64>(NewWidth) * static_cast<u64>(NewHeight) * 4ULL;
        ReadbackBuffer = RhiDevice.CreateBuffer(
            rhi::BufferDescription{
                .SizeBytes = ReadbackBytes,
                .Usage = rhi::BufferUsage::StagingDestination,
                .Memory = rhi::MemoryUsage::GpuToCpu,
                .DebugName = "SceneReadbackBuffer",
            }
        );

        TargetWidth = NewWidth;
        TargetHeight = NewHeight;

        const u32 DesiredViewW =
            (ViewportCompositionMode && RequestedViewportWidth > 0) ? RequestedViewportWidth : NewWidth;
        const u32 DesiredViewH =
            (ViewportCompositionMode && RequestedViewportHeight > 0) ? RequestedViewportHeight : NewHeight;
        if (!RecreateViewportTargets(DesiredViewW, DesiredViewH)) {
            return false;
        }

        return SceneColor.IsValid() && SceneDepth.IsValid() && ReadbackBuffer.IsValid();
    }

    void BakeIblEnvironmentIfNeeded(const core::Vec3& SafeSunDirection, const RenderEnvironmentSettings& Environment) {
        const auto VectorDiff = [](const core::Vec3& A, const core::Vec3& B) {
            return glm::length(A - B) > 0.005f;
        };
        if (!IblDirty && BrdfLutBaked && !VectorDiff(SafeSunDirection, BakedSunDirection) &&
            !VectorDiff(Environment.SkyZenithColor, BakedZenith) &&
            !VectorDiff(Environment.SkyHorizonColor, BakedHorizon) &&
            !VectorDiff(Environment.GroundColor, BakedGround)) {
            return;
        }

        PLANA_PROFILE_SCOPE("Renderer::BakeIblEnvironment");
        (void)RhiDevice.ImmediateSubmit([&](rhi::CommandList& BakeCommand) {
            // 1. Render SkyCube (4 mip levels x 6 faces)
            BakeCommand
                .TextureTransition(SkyCubeTexture, rhi::ResourceState::Undefined, rhi::ResourceState::ColorAttachment);
            BakeCommand.BindGraphicsPipeline(Pipelines.IblCubeBakePipeline);
            for (u32 Mip = 0; Mip < SkyCubeMips; ++Mip) {
                const u32 MipDimension = std::max(1u, SkyCubeDimension >> Mip);
                for (u32 Face = 0; Face < 6u; ++Face) {
                    rhi::RenderingInfo Info{};
                    Info.RenderAreaWidth = MipDimension;
                    Info.RenderAreaHeight = MipDimension;
                    Info.ColorAttachments.push_back(
                        rhi::RenderAttachment{
                            .Texture = SkyCubeTexture,
                            .LoadClear = false,
                            .Store = true,
                            .UseSubresource = true,
                            .MipLevel = Mip,
                            .ArrayLayer = Face,
                        }
                    );
                    BakeCommand.BeginRendering(Info);
                    BakeCommand.SetViewportAndScissor(MipDimension, MipDimension, false);

                    IblBakePushConstants Push{};
                    Push.SunDirectionAndRoughness = core::Vec4{SafeSunDirection, 0.0f};
                    Push.ZenithColor = core::Vec4{Environment.SkyZenithColor, 1.0f};
                    Push.HorizonColor = core::Vec4{Environment.SkyHorizonColor, 1.0f};
                    Push.GroundColor = core::Vec4{Environment.GroundColor, 1.0f};
                    Push.Mode = 0;
                    Push.FaceIndex = Face;
                    Push.SourceCubeBindless = SkyCubeBindless;
                    Push.SampleCount = 1;
                    BakeCommand.PushConstants(Pipelines.IblCubeBakePipeline, &Push, sizeof(Push), 0);
                    BakeCommand.Draw(3, 1, 0, 0);
                    BakeCommand.EndRendering();
                }
            }
            BakeCommand
                .TextureTransition(SkyCubeTexture, rhi::ResourceState::ColorAttachment, rhi::ResourceState::ShaderRead);

            // 2. Convolve Diffuse Irradiance Cubemap (32x32 x 6 faces)
            BakeCommand.TextureTransition(
                IrradianceCubeTexture,
                rhi::ResourceState::Undefined,
                rhi::ResourceState::ColorAttachment
            );
            BakeCommand.BindGraphicsPipeline(Pipelines.IblCubeBakePipeline);
            for (u32 Face = 0; Face < 6u; ++Face) {
                rhi::RenderingInfo Info{};
                Info.RenderAreaWidth = IrradianceCubeDimension;
                Info.RenderAreaHeight = IrradianceCubeDimension;
                Info.ColorAttachments.push_back(
                    rhi::RenderAttachment{
                        .Texture = IrradianceCubeTexture,
                        .LoadClear = false,
                        .Store = true,
                        .UseSubresource = true,
                        .MipLevel = 0,
                        .ArrayLayer = Face,
                    }
                );
                BakeCommand.BeginRendering(Info);
                BakeCommand.SetViewportAndScissor(IrradianceCubeDimension, IrradianceCubeDimension, false);

                IblBakePushConstants Push{};
                Push.Mode = 1;
                Push.FaceIndex = Face;
                Push.SourceCubeBindless = SkyCubeBindless;
                Push.SampleCount = 64;
                BakeCommand.PushConstants(Pipelines.IblCubeBakePipeline, &Push, sizeof(Push), 0);
                BakeCommand.Draw(3, 1, 0, 0);
                BakeCommand.EndRendering();
            }
            BakeCommand.TextureTransition(
                IrradianceCubeTexture,
                rhi::ResourceState::ColorAttachment,
                rhi::ResourceState::ShaderRead
            );

            // 3. Prefilter GGX Specular Cubemap (5 mip levels x 6 faces)
            BakeCommand.TextureTransition(
                PrefilteredCubeTexture,
                rhi::ResourceState::Undefined,
                rhi::ResourceState::ColorAttachment
            );
            BakeCommand.BindGraphicsPipeline(Pipelines.IblCubeBakePipeline);
            for (u32 Mip = 0; Mip < PrefilterCubeMips; ++Mip) {
                const u32 MipDimension = std::max(1u, PrefilterCubeDimension >> Mip);
                const f32 Roughness = static_cast<f32>(Mip) / static_cast<f32>(PrefilterCubeMips - 1u);
                for (u32 Face = 0; Face < 6u; ++Face) {
                    rhi::RenderingInfo Info{};
                    Info.RenderAreaWidth = MipDimension;
                    Info.RenderAreaHeight = MipDimension;
                    Info.ColorAttachments.push_back(
                        rhi::RenderAttachment{
                            .Texture = PrefilteredCubeTexture,
                            .LoadClear = false,
                            .Store = true,
                            .UseSubresource = true,
                            .MipLevel = Mip,
                            .ArrayLayer = Face,
                        }
                    );
                    BakeCommand.BeginRendering(Info);
                    BakeCommand.SetViewportAndScissor(MipDimension, MipDimension, false);

                    IblBakePushConstants Push{};
                    Push.SunDirectionAndRoughness = core::Vec4{SafeSunDirection, Roughness};
                    Push.Mode = 2;
                    Push.FaceIndex = Face;
                    Push.SourceCubeBindless = SkyCubeBindless;
                    Push.SampleCount = 64;
                    BakeCommand.PushConstants(Pipelines.IblCubeBakePipeline, &Push, sizeof(Push), 0);
                    BakeCommand.Draw(3, 1, 0, 0);
                    BakeCommand.EndRendering();
                }
            }
            BakeCommand.TextureTransition(
                PrefilteredCubeTexture,
                rhi::ResourceState::ColorAttachment,
                rhi::ResourceState::ShaderRead
            );

            // 4. Integrate 2D Split-Sum BRDF LUT once
            if (!BrdfLutBaked) {
                BakeCommand.TextureTransition(
                    BrdfLutTexture,
                    rhi::ResourceState::Undefined,
                    rhi::ResourceState::ColorAttachment
                );
                rhi::RenderingInfo LutInfo{};
                LutInfo.RenderAreaWidth = BrdfLutDimension;
                LutInfo.RenderAreaHeight = BrdfLutDimension;
                LutInfo.ColorAttachments.push_back(
                    rhi::RenderAttachment{
                        .Texture = BrdfLutTexture,
                        .LoadClear = false,
                        .Store = true,
                    }
                );
                BakeCommand.BeginRendering(LutInfo);
                BakeCommand.SetViewportAndScissor(BrdfLutDimension, BrdfLutDimension, false);
                BakeCommand.BindGraphicsPipeline(Pipelines.IblBrdfLutPipeline);

                IblBakePushConstants Push{};
                Push.Mode = 3;
                Push.SampleCount = 128;
                BakeCommand.PushConstants(Pipelines.IblBrdfLutPipeline, &Push, sizeof(Push), 0);
                BakeCommand.Draw(3, 1, 0, 0);
                BakeCommand.EndRendering();
                BakeCommand.TextureTransition(
                    BrdfLutTexture,
                    rhi::ResourceState::ColorAttachment,
                    rhi::ResourceState::ShaderRead
                );
                BrdfLutBaked = true;
            }
        });

        BakedSunDirection = SafeSunDirection;
        BakedZenith = Environment.SkyZenithColor;
        BakedHorizon = Environment.SkyHorizonColor;
        BakedGround = Environment.GroundColor;
        IblDirty = false;
    }
    // Scratch face targets and the shared capture / source cubes, created with the first probe.
    bool EnsureReflectionProbeTargets() {
        if (Probes.FaceColor.IsValid()) {
            return true;
        }
        const auto Create = [&](rhi::Format Format, rhi::TextureUsage Usage, bool Cube, u32 Mips, const char* Name) {
            return RhiDevice.CreateTexture(
                rhi::TextureDescription{
                    .Width = ProbeCaptureDimension,
                    .Height = ProbeCaptureDimension,
                    .MipLevels = Mips,
                    .ArrayLayers = Cube ? 6u : 1u,
                    .Dimension = Cube ? rhi::TextureDimension::TextureCube : rhi::TextureDimension::Texture2D,
                    .PixelFormat = Format,
                    .Usage = Usage,
                    .DebugName = Name,
                }
            );
        };
        const rhi::TextureUsage ColorSampled = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled;
        Probes.FaceColor = Create(rhi::Format::RGBA16Float, ColorSampled, false, 1u, "ReflectionProbeFaceColor");
        Probes.FaceVelocity = Create(
            rhi::Format::RG16Float,
            rhi::TextureUsage::ColorAttachment,
            false,
            1u,
            "ReflectionProbeFaceVelocity"
        );
        Probes.FaceDepth = Create(
            rhi::Format::D32Float,
            rhi::TextureUsage::DepthStencilAttachment,
            false,
            1u,
            "ReflectionProbeFaceDepth"
        );
        Probes.CaptureCube = Create(rhi::Format::RGBA16Float, ColorSampled, true, 1u, "ReflectionProbeCaptureCube");
        Probes.SourceCube =
            Create(rhi::Format::RGBA16Float, ColorSampled, true, ProbeSourceMips, "ReflectionProbeSourceCube");
        if (!Probes.FaceColor.IsValid() || !Probes.FaceVelocity.IsValid() || !Probes.FaceDepth.IsValid() ||
            !Probes.CaptureCube.IsValid() || !Probes.SourceCube.IsValid()) {
            PLANA_LOG_ERROR("Renderer", "Failed to create the reflection probe capture targets");
            return false;
        }
        Probes.FaceColorBindless = RhiDevice.RegisterBindlessTexture(Probes.FaceColor, LinearClampSampler);
        Probes.CaptureCubeBindless = RhiDevice.RegisterBindlessCubemap(Probes.CaptureCube, LinearClampSampler);
        Probes.SourceCubeBindless = RhiDevice.RegisterBindlessCubemap(Probes.SourceCube, LinearClampSampler);
        return true;
    }

    // The probe slot's own irradiance and GGX prefiltered cubes (same sizes as the sky IBL's).
    bool EnsureReflectionProbeSlotTextures(ReflectionProbeSlot& Slot) {
        if (Slot.Irradiance.IsValid()) {
            return true;
        }
        const auto CreateCube = [&](u32 Dimension, u32 Mips, const char* Name) {
            return RhiDevice.CreateTexture(
                rhi::TextureDescription{
                    .Width = Dimension,
                    .Height = Dimension,
                    .MipLevels = Mips,
                    .ArrayLayers = 6,
                    .Dimension = rhi::TextureDimension::TextureCube,
                    .PixelFormat = rhi::Format::RGBA16Float,
                    .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                    .DebugName = Name,
                }
            );
        };
        Slot.Irradiance = CreateCube(IrradianceCubeDimension, 1u, "ReflectionProbeIrradianceCube");
        Slot.Prefiltered = CreateCube(PrefilterCubeDimension, PrefilterCubeMips, "ReflectionProbePrefilteredCube");
        if (!Slot.Irradiance.IsValid() || !Slot.Prefiltered.IsValid()) {
            PLANA_LOG_ERROR("Renderer", "Failed to create reflection probe cubemaps");
            return false;
        }
        Slot.IrradianceBindless = RhiDevice.RegisterBindlessCubemap(Slot.Irradiance, LinearClampSampler);
        Slot.PrefilteredBindless = RhiDevice.RegisterBindlessCubemap(Slot.Prefiltered, LinearClampSampler);
        return true;
    }

    // Bumps Probes.ContentRevision when something a capture sees changes in a way the renderer can tell: asset
    // uploads, the sky, the sun, the IBL scale, or the number of objects and local lights. Moving static objects or
    // lights does not count (owners bump ReflectionProbeComponent::RecaptureCounter for that).
    void UpdateReflectionProbeContentRevision(const core::Vec3& SafeSun) {
        const RenderEnvironmentSettings& Environment = ActiveScene.Environment;
        const std::array<f32, 18> Values{
            SafeSun.x,
            SafeSun.y,
            SafeSun.z,
            Environment.SunColor.x * Environment.SunIntensity,
            Environment.SunColor.y * Environment.SunIntensity,
            Environment.SunColor.z * Environment.SunIntensity,
            Environment.IblIntensity,
            Environment.SkyZenithColor.x,
            Environment.SkyZenithColor.y,
            Environment.SkyZenithColor.z,
            Environment.SkyHorizonColor.x,
            Environment.SkyHorizonColor.y,
            Environment.SkyHorizonColor.z,
            Environment.GroundColor.x,
            Environment.GroundColor.y,
            Environment.GroundColor.z,
            static_cast<f32>(ActiveScene.Objects.size()),
            static_cast<f32>(ActiveScene.LocalLights.size()),
        };
        u64 Signature = 0xCBF29CE484222325ULL;
        for (const f32 Value : Values) {
            Signature = (Signature ^ std::bit_cast<u32>(Value)) * 0x100000001B3ULL;
        }
        if (AssetCache.GetLastFrameUploadedBytes() > 0u || Signature != Probes.ContentSignature) {
            ++Probes.ContentRevision;
            Probes.ContentSignature = Signature;
            Probes.QuietFrames = 0;
        } else if (Probes.QuietFrames < ProbeQuietFramesBeforeCapture) {
            ++Probes.QuietFrames;
        }
    }

    // Fills Globals' probe block with the probes that have cubemaps (smallest boxes first) and plans this frame's
    // capture: the first used probe whose capture key changed, once the scene content has settled.
    void PrepareReflectionProbes(
        const CameraData& Camera,
        u32 RingSlot,
        const core::Vec3& SafeSun,
        GpuSceneGlobals& Globals
    ) {
        Probes.Capture = ReflectionProbeCapturePlan{};
        Probes.CpuProbes.clear();
        const std::vector<RenderReflectionProbe>& SceneProbes = ActiveScene.ReflectionProbes;
        if (SceneProbes.empty() || !EnsureReflectionProbeTargets()) {
            return;
        }
        UpdateReflectionProbeContentRevision(SafeSun);
        const std::vector<u32> Order = OrderReflectionProbes(SceneProbes);
        const std::vector<u32> SlotOfOrder = AssignReflectionProbeSlots(SceneProbes, Order, Probes.SlotEntityIds);
        const bool CaptureAllowed = Probes.QuietFrames >= ProbeQuietFramesBeforeCapture ||
            Probes.FramesSinceCapture >= ProbeMaxFramesBetweenCaptures;
        // The shaders multiply probe light by the IBL intensity like sky light, but the capture already holds it.
        const f32 InverseIblIntensity = 1.0f / std::max(ActiveScene.Environment.IblIntensity, 1.0e-4f);
        for (usize OrderIndex = 0; OrderIndex < Order.size(); ++OrderIndex) {
            const RenderReflectionProbe& Probe = SceneProbes[Order[OrderIndex]];
            const u32 SlotIndex = SlotOfOrder[OrderIndex];
            ReflectionProbeSlot& Slot = Probes.Slots[SlotIndex];
            if (!EnsureReflectionProbeSlotTextures(Slot)) {
                continue;
            }
            const core::Vec3 Center = Probe.WorldPosition.ToCameraRelative(Camera.WorldOrigin);
            const u64 Key = ComputeReflectionProbeCaptureKey(Probe, Probes.ContentRevision);
            if (Slot.CapturedKey != Key && CaptureAllowed && !Probes.Capture.Active) {
                PlanReflectionProbeCapture(Camera, SlotIndex, Center);
                Slot.CapturedKey = Key;
            }
            if (Slot.CapturedKey == 0) {
                continue;
            }
            Probes.CpuProbes.push_back(
                GpuReflectionProbe{
                    .CenterAndBlendDistance = core::Vec4{Center, std::max(Probe.BlendDistanceM, 0.01f)},
                    .HalfExtentsAndIntensity =
                        core::Vec4{Probe.HalfExtentsM, Probe.IntensityScale * InverseIblIntensity},
                    .PrefilteredCubeBindless = Slot.PrefilteredBindless,
                    .IrradianceCubeBindless = Slot.IrradianceBindless,
                }
            );
        }
        if (Probes.Capture.Active) {
            Probes.FramesSinceCapture = 0;
            ++Probes.CapturesDone;
            UploadReflectionProbeFaceGlobals(RingSlot, Globals);
        } else if (Probes.FramesSinceCapture < ProbeMaxFramesBetweenCaptures) {
            ++Probes.FramesSinceCapture;
        }
        if (Probes.CpuProbes.empty()) {
            return;
        }
        const usize Bytes = Probes.CpuProbes.size() * sizeof(GpuReflectionProbe);
        if (!Probes.ProbeRing.Ensure(RhiDevice, Bytes, "ReflectionProbes")) {
            return;
        }
        Probes.ProbeRing.Upload(RhiDevice, RingSlot, Probes.CpuProbes.data(), Bytes);
        Globals.ReflectionProbeBufferBindless = Probes.ProbeRing.Bindless[RingSlot];
        Globals.ReflectionProbeCount = static_cast<u32>(Probes.CpuProbes.size());
    }

    // Face matrices of the probe captured this frame. The faces are a little wider than 90 degrees so the copy into
    // the cube never samples the face image's clamped edge.
    void PlanReflectionProbeCapture(const CameraData& Camera, u32 SlotIndex, const core::Vec3& Center) {
        constexpr f32 NearPlane = 0.05f;
        const f32 FarPlane = std::max(Camera.FarPlane, 100.0f);
        const f32 TangentHalfFov = 1.0f + (2.0f / static_cast<f32>(ProbeCaptureDimension));
        const core::Mat4 Projection =
            glm::perspectiveRH_ZO(2.0f * std::atan(TangentHalfFov), 1.0f, NearPlane, FarPlane);
        Probes.Capture.Active = true;
        Probes.Capture.SlotIndex = SlotIndex;
        Probes.Capture.Center = Center;
        Probes.Capture.NearFarTangent = core::Vec3{NearPlane, FarPlane, TangentHalfFov};
        for (u32 Face = 0; Face < ReflectionProbeFaceCount; ++Face) {
            Probes.Capture.FaceViewProj[Face] = Projection * BuildReflectionProbeFaceView(Face, Center);
            Probes.Capture.FaceRotationViewProj[Face] =
                Projection * BuildReflectionProbeFaceView(Face, core::Vec3{0.0f, 0.0f, 0.0f});
        }
    }

    // One globals buffer per capture face: the main view's lighting with the face's camera, no screen-space inputs
    // (prepass depth, AO, light clusters: every local light is tested) and no probes (one bounce).
    void UploadReflectionProbeFaceGlobals(u32 RingSlot, const GpuSceneGlobals& MainGlobals) {
        const ReflectionProbeCapturePlan& Capture = Probes.Capture;
        const f32 Dimension = static_cast<f32>(ProbeCaptureDimension);
        for (u32 Face = 0; Face < ReflectionProbeFaceCount; ++Face) {
            GpuSceneGlobals FaceGlobals = MainGlobals;
            FaceGlobals.CameraRelativeViewProj = Capture.FaceViewProj[Face];
            FaceGlobals.UnjitteredViewProj = Capture.FaceViewProj[Face];
            FaceGlobals.PreviousUnjitteredViewProj = Capture.FaceViewProj[Face];
            FaceGlobals.InverseViewProj = glm::inverse(Capture.FaceRotationViewProj[Face]);
            FaceGlobals.CameraRelativeView = BuildReflectionProbeFaceView(Face, Capture.Center);
            FaceGlobals.ViewportSizeAndInverse = core::Vec4{Dimension, Dimension, 1.0f / Dimension, 1.0f / Dimension};
            FaceGlobals.CameraParams =
                core::Vec4{Capture.NearFarTangent.x, Capture.NearFarTangent.y, Capture.NearFarTangent.z, 1.0f};
            FaceGlobals.PrepassDepthBindless = rhi::Device::InvalidBindlessIndex;
            FaceGlobals.ScreenOcclusionBindless = rhi::Device::InvalidBindlessIndex;
            FaceGlobals.VisualizationMode = 0;
            FaceGlobals.ClusterTilesX = 0;
            FaceGlobals.ReflectionProbeBufferBindless = rhi::Device::InvalidBindlessIndex;
            FaceGlobals.ReflectionProbeCount = 0;
            FaceGlobals.FogParamsBindless = rhi::Device::InvalidBindlessIndex;
            FaceGlobals.FogIntegratedBindless = rhi::Device::InvalidBindlessIndex;
            FaceGlobals.ShadingEyePosition = core::Vec4{Capture.Center, 0.0f};
            if (Probes.FaceGlobals[Face].Ensure(RhiDevice, sizeof(GpuSceneGlobals), "ReflectionProbeFaceGlobals")) {
                Probes.FaceGlobals[Face].Upload(RhiDevice, RingSlot, &FaceGlobals, sizeof(GpuSceneGlobals));
            }
        }
    }

    // Creates or grows a GPU-only storage buffer and its bindless slot (old contents are lost).
    bool EnsureGpuStorageBuffer(rhi::BufferHandle& Buffer, u32& Bindless, usize SizeBytes, const char* Name) {
        if (Buffer.IsValid()) {
            RhiDevice.WaitIdle();
            RhiDevice.UnregisterBindlessStorageBuffer(Bindless);
            RhiDevice.DestroyBuffer(Buffer);
            Bindless = rhi::Device::InvalidBindlessIndex;
        }
        Buffer = RhiDevice.CreateBuffer(
            rhi::BufferDescription{
                .SizeBytes = SizeBytes,
                .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::StagingDestination |
                    rhi::BufferUsage::ShaderDeviceAddress,
                .Memory = rhi::MemoryUsage::GpuOnly,
                .DebugName = Name,
            }
        );
        if (!Buffer.IsValid()) {
            return false;
        }
        Bindless = RhiDevice.RegisterBindlessStorageBuffer(Buffer);
        return true;
    }

    // Per-frame values RenderFrame's stages share (one instance per RenderFrame call).
    struct FrameState {
        bool DoCapture{false};
        DemoSceneKind Mode{};
        bool UsePbr{false};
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
        RenderGraphBufferHandle RenderGraphParticleSprites{};
        RenderGraphBufferHandle RenderGraphParticleSortPairs{};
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
    // Uploads assets / IBL / LUTs and builds the CPU instance list, sorted transparent draws and the prepass /
    // // screen-occlusion decisions (uses ImmediateSubmit, so it runs before BeginFrame).
    bool PreparePbrFrame(FrameState& F);
    // Debug line CPU staging and 2D overlay buffer capacity, before BeginFrame.
    bool PrepareDebugLinesAndOverlay(FrameState& F);
    // Copies the debug line and overlay vertices into this frame's ring buffers (after the InFlightFence wait).
    void UploadDebugLinesAndOverlay(FrameState& F);
    // Uploads instances, bone palettes, active morphs and the scene globals (cascades, TAA jitter, Toon look,
    // // local lights) into this frame's ring buffers.
    void UploadInstanceBuffers(const FrameState& F);
    bool UploadPbrFrameData(FrameState& F);
    // Triangle / LitCube scene without the PBR pipeline (bit-exact with the Triangle and LitCube goldens).
    void AddUnlitDemoScenePasses(FrameState& F);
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
    // 2D overlay / Dear ImGui composition pass.
    void AddOverlayCompositionPass(FrameState& F);
    // Buffers every PBR geometry pass reads.
    void DeclarePbrGeometryReads(const FrameState& F, RenderGraph::PassBuilder& Builder) const;
};

Renderer::Renderer()
    : Impl(std::make_unique<ImplState>()) {}

Renderer::~Renderer() {
    try {
        Shutdown();
    } catch (...) {
        std::fputs("[ERROR][Renderer] Exception during destructor Shutdown\n", stderr);
    }
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
bool Renderer::Initialize(const RendererConfig& Config) {
    if (Impl->Initialized) {
        return true;
    }

    Impl->Config = Config;
    Impl->Assets = Config.Assets;
    Impl->LastStats = RenderFrameStats{};
    Impl->RenderedFrames = 0;
    Impl->TemporalSequenceStart = 0;
    Impl->CameraCuts = 0;
    Impl->LastFrameCaptured = false;
    Impl->BrdfLutBaked = false;
    Impl->IblDirty = true;
    Impl->ExposureInitialized = false;

    rhi::DeviceConfig DeviceConfig{};
    DeviceConfig.ApplicationName = "PlanaEngine";
    DeviceConfig.EnableValidation = Config.EnableValidation;
    DeviceConfig.EnableSwapchain = Config.EnableSwapchain;
    DeviceConfig.EnableVSync = Config.EnableVSync;
    DeviceConfig.TargetPlatform = Config.TargetPlatform;

    if (!Impl->RhiDevice.Initialize(DeviceConfig)) {
        return false;
    }

    if (!Impl->Compiler.Initialize()) {
        Impl->RhiDevice.Shutdown();
        return false;
    }

    // Create shared samplers BEFORE target creation so Bindless target registrations succeed.
    Impl->NearestRepeatSampler = Impl->RhiDevice.CreateSampler(
        rhi::SamplerDescription{
            .LinearFilter = false,
            .LinearMipFilter = false,
            .AddressClamp = false,
            .DebugName = "NearestRepeatSampler",
        }
    );
    Impl->MaterialAnisotropySampler = Impl->RhiDevice.CreateSampler(
        rhi::SamplerDescription{
            .LinearFilter = true,
            .LinearMipFilter = true,
            .AddressClamp = false,
            .MaxAnisotropy = 8.0f,
            .MaxLod = 16.0f,
            .DebugName = "MaterialAnisotropySampler",
        }
    );
    Impl->LinearClampSampler = Impl->RhiDevice.CreateSampler(
        rhi::SamplerDescription{
            .LinearFilter = true,
            .LinearMipFilter = true,
            .AddressClamp = true,
            .MaxAnisotropy = 1.0f,
            .MaxLod = 16.0f,
            .DebugName = "LinearClampSampler",
        }
    );
    Impl->NearestClampSampler = Impl->RhiDevice.CreateSampler(
        rhi::SamplerDescription{
            .LinearFilter = false,
            .LinearMipFilter = false,
            .AddressClamp = true,
            .MaxAnisotropy = 1.0f,
            .MaxLod = 1.0f,
            .DebugName = "NearestClampSampler",
        }
    );
    Impl->ShadowCompareSampler = Impl->RhiDevice.CreateSampler(
        rhi::SamplerDescription{
            .LinearFilter = true,
            .LinearMipFilter = false,
            .AddressClamp = true,
            .AddressBorderWhite = true,
            .MaxLod = 1.0f,
            .CompareEnable = true,
            .Compare = rhi::CompareOp::LessOrEqual,
            .DebugName = "CsmPcfCompareSampler",
        }
    );

    const u32 InitialWidth = (Config.EnableSwapchain && Impl->RhiDevice.GetSwapchainWidth() > 0)
        ? Impl->RhiDevice.GetSwapchainWidth()
        : std::max<u32>(1u, Config.Width);
    const u32 InitialHeight = (Config.EnableSwapchain && Impl->RhiDevice.GetSwapchainHeight() > 0)
        ? Impl->RhiDevice.GetSwapchainHeight()
        : std::max<u32>(1u, Config.Height);

    if (!Impl->RecreateRenderTargets(InitialWidth, InitialHeight) ||
        !Impl->EnsureShadowMapArray(Impl->ShadowMapResolution) ||
        !Impl->AssetCache.Initialize(Impl->RhiDevice, Impl->MaterialAnisotropySampler)) {
        Shutdown();
        return false;
    }

    // Create IBL textures & Bindless registrations
    Impl->SkyCubeTexture = Impl->RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = ImplState::SkyCubeDimension,
            .Height = ImplState::SkyCubeDimension,
            .MipLevels = ImplState::SkyCubeMips,
            .ArrayLayers = 6,
            .Dimension = rhi::TextureDimension::TextureCube,
            .PixelFormat = rhi::Format::RGBA16Float,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "IblSkyCubemap",
        }
    );
    Impl->IrradianceCubeTexture = Impl->RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = ImplState::IrradianceCubeDimension,
            .Height = ImplState::IrradianceCubeDimension,
            .MipLevels = 1,
            .ArrayLayers = 6,
            .Dimension = rhi::TextureDimension::TextureCube,
            .PixelFormat = rhi::Format::RGBA16Float,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "IblIrradianceCubemap",
        }
    );
    Impl->PrefilteredCubeTexture = Impl->RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = ImplState::PrefilterCubeDimension,
            .Height = ImplState::PrefilterCubeDimension,
            .MipLevels = ImplState::PrefilterCubeMips,
            .ArrayLayers = 6,
            .Dimension = rhi::TextureDimension::TextureCube,
            .PixelFormat = rhi::Format::RGBA16Float,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "IblPrefilteredCubemap",
        }
    );
    Impl->BrdfLutTexture = Impl->RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = ImplState::BrdfLutDimension,
            .Height = ImplState::BrdfLutDimension,
            .MipLevels = 1,
            .Dimension = rhi::TextureDimension::Texture2D,
            .PixelFormat = rhi::Format::RG16Float,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "IblBrdfLut",
        }
    );
    if (!Impl->SkyCubeTexture.IsValid() || !Impl->IrradianceCubeTexture.IsValid() ||
        !Impl->PrefilteredCubeTexture.IsValid() || !Impl->BrdfLutTexture.IsValid()) {
        Shutdown();
        return false;
    }

    Impl->SkyCubeBindless = Impl->RhiDevice.RegisterBindlessCubemap(Impl->SkyCubeTexture, Impl->LinearClampSampler);
    Impl->IrradianceCubeBindless =
        Impl->RhiDevice.RegisterBindlessCubemap(Impl->IrradianceCubeTexture, Impl->LinearClampSampler);
    Impl->PrefilteredCubeBindless =
        Impl->RhiDevice.RegisterBindlessCubemap(Impl->PrefilteredCubeTexture, Impl->LinearClampSampler);
    Impl->BrdfLutBindless = Impl->RhiDevice.RegisterBindlessTexture(Impl->BrdfLutTexture, Impl->LinearClampSampler);

    // Create Per-Frame Globals, Indirect Count, Histogram, Exposure, Instance/Indirect buffers
    for (u32 Slot = 0; Slot < ImplState::FrameRingSlots; ++Slot) {
        Impl->GlobalsBuffers[Slot] = Impl->RhiDevice.CreateBuffer(
            rhi::BufferDescription{
                .SizeBytes = sizeof(GpuSceneGlobals),
                .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
                .Memory = rhi::MemoryUsage::CpuToGpu,
                .DebugName = "PbrSceneGlobalsBuffer",
            }
        );
        Impl->DrawCountBuffers[Slot] = Impl->RhiDevice.CreateBuffer(
            rhi::BufferDescription{
                .SizeBytes = interop::IndirectViewCount * sizeof(u32),
                .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::Indirect | rhi::BufferUsage::StagingDestination |
                    rhi::BufferUsage::ShaderDeviceAddress,
                .Memory = rhi::MemoryUsage::GpuOnly,
                .DebugName = "PbrIndirectDrawCounts",
            }
        );
        if (!Impl->GlobalsBuffers[Slot].IsValid() || !Impl->DrawCountBuffers[Slot].IsValid()) {
            Shutdown();
            return false;
        }
        Impl->GlobalsBindless[Slot] = Impl->RhiDevice.RegisterBindlessStorageBuffer(Impl->GlobalsBuffers[Slot]);
        Impl->DrawCountBindless[Slot] = Impl->RhiDevice.RegisterBindlessStorageBuffer(Impl->DrawCountBuffers[Slot]);
    }

    Impl->LuminanceHistogramBuffer = Impl->RhiDevice.CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = 256 * sizeof(u32),
            .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::StagingDestination |
                rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "LuminanceHistogramBuffer",
        }
    );
    Impl->ExposureStateBuffer = Impl->RhiDevice.CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = 4 * sizeof(f32),
            .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::StagingDestination |
                rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "AutoExposureStateBuffer",
        }
    );
    if (!Impl->LuminanceHistogramBuffer.IsValid() || !Impl->ExposureStateBuffer.IsValid() ||
        !Impl->EnsureInstanceAndIndirectCapacity(ImplState::InitialMaxInstances) ||
        !Impl->EnsureDebugLineBufferCapacity(ImplState::InitialMaxDebugLineVertices) ||
        !Impl->EnsureOverlayBufferCapacity(ImplState::InitialOverlayVertices, ImplState::InitialOverlayIndices)) {
        Shutdown();
        return false;
    }

    const std::vector<u32> ZeroBins(256, 0u);
    const std::array<f32, 4> InitialExposure = {1.0f, 1.0f, 0.0f, 0.0f};
    (void)Impl->RhiDevice
        .UploadBufferData(Impl->LuminanceHistogramBuffer, ZeroBins.data(), ZeroBins.size() * sizeof(u32));
    (void)Impl->RhiDevice.UploadBufferData(Impl->ExposureStateBuffer, InitialExposure.data(), sizeof(InitialExposure));
    Impl->HistogramBindless = Impl->RhiDevice.RegisterBindlessStorageBuffer(Impl->LuminanceHistogramBuffer);
    Impl->ExposureBindless = Impl->RhiDevice.RegisterBindlessStorageBuffer(Impl->ExposureStateBuffer);

    const std::filesystem::path ShaderDirectory = ResolveShaderDirectory(Config.ShaderSearchDirectory);
    if (ShaderDirectory.empty()) {
        PLANA_LOG_ERROR("Renderer", "Could not locate Slang shader directory (Common.slang)");
        Shutdown();
        return false;
    }
    Impl->ShaderEnvironment =
        ShaderCompileEnvironment{.ShaderDirectory = ShaderDirectory, .SearchPaths = {ShaderDirectory.string()}};
    if (!Impl->PipelineRecipes
             .CompileShaders(Impl->RhiDevice, Impl->Compiler, Impl->ShaderEnvironment, Impl->Shaders)) {
        Shutdown();
        return false;
    }
    if (!Impl->PipelineRecipes.CreatePipelines(Impl->RhiDevice, Impl->Shaders, Impl->Pipelines)) {
        Shutdown();
        return false;
    }

    // Upload the unlit demo resources: static triangle, procedural geometry atlas, checker texture and palette
    const std::array<TriangleVertex, 3> TriangleVertices = {{
        {.Position = {-0.62f, -0.55f, 0.0f}, .Color = {0.98f, 0.25f, 0.32f}},
        {.Position = {0.62f, -0.55f, 0.0f}, .Color = {0.22f, 0.92f, 0.48f}},
        {.Position = {0.00f, 0.62f, 0.0f}, .Color = {0.28f, 0.52f, 0.98f}},
    }};
    Impl->TriangleVertexBuffer = Impl->RhiDevice.CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = sizeof(TriangleVertices),
            .Usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "TriangleVertexBuffer",
        }
    );
    if (!Impl->RhiDevice
             .UploadBufferData(Impl->TriangleVertexBuffer, TriangleVertices.data(), sizeof(TriangleVertices))) {
        Shutdown();
        return false;
    }

    Impl->GeometryAtlas = BuildProceduralGeometryAtlas();
    Impl->MeshVertexBuffer = Impl->RhiDevice.CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = Impl->GeometryAtlas.Vertices.size() * sizeof(StaticMeshVertex),
            .Usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "ProceduralMeshVertexBuffer",
        }
    );
    Impl->MeshIndexBuffer = Impl->RhiDevice.CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = Impl->GeometryAtlas.Indices.size() * sizeof(u32),
            .Usage = rhi::BufferUsage::Index | rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "ProceduralMeshIndexBuffer",
        }
    );
    if (!Impl->RhiDevice.UploadBufferData(
            Impl->MeshVertexBuffer,
            Impl->GeometryAtlas.Vertices.data(),
            Impl->GeometryAtlas.Vertices.size() * sizeof(StaticMeshVertex)
        ) ||
        !Impl->RhiDevice.UploadBufferData(
            Impl->MeshIndexBuffer,
            Impl->GeometryAtlas.Indices.data(),
            Impl->GeometryAtlas.Indices.size() * sizeof(u32)
        )) {
        Shutdown();
        return false;
    }

    constexpr u32 CheckerDimension = 64;
    std::vector<u8> CheckerPixels(static_cast<usize>(CheckerDimension) * CheckerDimension * 4ULL, 255u);
    for (u32 Py = 0; Py < CheckerDimension; ++Py) {
        for (u32 Px = 0; Px < CheckerDimension; ++Px) {
            const bool Bright = (((Px / 8u) + (Py / 8u)) % 2u) == 0u;
            const u8 Value = Bright ? 255u : 196u;
            const usize Base = (static_cast<usize>(Py) * CheckerDimension + Px) * 4ULL;
            CheckerPixels[Base + 0] = Value;
            CheckerPixels[Base + 1] = Value;
            CheckerPixels[Base + 2] = Value;
            CheckerPixels[Base + 3] = 255u;
        }
    }
    Impl->CheckerTexture = Impl->RhiDevice.CreateTexture(
        rhi::TextureDescription{
            .Width = CheckerDimension,
            .Height = CheckerDimension,
            .PixelFormat = rhi::Format::RGBA8Unorm,
            .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDestination,
            .DebugName = "BindlessCheckerTexture",
        }
    );
    if (!Impl->RhiDevice.UploadTextureData(
            Impl->CheckerTexture,
            CheckerPixels.data(),
            CheckerPixels.size(),
            rhi::ResourceState::ShaderRead
        )) {
        Shutdown();
        return false;
    }
    Impl->CheckerBindlessIndex =
        Impl->RhiDevice.RegisterBindlessTexture(Impl->CheckerTexture, Impl->NearestRepeatSampler);

    const std::array<core::Vec4, 4> Palette = {{
        {1.0f, 1.0f, 1.0f, 1.0f},
        {0.95f, 0.95f, 1.0f, 1.0f},
        {1.0f, 0.95f, 0.90f, 1.0f},
        {0.90f, 1.0f, 0.95f, 1.0f},
    }};
    Impl->PaletteStorageBuffer = Impl->RhiDevice.CreateBuffer(
        rhi::BufferDescription{
            .SizeBytes = sizeof(Palette),
            .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "BindlessPaletteBuffer",
        }
    );
    if (!Impl->RhiDevice.UploadBufferData(Impl->PaletteStorageBuffer, Palette.data(), sizeof(Palette))) {
        Shutdown();
        return false;
    }
    Impl->PaletteBindlessIndex = Impl->RhiDevice.RegisterBindlessStorageBuffer(Impl->PaletteStorageBuffer);

    SyncDemoScene(0, 0, 1.0 / 60.0);
    Impl->Initialized = true;
    PLANA_LOG_INFO(
        "Renderer",
        "Initialized Renderer ({}x{}, swapchain={}, scene={})",
        Impl->TargetWidth,
        Impl->TargetHeight,
        Config.EnableSwapchain,
        Config.DemoScene == DemoSceneKind::Triangle
            ? "Triangle"
            : (Config.DemoScene == DemoSceneKind::RotatingCube ? "RotatingCube" : "WorldScene")
    );
    return true;
}

void Renderer::Shutdown() {
    if (!Impl) {
        return;
    }
    Impl->RhiDevice.WaitIdle();
    Impl->AssetCache.Shutdown();
    Impl->Graph.Reset();
    Impl->Compiler.Shutdown();
    Impl->RhiDevice.Shutdown();
    Impl->SceneColor = {};
    Impl->SceneDepth = {};
    Impl->ReadbackBuffer = {};
    Impl->ViewportColor = {};
    Impl->ViewportDepth = {};
    Impl->HdrSceneColor = {};
    Impl->VelocityTexture = {};
    Impl->LdrPostTemporary = {};
    Impl->SelectionMaskTexture = {};
    Impl->ParticleReactiveTexture = {};
    Impl->TaaHistory = {};
    Impl->PrepassDepth = {};
    Impl->ScreenOcclusion = {};
    Impl->ScreenOcclusionBindless.fill(rhi::Device::InvalidBindlessIndex);
    Impl->DofColor = {};
    Impl->MotionBlurColor = {};
    Impl->BloomChain = {};
    Impl->DiffusionChain = {};
    Impl->ToonRampAtlasTexture = {};
    Impl->ToonMatCapTexture = {};
    Impl->ColorLutTexture = {};
    Impl->TonyLutTexture = {};
    Impl->TonyLutBindless = rhi::Device::InvalidBindlessIndex;
    Impl->TonyLutAttempted = false;
    Impl->PrepassDepthBindless = rhi::Device::InvalidBindlessIndex;
    Impl->DofColorBindless = rhi::Device::InvalidBindlessIndex;
    Impl->MotionBlurColorBindless = rhi::Device::InvalidBindlessIndex;
    Impl->SceneDepthBindless = rhi::Device::InvalidBindlessIndex;
    Impl->ViewportDepthBindless = rhi::Device::InvalidBindlessIndex;
    Impl->ToonRampAtlasBindless = rhi::Device::InvalidBindlessIndex;
    Impl->ToonMatCapBindless = rhi::Device::InvalidBindlessIndex;
    Impl->ColorLutBindless = rhi::Device::InvalidBindlessIndex;
    Impl->UploadedToonRampRevision = 0;
    Impl->UploadedLutRevision = 0;
    Impl->UploadedLutSize = 0;
    Impl->ShadowArrayTexture = {};
    Impl->SkyCubeTexture = {};
    Impl->IrradianceCubeTexture = {};
    Impl->PrefilteredCubeTexture = {};
    Impl->BrdfLutTexture = {};
    Impl->SceneColorBindless = rhi::Device::InvalidBindlessIndex;
    Impl->ViewportColorBindless = rhi::Device::InvalidBindlessIndex;
    Impl->HdrSceneBindless = rhi::Device::InvalidBindlessIndex;
    Impl->VelocityBindless = rhi::Device::InvalidBindlessIndex;
    Impl->LdrPostTemporaryBindless = rhi::Device::InvalidBindlessIndex;
    Impl->SelectionMaskBindless = rhi::Device::InvalidBindlessIndex;
    Impl->ParticleReactiveBindless = rhi::Device::InvalidBindlessIndex;
    Impl->ShadowArrayBindless = rhi::Device::InvalidBindlessIndex;
    Impl->SkyCubeBindless = rhi::Device::InvalidBindlessIndex;
    Impl->IrradianceCubeBindless = rhi::Device::InvalidBindlessIndex;
    Impl->PrefilteredCubeBindless = rhi::Device::InvalidBindlessIndex;
    Impl->BrdfLutBindless = rhi::Device::InvalidBindlessIndex;
    Impl->GlobalsBuffers = {};
    Impl->InstanceBuffers = {};
    Impl->IndirectBuffers = {};
    Impl->DrawCountBuffers = {};
    Impl->BonePaletteBuffers = {};
    Impl->BonePaletteBindless = {
        rhi::Device::InvalidBindlessIndex,
        rhi::Device::InvalidBindlessIndex,
    };
    Impl->ActiveMorphBuffers = {};
    Impl->ActiveMorphBindless = {
        rhi::Device::InvalidBindlessIndex,
        rhi::Device::InvalidBindlessIndex,
    };
    Impl->OverlayVertexBuffers = {};
    Impl->OverlayIndexBuffers = {};
    Impl->DebugLineBuffers = {};
    Impl->InstanceCapacity = 0;
    Impl->BonePaletteCapacity = 0;
    Impl->ActiveMorphCapacity = 0;
    Impl->LocalLightRing.Reset();
    Impl->LocalShadowRing.Reset();
    Impl->LocalShadowAtlasTexture = {};
    Impl->LocalShadowAtlasBindless = rhi::Device::InvalidBindlessIndex;
    Impl->LocalShadowAtlasResolution = 0;
    Impl->LocalShadowAtlasState = rhi::ResourceState::Undefined;
    Impl->LocalShadowViews.clear();
    Impl->ClusterGridRing.Reset();
    Impl->ClusterIndexRing.Reset();
    Impl->FogParamsRing.Reset();
    Impl->FogScatter = {};
    Impl->FogScatterBindless = {rhi::Device::InvalidBindlessIndex, rhi::Device::InvalidBindlessIndex};
    Impl->FogIntegrated = {};
    Impl->FogIntegratedBindless = rhi::Device::InvalidBindlessIndex;
    Impl->FogRaw = {};
    Impl->FogRawBindless = rhi::Device::InvalidBindlessIndex;
    Impl->FogVolumeCells = 0;
    Impl->FogActive = false;
    Impl->FogHistoryValid = false;
    // The device shutdown above destroyed the probe and occlusion culling resources; forget their handles.
    Impl->Probes = ImplState::ReflectionProbeState{};
    Impl->Occlusion = ImplState::OcclusionCullState{};
    Impl->Particles = ImplState::ParticleGpuState{};
    Impl->OverlayVertexCapacity = 0;
    Impl->OverlayIndexCapacity = 0;
    Impl->Initialized = false;
}

bool Renderer::IsInitialized() const noexcept {
    return Impl && Impl->Initialized;
}

asset::AssetManager* Renderer::GetAssetManager() const noexcept {
    return Impl ? Impl->Assets : nullptr;
}

GpuAssetCache& Renderer::GetGpuAssetCache() noexcept {
    return Impl->AssetCache;
}

const GpuAssetCache& Renderer::GetGpuAssetCache() const noexcept {
    return Impl->AssetCache;
}

void Renderer::SetDemoScene(DemoSceneKind Kind) noexcept {
    Impl->Config.DemoScene = Kind;
}

void Renderer::SyncDemoScene(u64 FrameIndex, u64 SimTick, f64 FixedDeltaSec) {
    if (Impl->Config.DemoScene == DemoSceneKind::WorldScene) {
        Impl->ActiveScene.FrameIndex = FrameIndex;
        Impl->ActiveScene.SimTick = SimTick;
        return;
    }

    RenderScene Scene{};
    Scene.FrameIndex = FrameIndex;
    Scene.SimTick = SimTick;
    Scene.DeltaSec = static_cast<f32>(FixedDeltaSec);
    Scene.UsePbrPipeline = false;
    Scene.Camera.WorldOrigin = core::WorldPosition64{0.0, 1.55, 3.45};
    Scene.Camera.Forward = glm::normalize(core::Vec3{0.0f, -0.41f, -1.0f});
    Scene.Camera.Up = core::Vec3{0.0f, 1.0f, 0.0f};
    Scene.Camera.FovYRadians = glm::radians(50.0f);
    Scene.Camera.AspectRatio = (Impl->TargetHeight > 0)
        ? (static_cast<f32>(Impl->TargetWidth) / static_cast<f32>(Impl->TargetHeight))
        : (16.0f / 9.0f);

    const f32 TimeSec = static_cast<f32>(static_cast<f64>(SimTick) * FixedDeltaSec);
    const f32 YawAngle = 0.62f + TimeSec * 1.15f;
    const f32 PitchAngle = 0.34f + 0.18f * std::sin(TimeSec * 0.9f);

    RenderObject CubeObject{};
    CubeObject.MeshKind = RenderMeshKind::DemoCube;
    CubeObject.WorldPosition = core::WorldPosition64{0.0, 0.0, 0.0};
    CubeObject.Rotation = glm::angleAxis(YawAngle, core::Vec3{0.0f, 1.0f, 0.0f}) *
        glm::angleAxis(PitchAngle, core::Vec3{1.0f, 0.0f, 0.0f});
    CubeObject.Scale = core::Vec3{1.0f, 1.0f, 1.0f};
    if (SimTick > 0) {
        const f32 PreviousTimeSec = static_cast<f32>(static_cast<f64>(SimTick - 1ULL) * FixedDeltaSec);
        const f32 PreviousYaw = 0.62f + PreviousTimeSec * 1.15f;
        const f32 PreviousPitch = 0.34f + 0.18f * std::sin(PreviousTimeSec * 0.9f);
        CubeObject.PreviousWorldPosition = CubeObject.WorldPosition;
        CubeObject.PreviousRotation = glm::angleAxis(PreviousYaw, core::Vec3{0.0f, 1.0f, 0.0f}) *
            glm::angleAxis(PreviousPitch, core::Vec3{1.0f, 0.0f, 0.0f});
        CubeObject.PreviousScale = CubeObject.Scale;
        CubeObject.HasPreviousTransform = true;
    }
    CubeObject.TintColor = core::Vec4{1.0f, 1.0f, 1.0f, 1.0f};
    CubeObject.UseBindlessChecker = true;
    Scene.Objects.push_back(CubeObject);

    Impl->ActiveScene = std::move(Scene);
}

void Renderer::SetRenderScene(RenderScene Scene) {
    Impl->Config.DemoScene = DemoSceneKind::WorldScene;
    const u32 ViewW = Impl->ViewportCompositionMode ? Impl->ViewportWidth : Impl->TargetWidth;
    const u32 ViewH = Impl->ViewportCompositionMode ? Impl->ViewportHeight : Impl->TargetHeight;
    if (ViewH > 0 && Scene.Camera.AspectRatio <= 0.0f) {
        Scene.Camera.AspectRatio = static_cast<f32>(ViewW) / static_cast<f32>(ViewH);
    }
    Impl->ActiveScene = std::move(Scene);
}

const std::vector<RenderParticleLiveCount>& Renderer::GetParticleLiveCounts() const noexcept {
    return Impl->Particles.LiveCounts;
}

void Renderer::SetOverlayDrawList(OverlayDrawList DrawList) {
    Impl->PendingOverlay = std::move(DrawList);
}

void Renderer::SetViewportCompositionMode(bool Enabled) noexcept {
    Impl->ViewportCompositionMode = Enabled;
}

bool Renderer::IsViewportCompositionMode() const noexcept {
    return Impl ? Impl->ViewportCompositionMode : false;
}

void Renderer::SetViewportSize(u32 Width, u32 Height) noexcept {
    if (!Impl) {
        return;
    }
    Impl->RequestedViewportWidth = std::max(64u, Width);
    Impl->RequestedViewportHeight = std::max(64u, Height);
}

u32 Renderer::GetViewportWidth() const noexcept {
    if (!Impl) {
        return 0u;
    }
    if (Impl->ViewportCompositionMode) {
        return Impl->RequestedViewportWidth > 0 ? Impl->RequestedViewportWidth : Impl->ViewportWidth;
    }
    return Impl->TargetWidth;
}

u32 Renderer::GetViewportHeight() const noexcept {
    if (!Impl) {
        return 0u;
    }
    if (Impl->ViewportCompositionMode) {
        return Impl->RequestedViewportHeight > 0 ? Impl->RequestedViewportHeight : Impl->ViewportHeight;
    }
    return Impl->TargetHeight;
}

u32 Renderer::GetViewportBindlessTextureIndex() const noexcept {
    if (!Impl) {
        return rhi::Device::InvalidBindlessIndex;
    }
    return Impl->ViewportCompositionMode ? Impl->ViewportColorBindless : Impl->SceneColorBindless;
}

void Renderer::SetSelectedEntityId(u64 EntityId) noexcept {
    if (Impl) {
        Impl->SelectedEntityId = EntityId;
    }
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
void Renderer::ImplState::AppendObjectInstances(
    FrameState& F,
    usize ObjectIndex,
    const core::WorldPosition64& EffectivePreviousCameraOrigin,
    const std::array<core::Vec4, 6>& PreparedFrustumPlanes,
    std::vector<GpuSubmeshDrawSlice>& SubmeshSlices
) {
    u32& TotalPbrTriangles = F.TotalPbrTriangles;
    bool& HasDoubleSidedInstances = F.HasDoubleSidedInstances;
    std::vector<GpuInstanceData>& CpuInstances = F.CpuInstances;
    std::vector<GpuActiveMorphChannel>& CpuActiveMorphs = F.CpuActiveMorphs;
    std::vector<TransparentDrawItem>& TransparentDraws = F.TransparentDraws;
    std::vector<TransparentDrawItem>& SeeThroughDraws = F.SeeThroughDraws;
    std::vector<SelectedOutlineDrawItem>& SelectedDraws = F.SelectedDraws;
    u32& ToonInstanceCount = F.ToonInstanceCount;
    u32& OutlineInstanceCount = F.OutlineInstanceCount;
    u32& HairStencilInstanceCount = F.HairStencilInstanceCount;
    RenderToonSettings& ToonConfig = F.ToonConfig;

    const RenderObject& Object = ActiveScene.Objects[ObjectIndex];
    SubmeshSlices.clear();
    if (!Object.CookedMeshPath.empty() && Assets != nullptr) {
        const bool Ready = AssetCache.ResolveCookedMesh(
            *Assets,
            Object.CookedMeshPath,
            Object.MaterialOverridePath,
            Object.WaitForAssetLoad,
            SubmeshSlices
        );
        if (!Ready) {
            return;
        }
    } else {
        GpuSubmeshDrawSlice ProceduralSlice = AssetCache.GetProceduralSlice(Object.MeshKind, Object.UseBindlessChecker);
        if (!Object.MaterialOverridePath.empty() && Assets != nullptr) {
            ProceduralSlice.MaterialIndex =
                AssetCache.ResolveMaterial(*Assets, Object.MaterialOverridePath, Object.WaitForAssetLoad);
            ProceduralSlice.DoubleSided = AssetCache.IsMaterialDoubleSided(ProceduralSlice.MaterialIndex);
            ProceduralSlice.AlphaBlend = AssetCache.IsMaterialAlphaBlend(ProceduralSlice.MaterialIndex);
        }
        SubmeshSlices.push_back(ProceduralSlice);
    }

    const core::Mat4 CameraRelativeModel = Object.BuildCameraRelativeModelMatrix(ActiveScene.Camera.WorldOrigin);
    const core::Mat4 PreviousCameraRelativeModel =
        Object.BuildPreviousCameraRelativeModelMatrix(EffectivePreviousCameraOrigin);
    const core::Vec3 ObjectRootCameraRelative{CameraRelativeModel[3]};
    const f32 ScaleX = glm::length(core::Vec3{CameraRelativeModel[0]});
    const f32 ScaleY = glm::length(core::Vec3{CameraRelativeModel[1]});
    const f32 ScaleZ = glm::length(core::Vec3{CameraRelativeModel[2]});
    const f32 MaxScale = std::max({ScaleX, ScaleY, ScaleZ, 0.001f});

    // Resolve sparse active morph channels once per RenderObject (including glTF default
    // morph weights and deduplicating repeated target indices).
    u32 ObjectActiveMorphOffset = 0;
    u32 ObjectActiveMorphCount = 0;
    bool ResolvedObjectMorphs = false;
    const auto ResolveObjectMorphSlice = [&](u32 MeshMorphTargetCount) {
        if (ResolvedObjectMorphs) {
            return;
        }
        ResolvedObjectMorphs = true;
        if (MeshMorphTargetCount == 0u) {
            return;
        }
        const auto DefaultWeights = AssetCache.FindMeshDefaultMorphWeights(Object.CookedMeshPath);
        const bool HasSceneMorphs = Object.MorphChannelCount > 0u &&
            (static_cast<usize>(Object.MorphChannelOffset) + Object.MorphChannelCount <=
             ActiveScene.MorphChannels.size());
        if (DefaultWeights.empty() && !HasSceneMorphs) {
            return;
        }

        const auto MorphNames = AssetCache.FindMeshMorphTargetNames(Object.CookedMeshPath);
        std::vector<GpuActiveMorphChannel> Deduped;
        Deduped.reserve(std::min<usize>(MeshMorphTargetCount, DefaultWeights.size() + Object.MorphChannelCount));

        const usize DefaultCount = std::min<usize>(DefaultWeights.size(), MeshMorphTargetCount);
        for (usize DefaultIndex = 0; DefaultIndex < DefaultCount; ++DefaultIndex) {
            const f32 DefaultWeight = DefaultWeights[DefaultIndex];
            if (std::isfinite(DefaultWeight) && std::abs(DefaultWeight) > 1e-4f) {
                Deduped.push_back(
                    GpuActiveMorphChannel{
                        .TargetIndex = static_cast<u32>(DefaultIndex),
                        .Weight = DefaultWeight,
                        .PreviousWeight = DefaultWeight,
                    }
                );
            }
        }

        if (HasSceneMorphs) {
            for (u32 ChOffset = 0; ChOffset < Object.MorphChannelCount; ++ChOffset) {
                const RenderMorphWeight& Source = ActiveScene.MorphChannels[Object.MorphChannelOffset + ChOffset];
                if (!std::isfinite(Source.Weight) || !std::isfinite(Source.PreviousWeight)) {
                    continue;
                }
                i32 ResolvedTarget = -1;
                if (!Source.TargetName.empty()) {
                    for (usize NameIndex = 0; NameIndex < MorphNames.size(); ++NameIndex) {
                        if (MorphNames[NameIndex] == Source.TargetName) {
                            ResolvedTarget = static_cast<i32>(NameIndex);
                            break;
                        }
                    }
                }
                if (ResolvedTarget < 0 && Source.TargetIndex >= 0 &&
                    std::cmp_less(Source.TargetIndex, MeshMorphTargetCount)) {
                    ResolvedTarget = Source.TargetIndex;
                }
                if (ResolvedTarget < 0 || std::cmp_greater_equal(ResolvedTarget, MeshMorphTargetCount)) {
                    continue;
                }
                const auto TargetIndexU32 = static_cast<u32>(ResolvedTarget);
                bool MergedExisting = false;
                for (GpuActiveMorphChannel& Existing : Deduped) {
                    if (Existing.TargetIndex == TargetIndexU32) {
                        Existing.Weight = std::clamp(Source.Weight, -2.0f, 2.0f);
                        Existing.PreviousWeight = std::clamp(Source.PreviousWeight, -2.0f, 2.0f);
                        MergedExisting = true;
                        break;
                    }
                }
                if (!MergedExisting && (std::abs(Source.Weight) > 1e-4f || std::abs(Source.PreviousWeight) > 1e-4f)) {
                    Deduped.push_back(
                        GpuActiveMorphChannel{
                            .TargetIndex = TargetIndexU32,
                            .Weight = std::clamp(Source.Weight, -2.0f, 2.0f),
                            .PreviousWeight = std::clamp(Source.PreviousWeight, -2.0f, 2.0f),
                        }
                    );
                }
            }
        }

        ObjectActiveMorphOffset = static_cast<u32>(CpuActiveMorphs.size());
        for (const GpuActiveMorphChannel& Entry : Deduped) {
            if (std::abs(Entry.Weight) > 1e-4f || std::abs(Entry.PreviousWeight) > 1e-4f) {
                CpuActiveMorphs.push_back(Entry);
                ++ObjectActiveMorphCount;
            }
        }
    };

    for (usize SubIndex = 0; SubIndex < SubmeshSlices.size(); ++SubIndex) {
        const GpuSubmeshDrawSlice& Slice = SubmeshSlices[SubIndex];
        if (Slice.IndexCount == 0u) {
            continue;
        }
        const core::Vec3 RestWorldCenter = core::Vec3{CameraRelativeModel * core::Vec4{Slice.LocalSphereCenter, 1.0f}};
        const f32 RestWorldRadius = Slice.LocalSphereRadius * MaxScale;
        core::Vec3 WorldCenter = RestWorldCenter;
        f32 WorldRadius = RestWorldRadius;
        if (Object.BoundsRadiusOverride > 0.0f) {
            WorldCenter = ObjectRootCameraRelative;
            WorldRadius = std::max(
                Object.BoundsRadiusOverride * MaxScale,
                glm::length(RestWorldCenter - ObjectRootCameraRelative) + RestWorldRadius
            );
        } else if (Object.HasSkinning) {
            WorldRadius = std::max(
                RestWorldRadius * 1.25f,
                glm::length(RestWorldCenter - ObjectRootCameraRelative) + 0.55f * MaxScale
            );
        }

        // Select mesh LOD [0..LodCount-1] from camera distance and LodBias (using character
        // root distance on skinned/modular parts so all outfit slots transition in
        // lockstep; other submeshes use the distance to their bounds, see MeshLodDistance).
        u32 ChosenLod = 0u;
        if (Object.ForcedLodLevel >= 0) {
            ChosenLod = std::min(static_cast<u32>(Object.ForcedLodLevel), std::max(1u, Slice.LodCount) - 1u);
        } else if (Slice.LodCount > 1u) {
            const f32 LodDistance =
                Object.HasSkinning ? glm::length(ObjectRootCameraRelative) : MeshLodDistance(WorldCenter, WorldRadius);
            ChosenLod = SelectMeshLod(LodDistance, Object.LodBias, Slice.LodCount);
        }
        const u32 LodFirstIndex = Slice.Lods[ChosenLod].FirstIndex;
        const u32 LodIndexCount = Slice.Lods[ChosenLod].IndexCount;
        if (LodIndexCount == 0u) {
            continue;
        }

        u32 InstanceFlags = (Object.CastShadows && !Slice.AlphaBlend) ? interop::InstanceFlagCastShadow : 0u;
        InstanceFlags |= (Slice.VertexFlags & interop::InstanceVertexFlagsMask) << interop::InstanceVertexFlagsShift;
        InstanceFlags |= (ChosenLod & interop::InstanceLodLevelMask) << interop::InstanceLodLevelShift;
        if (Object.ShadingOverride != RenderShadingModelOverride::FromMaterial) {
            const u32 OverrideModel = static_cast<u32>(Object.ShadingOverride) - 1u;
            InstanceFlags |= interop::InstanceFlagOverrideShading |
                ((OverrideModel & interop::InstanceOverrideModelMask) << interop::InstanceOverrideModelShift);
        }
        if (Slice.DoubleSided) {
            InstanceFlags |= interop::InstanceFlagDoubleSided;
            if (!Slice.AlphaBlend) {
                HasDoubleSidedInstances = true;
            }
        }
        if (Slice.AlphaBlend) {
            InstanceFlags |= interop::InstanceFlagAlphaBlend;
        }

        // Toon sub-profile routing (outline hull, hair stencil, eye / brow see-through).
        const GpuMaterialData* MaterialData = AssetCache.FindMaterialData(Slice.MaterialIndex);
        u32 EffectiveShadingModel = (MaterialData != nullptr) ? MaterialData->ShadingModel : 0u;
        if (Object.ShadingOverride != RenderShadingModelOverride::FromMaterial) {
            EffectiveShadingModel = static_cast<u32>(Object.ShadingOverride) - 1u;
        }
        const bool IsToon = EffectiveShadingModel == static_cast<u32>(asset::ShadingModelId::Toon);
        const auto PartRole = (MaterialData != nullptr) ? static_cast<asset::MaterialPartRole>(MaterialData->PartRole)
                                                        : asset::MaterialPartRole::None;
        const u32 MaterialToonFlags = (MaterialData != nullptr) ? MaterialData->ToonFlags : 0u;
        const bool IsEyeOrBrow = PartRole == asset::MaterialPartRole::Eye || PartRole == asset::MaterialPartRole::Brow;
        if ((Slice.VertexFlags & asset::MeshVertexFlags::HasOutlineNormal) != 0u) {
            InstanceFlags |= interop::InstanceFlagOutlineNormal;
        }
        if (IsToon) {
            ++ToonInstanceCount;
            if (ToonConfig.Shading.OutlineEnabled && !Slice.AlphaBlend && !IsEyeOrBrow &&
                (MaterialToonFlags & asset::MaterialToonFlags::DisableOutline) == 0u) {
                InstanceFlags |= interop::InstanceFlagOutline;
                ++OutlineInstanceCount;
            }
            if (PartRole == asset::MaterialPartRole::Hair && !Slice.AlphaBlend) {
                InstanceFlags |= interop::InstanceFlagHairStencil;
                ++HairStencilInstanceCount;
            }
        }

        const bool HasValidCurrentPalette = Object.HasSkinning && Object.BoneCount > 0u &&
            (static_cast<usize>(Object.BonePaletteOffset) + Object.BoneCount <= ActiveScene.BoneMatrices.size());
        const bool UseMeshSkinning =
            HasValidCurrentPalette && (Slice.VertexFlags & asset::MeshVertexFlags::HasSkinning) != 0u;
        if (UseMeshSkinning) {
            InstanceFlags |= interop::InstanceFlagHasSkinning;
        }
        const auto PreviousPaletteBase = static_cast<u32>(ActiveScene.BoneMatrices.size());
        const bool HasValidPreviousPalette = UseMeshSkinning &&
            (static_cast<usize>(Object.PreviousBonePaletteOffset) + Object.BoneCount <=
             ActiveScene.PreviousBoneMatrices.size());
        const u32 EffectivePreviousOffset = HasValidPreviousPalette
            ? (PreviousPaletteBase + Object.PreviousBonePaletteOffset)
            : Object.BonePaletteOffset;

        // Skip morph vertex accumulation on distant LOD2/LOD3 characters (>= 26m).
        u32 SubActiveMorphOffset = 0u;
        u32 SubActiveMorphCount = 0u;
        if (Slice.MorphTargetCount > 0u && ChosenLod < 2u) {
            ResolveObjectMorphSlice(Slice.MorphTargetCount);
            SubActiveMorphOffset = ObjectActiveMorphOffset;
            SubActiveMorphCount = ObjectActiveMorphCount;
            if (SubActiveMorphCount > 0u) {
                InstanceFlags |= interop::InstanceFlagHasMorph;
            }
        }

        const auto CurrentInstanceIndex = static_cast<u32>(CpuInstances.size());
        GpuInstanceData Instance{};
        Instance.CameraRelativeModel = CameraRelativeModel;
        Instance.PreviousCameraRelativeModel = PreviousCameraRelativeModel;
        Instance.BoundingSphere = core::Vec4{WorldCenter, WorldRadius};
        Instance.TintColor = Object.TintColor;
        Instance.FirstIndex = LodFirstIndex;
        Instance.IndexCount = LodIndexCount;
        Instance.BaseVertex = Slice.BaseVertex;
        Instance.MaterialIndex = Slice.MaterialIndex;
        Instance.UvScale = Object.UvScale;
        Instance.Flags = InstanceFlags;
        Instance.ExtraVertexBase = Slice.ExtraVertexBase;
        Instance.SkinVertexBase = Slice.SkinVertexBase;
        Instance.BonePaletteOffset = Object.BonePaletteOffset;
        Instance.PreviousBonePaletteOffset = EffectivePreviousOffset;
        Instance.BoneCount = UseMeshSkinning ? Object.BoneCount : 0u;
        Instance.MorphDeltaBase = Slice.MorphDeltaBase;
        Instance.MorphVertexStride = Slice.MorphVertexStride;
        Instance.ActiveMorphOffset = SubActiveMorphOffset;
        Instance.ActiveMorphCount = SubActiveMorphCount;
        if (IsToon) {
            // Head frame: explicit (humanoid head bone) or derived from the object transform
            // (+Z = face forward, +X = face right, origin = head center).
            core::Vec3 FaceCenter = ObjectRootCameraRelative;
            core::Vec3 FaceForward = core::Vec3{CameraRelativeModel[2]};
            core::Vec3 FaceRight = core::Vec3{CameraRelativeModel[0]};
            f32 FaceRadius = std::max(RestWorldRadius, 0.05f);
            if (Object.HasFaceFrame) {
                FaceCenter = Object.FaceCenterWorld.ToCameraRelative(ActiveScene.Camera.WorldOrigin);
                FaceForward = Object.FaceForward;
                FaceRight = Object.FaceRight;
                FaceRadius = std::max(Object.FaceRadius, 0.01f);
            }
            const auto SafeNormalize = [](const core::Vec3& Direction, const core::Vec3& Fallback) {
                const f32 LengthSquared = glm::dot(Direction, Direction);
                return (LengthSquared > 1e-10f && std::isfinite(LengthSquared)) ? (Direction / std::sqrt(LengthSquared))
                                                                                : Fallback;
            };
            Instance.FaceCenterAndRadius = core::Vec4{FaceCenter, FaceRadius};
            Instance.FaceForward = core::Vec4{SafeNormalize(FaceForward, core::Vec3{0.0f, 0.0f, 1.0f}), 0.0f};
            Instance.FaceRight = core::Vec4{SafeNormalize(FaceRight, core::Vec3{1.0f, 0.0f, 0.0f}), 0.0f};
        }
        CpuInstances.push_back(Instance);
        TotalPbrTriangles += LodIndexCount / 3u;

        if (Slice.AlphaBlend) {
            if (!ActiveScene.PostProcess.GpuCullingEnabled ||
                IsSphereInCpuFrustum(PreparedFrustumPlanes, Instance.BoundingSphere)) {
                TransparentDraws.push_back(
                    TransparentDrawItem{
                        .InstanceIndex = CurrentInstanceIndex,
                        .FirstIndex = LodFirstIndex,
                        .IndexCount = LodIndexCount,
                        .BaseVertex = Slice.BaseVertex,
                        .DoubleSided = Slice.DoubleSided,
                        .CameraDepthSquared = glm::dot(WorldCenter, WorldCenter),
                        .TieKey = (static_cast<u64>(ObjectIndex) << 16u) | (static_cast<u64>(SubIndex) & 0xFFFFULL),
                    }
                );
            }
        }

        if (IsToon && IsEyeOrBrow && ToonConfig.Shading.SeeThroughEnabled &&
            (MaterialToonFlags & asset::MaterialToonFlags::DisableSeeThrough) == 0u &&
            (!ActiveScene.PostProcess.GpuCullingEnabled ||
             IsSphereInCpuFrustum(PreparedFrustumPlanes, Instance.BoundingSphere))) {
            SeeThroughDraws.push_back(
                TransparentDrawItem{
                    .InstanceIndex = CurrentInstanceIndex,
                    .FirstIndex = LodFirstIndex,
                    .IndexCount = LodIndexCount,
                    .BaseVertex = Slice.BaseVertex,
                    .DoubleSided = Slice.DoubleSided,
                    .CameraDepthSquared = glm::dot(WorldCenter, WorldCenter),
                    .TieKey = (static_cast<u64>(ObjectIndex) << 16u) | (static_cast<u64>(SubIndex) & 0xFFFFULL),
                }
            );
        }

        if (SelectedEntityId != 0ULL && Object.EntityId == SelectedEntityId) {
            SelectedDraws.push_back(
                SelectedOutlineDrawItem{
                    .CameraRelativeModel = CameraRelativeModel,
                    .FirstIndex = LodFirstIndex,
                    .IndexCount = LodIndexCount,
                    .BaseVertex = Slice.BaseVertex,
                    .MaterialIndex = Slice.MaterialIndex,
                    .UvScale = Object.UvScale,
                    .TintAlpha = Object.TintColor.w,
                    .InstanceIndex = CurrentInstanceIndex,
                    .UsePbrInstance = true,
                    .UseMaterialAlphaMask = true,
                }
            );
        }
    }
}

bool Renderer::ImplState::PreparePbrFrame(FrameState& F) {
    core::Vec3& SafeSun = F.SafeSun;
    u32& PbrInstanceCount = F.PbrInstanceCount;
    std::vector<GpuInstanceData>& CpuInstances = F.CpuInstances;
    std::vector<GpuActiveMorphChannel>& CpuActiveMorphs = F.CpuActiveMorphs;
    std::vector<TransparentDrawItem>& TransparentDraws = F.TransparentDraws;
    std::vector<TransparentDrawItem>& SeeThroughDraws = F.SeeThroughDraws;
    u32& ToonInstanceCount = F.ToonInstanceCount;
    u32& HairStencilInstanceCount = F.HairStencilInstanceCount;
    bool& RunDepthPrepass = F.RunDepthPrepass;
    bool& RunSeeThrough = F.RunSeeThrough;
    bool& RunScreenOcclusion = F.RunScreenOcclusion;
    RenderToonSettings& ToonConfig = F.ToonConfig;

    PLANA_PROFILE_SCOPE("Renderer::PreparePbrFrame");
    AssetCache.BeginFrameUploads();
    AssetCache.SetMaterialOverrides(ActiveScene.MaterialOverrides);
    if (Assets != nullptr) {
        (void)AssetCache.EvictUnreferenced(*Assets);
    }

    if (!EnsureShadowMapArray(ActiveScene.Environment.ShadowMapResolution)) {
        return false;
    }
    BakeIblEnvironmentIfNeeded(SafeSun, ActiveScene.Environment);
    UpdateToonRampAtlas(ToonConfig);
    EnsureToonMatCap();
    UpdateColorLut(ActiveScene.PostProcess.ColorGrading);
    if (ActiveScene.PostProcess.ToneMapper == ToneMapOperator::TonyMcMapface) {
        EnsureTonyLut();
    }

    const core::WorldPosition64 EffectivePreviousCameraOrigin =
        HasPreviousCamera ? PreviousCameraOrigin : ActiveScene.Camera.WorldOrigin;
    CameraData PreparedCamera = ActiveScene.Camera;
    const u32 PreparedWidth = ViewportCompositionMode ? ViewportWidth : TargetWidth;
    const u32 PreparedHeight = ViewportCompositionMode ? ViewportHeight : TargetHeight;
    if (PreparedHeight > 0) {
        PreparedCamera.AspectRatio = static_cast<f32>(PreparedWidth) / static_cast<f32>(PreparedHeight);
    }
    const std::array<core::Vec4, 6> PreparedFrustumPlanes =
        ExtractFrustumPlanesZo(PreparedCamera.ComputeCameraRelativeViewProj());

    CpuInstances.reserve(ActiveScene.Objects.size() * 2u + 1u);
    std::vector<GpuSubmeshDrawSlice> SubmeshSlices;

    for (usize ObjectIndex = 0; ObjectIndex < ActiveScene.Objects.size(); ++ObjectIndex) {
        AppendObjectInstances(F, ObjectIndex, EffectivePreviousCameraOrigin, PreparedFrustumPlanes, SubmeshSlices);
    }

    PLANA_PROFILE_SCOPE("Renderer::FinalizePbrInstances");
    const auto BackToFront = [](const TransparentDrawItem& Lhs, const TransparentDrawItem& Rhs) {
        const f32 DepthL = std::isfinite(Lhs.CameraDepthSquared) ? Lhs.CameraDepthSquared : 0.0f;
        const f32 DepthR = std::isfinite(Rhs.CameraDepthSquared) ? Rhs.CameraDepthSquared : 0.0f;
        if (DepthL != DepthR) {
            return DepthL > DepthR;
        }
        return Lhs.TieKey < Rhs.TieKey;
    };
    std::ranges::sort(TransparentDraws, BackToFront);
    std::ranges::sort(SeeThroughDraws, BackToFront);

    const bool WantsSeeThrough = ToonConfig.Shading.SeeThroughEnabled && HairStencilInstanceCount > 0u &&
        !SeeThroughDraws.empty() && Pipelines.PrepassHairStencilPipeline.IsValid() &&
        Pipelines.SeeThroughSingleSidedPipeline.IsValid() && Pipelines.SeeThroughDoubleSidedPipeline.IsValid();
    const bool PrepassAvailable = PrepassDepth.IsValid() && PrepassDepthBindless != rhi::Device::InvalidBindlessIndex &&
        Pipelines.PrepassSingleSidedPipeline.IsValid() && Pipelines.PrepassDoubleSidedPipeline.IsValid();
    const bool WantsScreenOcclusion = !CpuInstances.empty() &&
        (ActiveScene.PostProcess.AmbientOcclusion.Enabled || ActiveScene.Environment.ContactShadowLengthM > 0.0f) &&
        Pipelines.ScreenOcclusionPipeline.IsValid() && Pipelines.ScreenOcclusionDenoisePipeline.IsValid() &&
        ScreenOcclusionBindless[0] != rhi::Device::InvalidBindlessIndex &&
        ScreenOcclusionBindless[1] != rhi::Device::InvalidBindlessIndex;
    RunDepthPrepass = PrepassAvailable &&
        ((ToonInstanceCount > 0u &&
          (ToonConfig.Shading.RimEnabled || ToonConfig.Shading.HairShadowEnabled || WantsSeeThrough)) ||
         WantsScreenOcclusion);
    RunScreenOcclusion = RunDepthPrepass && WantsScreenOcclusion;
    RunSeeThrough = RunDepthPrepass && WantsSeeThrough;
    F.RunOcclusionCulling = PrepassAvailable && !CpuInstances.empty() && ActiveScene.PostProcess.GpuCullingEnabled &&
        ActiveScene.PostProcess.OcclusionCullingEnabled && Pipelines.OcclusionCullPipeline.IsValid() &&
        Pipelines.DepthPyramidBuildPipeline.IsValid();

    AssetCache.SyncMaterialBuffer();
    PbrInstanceCount = static_cast<u32>(CpuInstances.size());
    const usize TotalBoneMatrices = ActiveScene.BoneMatrices.size() + ActiveScene.PreviousBoneMatrices.size();
    if (!EnsureInstanceAndIndirectCapacity(PbrInstanceCount) || !EnsureBonePaletteCapacity(TotalBoneMatrices) ||
        !EnsureActiveMorphCapacity(CpuActiveMorphs.size())) {
        return false;
    }
    return true;
}

bool Renderer::ImplState::PrepareDebugLinesAndOverlay(FrameState& F) {
    DemoSceneKind& Mode = F.Mode;
    u32& DepthLineVertexCount = F.DepthLineVertexCount;
    u32& OverlayLineVertexCount = F.OverlayLineVertexCount;
    std::vector<DebugLineGpuVertex>& DepthVertices = F.DepthVertices;
    std::vector<DebugLineGpuVertex>& OverlayVertices = F.OverlayVertices;
    bool& HasDebugLines = F.HasDebugLines;
    bool& HasOverlay = F.HasOverlay;

    DepthLineVertexCount = 0;
    OverlayLineVertexCount = 0;
    HasDebugLines = (Mode != DemoSceneKind::Triangle) && !ActiveScene.DebugLines.empty();

    if (HasDebugLines) {
        const usize TotalVertices = ActiveScene.DebugLines.size() * 2ULL;
        if (!EnsureDebugLineBufferCapacity(TotalVertices)) {
            return false;
        }

        DepthVertices.reserve(TotalVertices);
        for (const DebugLineSegment& Segment : ActiveScene.DebugLines) {
            auto& Destination = Segment.DepthTest ? DepthVertices : OverlayVertices;
            Destination.push_back(DebugLineGpuVertex{.Position = Segment.CameraRelativeStart, .Color = Segment.Color});
            Destination.push_back(DebugLineGpuVertex{.Position = Segment.CameraRelativeEnd, .Color = Segment.Color});
        }

        DepthLineVertexCount = static_cast<u32>(DepthVertices.size());
        OverlayLineVertexCount = static_cast<u32>(OverlayVertices.size());
    }

    // 3. Ensure 2D Overlay dynamic buffer capacity BEFORE BeginFrame
    HasOverlay = !PendingOverlay.IsEmpty();
    if (HasOverlay) {
        if (!EnsureOverlayBufferCapacity(PendingOverlay.Vertices.size(), PendingOverlay.Indices.size())) {
            return false;
        }
    }
    return true;
}

void Renderer::ImplState::UploadDebugLinesAndOverlay(FrameState& F) {
    std::vector<DebugLineGpuVertex>& DepthVertices = F.DepthVertices;
    std::vector<DebugLineGpuVertex>& OverlayVertices = F.OverlayVertices;
    bool& HasDebugLines = F.HasDebugLines;
    bool& HasOverlay = F.HasOverlay;
    u32& RingSlot = F.RingSlot;
    rhi::BufferHandle& ActiveLineBuffer = F.ActiveLineBuffer;
    rhi::BufferHandle& ActiveOverlayVb = F.ActiveOverlayVb;
    rhi::BufferHandle& ActiveOverlayIb = F.ActiveOverlayIb;

    if (HasDebugLines) {
        ActiveLineBuffer = DebugLineBuffers[RingSlot];
        if (void* Mapped = RhiDevice.MapBuffer(ActiveLineBuffer); Mapped != nullptr) {
            auto* OutBytes = static_cast<u8*>(Mapped);
            if (!DepthVertices.empty()) {
                std::memcpy(OutBytes, DepthVertices.data(), DepthVertices.size() * sizeof(DebugLineGpuVertex));
            }
            if (!OverlayVertices.empty()) {
                std::memcpy(
                    OutBytes + DepthVertices.size() * sizeof(DebugLineGpuVertex),
                    OverlayVertices.data(),
                    OverlayVertices.size() * sizeof(DebugLineGpuVertex)
                );
            }
            RhiDevice.UnmapBuffer(ActiveLineBuffer);
        }
    }

    if (HasOverlay) {
        ActiveOverlayVb = OverlayVertexBuffers[RingSlot];
        ActiveOverlayIb = OverlayIndexBuffers[RingSlot];
        if (void* MappedVb = RhiDevice.MapBuffer(ActiveOverlayVb); MappedVb != nullptr) {
            std::memcpy(
                MappedVb,
                PendingOverlay.Vertices.data(),
                PendingOverlay.Vertices.size() * sizeof(OverlayVertex)
            );
            RhiDevice.UnmapBuffer(ActiveOverlayVb);
        }
        if (void* MappedIb = RhiDevice.MapBuffer(ActiveOverlayIb); MappedIb != nullptr) {
            std::memcpy(MappedIb, PendingOverlay.Indices.data(), PendingOverlay.Indices.size() * sizeof(u32));
            RhiDevice.UnmapBuffer(ActiveOverlayIb);
        }
    }
}

// Copies this frame's instances, bone palettes (current then previous) and active morph channels into the
// ring slot's upload buffers.
void Renderer::ImplState::UploadInstanceBuffers(const FrameState& F) {
    const std::vector<GpuInstanceData>& CpuInstances = F.CpuInstances;
    const std::vector<GpuActiveMorphChannel>& CpuActiveMorphs = F.CpuActiveMorphs;
    const u32 RingSlot = F.RingSlot;
    if (!CpuInstances.empty()) {
        if (void* MappedInstance = RhiDevice.MapBuffer(InstanceBuffers[RingSlot]); MappedInstance != nullptr) {
            std::memcpy(MappedInstance, CpuInstances.data(), CpuInstances.size() * sizeof(GpuInstanceData));
            RhiDevice.UnmapBuffer(InstanceBuffers[RingSlot]);
        }
    }
    const usize CurrentBoneCount = ActiveScene.BoneMatrices.size();
    const usize PreviousBoneCount = ActiveScene.PreviousBoneMatrices.size();
    if (CurrentBoneCount + PreviousBoneCount > 0u) {
        if (void* MappedBones = RhiDevice.MapBuffer(BonePaletteBuffers[RingSlot]); MappedBones != nullptr) {
            auto* DestinationMatrices = static_cast<core::Mat4*>(MappedBones);
            if (CurrentBoneCount > 0u) {
                std::memcpy(
                    DestinationMatrices,
                    ActiveScene.BoneMatrices.data(),
                    CurrentBoneCount * sizeof(core::Mat4)
                );
            }
            if (PreviousBoneCount > 0u) {
                std::memcpy(
                    DestinationMatrices + CurrentBoneCount,
                    ActiveScene.PreviousBoneMatrices.data(),
                    PreviousBoneCount * sizeof(core::Mat4)
                );
            }
            RhiDevice.UnmapBuffer(BonePaletteBuffers[RingSlot]);
        }
    }
    if (!CpuActiveMorphs.empty()) {
        if (void* MappedMorphs = RhiDevice.MapBuffer(ActiveMorphBuffers[RingSlot]); MappedMorphs != nullptr) {
            std::memcpy(MappedMorphs, CpuActiveMorphs.data(), CpuActiveMorphs.size() * sizeof(GpuActiveMorphChannel));
            RhiDevice.UnmapBuffer(ActiveMorphBuffers[RingSlot]);
        }
    }
}

bool Renderer::ImplState::UploadPbrFrameData(FrameState& F) {
    core::Vec3& SafeSun = F.SafeSun;
    bool& RunDepthPrepass = F.RunDepthPrepass;
    bool& RunScreenOcclusion = F.RunScreenOcclusion;
    core::Vec2& ScreenJitterNdc = F.ScreenJitterNdc;
    RenderToonSettings& ToonConfig = F.ToonConfig;
    u32& RingSlot = F.RingSlot;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    CameraData& Camera = F.Camera;
    u32& ActiveCascadeCount = F.ActiveCascadeCount;
    std::array<core::Mat4, 4>& CascadeMatrices = F.CascadeMatrices;
    core::Mat4& UnjitteredViewProj = F.UnjitteredViewProj;

    UploadInstanceBuffers(F);

    core::Vec4 CascadeSplits{};
    ComputeCascadedShadowMatrices(
        Camera,
        SafeSun,
        ActiveScene.Environment,
        ShadowMapResolution,
        ActiveCascadeCount,
        CascadeSplits,
        CascadeMatrices
    );
    LastCascadeSplits = {CascadeSplits.x, CascadeSplits.y, CascadeSplits.z, CascadeSplits.w};

    core::Mat4 JitteredProj = Camera.ComputeProjection();
    if (ActiveScene.PostProcess.AntiAliasing == AntiAliasingMode::Taa) {
        const u32 SampleIndex = static_cast<u32>((TemporalFrame() % 8ULL) + 1ULL);
        const f32 JitterX = (HaltonSequence(SampleIndex, 2u) - 0.5f) * 2.0f / static_cast<f32>(std::max(1u, ViewW));
        const f32 JitterY = (HaltonSequence(SampleIndex, 3u) - 0.5f) * 2.0f / static_cast<f32>(std::max(1u, ViewH));
        JitteredProj[2][0] += JitterX;
        JitteredProj[2][1] += JitterY;
        // Clip x/y gain Jitter * viewZ while clip w = -viewZ, so NDC moves by -Jitter.
        ScreenJitterNdc = core::Vec2{-JitterX, -JitterY};
    }
    const core::Mat4 JitteredViewProj = JitteredProj * Camera.ComputeCameraRelativeView();

    // PreviousCameraRelativeModel in GpuInstanceData already subtracts PreviousCameraOrigin, and
    // CameraData::ComputeCameraRelativeView() is pure rotation around (0,0,0), so
    // PreviousUnjitteredViewProj requires no extra camera-origin translation!
    const core::Mat4 PreviousAdjustedViewProj =
        HasPreviousCamera ? this->PreviousUnjitteredViewProj : UnjitteredViewProj;

    GpuSceneGlobals Globals{};
    Globals.CameraRelativeViewProj = JitteredViewProj;
    Globals.UnjitteredViewProj = UnjitteredViewProj;
    Globals.PreviousUnjitteredViewProj = PreviousAdjustedViewProj;
    Globals.InverseViewProj = glm::inverse(UnjitteredViewProj);
    Globals.CascadeViewProj = CascadeMatrices;
    Globals.CascadeSplitsViewZ = CascadeSplits;
    Globals.SunDirectionAndIntensity = core::Vec4{SafeSun, ActiveScene.Environment.SunIntensity};
    Globals.SunColorAndIblIntensity = core::Vec4{
        ActiveScene.Environment.SunColor,
        ActiveScene.Environment.IblIntensity,
    };
    Globals.SkyHorizonColor = core::Vec4{ActiveScene.Environment.SkyHorizonColor, 1.0f};
    Globals.SkyZenithColor = core::Vec4{ActiveScene.Environment.SkyZenithColor, 1.0f};
    Globals.GroundAlbedoColor = core::Vec4{ActiveScene.Environment.GroundColor, 1.0f};
    Globals.IrradianceCubeBindless = IrradianceCubeBindless;
    Globals.PrefilteredCubeBindless = PrefilteredCubeBindless;
    Globals.SkyCubeBindless = SkyCubeBindless;
    Globals.BrdfLutBindless = BrdfLutBindless;
    Globals.ShadowArrayBindless = ShadowArrayBindless;
    Globals.CascadeCount = ActiveCascadeCount;
    Globals.ExtraVertexBufferBindless = AssetCache.GetExtraVertexBindlessIndex();
    Globals.MaterialBufferBindless = AssetCache.GetMaterialBindlessIndex();
    Globals.ShadowNormalBias = ActiveScene.Environment.ShadowNormalBias;
    Globals.ShadowPcfRadius = 1.25f / static_cast<f32>(std::max(1u, ShadowMapResolution));
    Globals.VisualizationMode = ActiveScene.PostProcess.VisualizationMode;
    Globals.SkinVertexBufferBindless = AssetCache.GetSkinVertexBindlessIndex();
    Globals.BonePaletteBufferBindless = BonePaletteBindless[RingSlot];
    Globals.MorphDeltaBufferBindless = AssetCache.GetMorphDeltaBindlessIndex();
    Globals.ActiveMorphBufferBindless = ActiveMorphBindless[RingSlot];

    // Camera + Toon look block. Pixel-authored widths scale with the viewport height.
    const f32 ViewWf = static_cast<f32>(std::max(1u, ViewW));
    const f32 ViewHf = static_cast<f32>(std::max(1u, ViewH));
    const f32 PixelScale = ViewHf / std::max(1.0f, ToonConfig.OutlineReferenceHeightPixels);
    Globals.CameraRelativeView = Camera.ComputeCameraRelativeView();
    Globals.ViewportSizeAndInverse = core::Vec4{ViewWf, ViewHf, 1.0f / ViewWf, 1.0f / ViewHf};
    Globals.CameraParams = core::Vec4{
        Camera.NearPlane,
        Camera.FarPlane,
        std::tan(Camera.FovYRadians * 0.5f),
        Camera.AspectRatio,
    };
    Globals.ToonLightParams = core::Vec4{
        ToonConfig.Shading.DirectLightScale,
        ToonConfig.Shading.AmbientScale,
        ToonConfig.Shading.IblFlatten,
        ToonConfig.Shading.MinShadowLight,
    };
    Globals.ToonIndirectParams = core::Vec4{
        ToonConfig.Shading.IndirectCameraPull,
        ToonConfig.Shading.IndirectHeadSpherical,
        ToonConfig.Shading.IndirectMaxSaturation,
        ToonConfig.Shading.IndirectSkinSaturation,
    };
    Globals.ToonIndirectRangeAndSelfShadow = core::Vec4{
        ToonConfig.Shading.IndirectMinValueRatio,
        ToonConfig.Shading.IndirectMaxValueRatio,
        ToonConfig.Shading.SelfShadowSkipM,
        0.0f,
    };
    Globals.ToonLightLimitParams =
        core::Vec4{ToonConfig.Shading.LightMax, ToonConfig.Shading.RimLightFacing, 0.0f, 0.0f};
    Globals.ToonSssTintAndStrength = core::Vec4{ToonConfig.Shading.SssTint, ToonConfig.Shading.SssStrength};
    Globals.ToonRimColorAndStrength = core::Vec4{ToonConfig.Shading.RimColor, ToonConfig.Shading.RimStrength};
    Globals.ToonRimParams = core::Vec4{
        ToonConfig.Shading.RimWidthPixels * PixelScale,
        ToonConfig.Shading.RimDepthThresholdM,
        ToonConfig.Shading.RimShadowSideScale,
        ToonConfig.Shading.RimEnabled ? 1.0f : 0.0f,
    };
    Globals.ToonFaceParams =
        core::Vec4{ToonConfig.Shading.FaceSdfSoftness, ToonConfig.Shading.FaceSphericalNormalBlend, 0.0f, 0.0f};
    Globals.ToonHairShadowParams = core::Vec4{
        ToonConfig.Shading.HairShadowOffsetPixels * PixelScale,
        ToonConfig.Shading.HairShadowStrength,
        ToonConfig.Shading.HairShadowMaxDepthM,
        ToonConfig.Shading.HairShadowEnabled ? 1.0f : 0.0f,
    };
    Globals.ToonHairSpecularParams = core::Vec4{
        ToonConfig.Shading.HairSpecularStrength,
        ToonConfig.Shading.HairSpecularExponent,
        ToonConfig.Shading.HairSpecularShift,
        0.0f,
    };
    Globals.ToonHairSpecularParams2 = core::Vec4{
        ToonConfig.Shading.HairSecondaryStrength,
        ToonConfig.Shading.HairSecondaryExponent,
        ToonConfig.Shading.HairSecondaryShift,
        0.0f,
    };
    Globals.ToonEyeParams = core::Vec4{
        ToonConfig.Shading.EyeParallaxDepth,
        ToonConfig.Shading.EyeHighlightStrength,
        ToonConfig.Shading.EyeHighlightExponent,
        ToonConfig.Shading.SeeThroughOpacity,
    };
    Globals.ToonSpecularParams =
        core::Vec4{ToonConfig.Shading.SpecularStrength, ToonConfig.Shading.MatCapStrength, 0.0f, 0.0f};
    Globals.ToonOutlineParams = core::Vec4{
        ToonConfig.Shading.OutlineWidthPixels * PixelScale,
        ToonConfig.Shading.OutlineMaxWidthM,
        ToonConfig.Shading.OutlineFadeStartM,
        ToonConfig.Shading.OutlineFadeEndM,
    };
    Globals.ToonOutlineColorAndBias =
        core::Vec4{ToonConfig.Shading.OutlineDarkTint, ToonConfig.Shading.OutlineDepthBias};
    Globals.ToonRampAtlasBindless = ToonRampAtlasBindless;
    Globals.ToonMatCapBindless = ToonMatCapBindless;
    Globals.PrepassDepthBindless = RunDepthPrepass ? PrepassDepthBindless : rhi::Device::InvalidBindlessIndex;
    Globals.ScreenOcclusionBindless =
        RunScreenOcclusion ? ScreenOcclusionBindless[1] : rhi::Device::InvalidBindlessIndex;
    Globals.ToonScreenAoStrength = ToonConfig.Shading.ScreenAoStrength;
    OrderTransparentRuns(F);
    if (!PrepareLocalLights(Camera, RingSlot, Globals) || !PrepareVolumetrics(Camera, RingSlot, ViewW, ViewH) ||
        !PrepareParticles(Camera, RingSlot)) {
        return false;
    }
    // Transparent surfaces and particles are drawn after the fog apply pass and fog themselves at their own depth.
    const u32 FogDepthBindless = ViewportCompositionMode ? ViewportDepthBindless : SceneDepthBindless;
    if (FogActive && FogDepthBindless != rhi::Device::InvalidBindlessIndex) {
        Globals.FogParamsBindless = FogParamsRing.Bindless[RingSlot];
        Globals.FogIntegratedBindless = FogIntegratedBindless;
    }
    PrepareReflectionProbes(Camera, RingSlot, SafeSun, Globals);
    PrepareOcclusionCulling(F);

    if (void* MappedGlobals = RhiDevice.MapBuffer(GlobalsBuffers[RingSlot]); MappedGlobals != nullptr) {
        std::memcpy(MappedGlobals, &Globals, sizeof(GpuSceneGlobals));
        RhiDevice.UnmapBuffer(GlobalsBuffers[RingSlot]);
    }
    return true;
}

// Reads the counters of the frame that last used this ring slot, sizes the visibility and depth pyramid buffers, lays
// out the depth pyramid levels for this viewport and uploads this frame's culling params. Turns occlusion culling off
// for the frame when a buffer cannot be created.
void Renderer::ImplState::PrepareOcclusionCulling(FrameState& F) {
    if (!F.RunOcclusionCulling) {
        return;
    }
    OcclusionCullState& State = Occlusion;
    constexpr usize StatsBytes = 2u * sizeof(u32);
    if (State.Stats.Buffers[F.RingSlot].IsValid()) {
        if (const void* Mapped = RhiDevice.MapBuffer(State.Stats.Buffers[F.RingSlot]); Mapped != nullptr) {
            std::array<u32, 2> Counters{};
            std::memcpy(Counters.data(), Mapped, StatsBytes);
            RhiDevice.UnmapBuffer(State.Stats.Buffers[F.RingSlot]);
            State.LastOccluded = Counters[0];
            State.LastLateDrawn = Counters[1];
        }
    }
    const std::array<u32, 2> Zero{};
    if (!State.Stats.Ensure(RhiDevice, StatsBytes, "OcclusionCullStats") ||
        !State.Params.Ensure(RhiDevice, sizeof(GpuOcclusionCullParams), "OcclusionCullParams")) {
        F.RunOcclusionCulling = false;
        return;
    }
    State.Stats.Upload(RhiDevice, F.RingSlot, Zero.data(), StatsBytes);

    if (State.VisibilityCapacity < F.PbrInstanceCount || !State.Visibility.IsValid()) {
        const u32 Capacity = std::max(F.PbrInstanceCount * 2u, 1024u);
        if (!EnsureGpuStorageBuffer(
                State.Visibility,
                State.VisibilityBindless,
                static_cast<usize>(Capacity) * sizeof(u32),
                "OcclusionVisibility"
            )) {
            State.VisibilityCapacity = 0;
            F.RunOcclusionCulling = false;
            return;
        }
        State.VisibilityCapacity = Capacity;
        State.VisibilityNeedsReset = true;
    }

    // Lay out the depth pyramid levels in one float buffer, from half the view size down to 1 x 1.
    std::array<u32, 2> Size{std::max(1u, (F.ViewW + 1u) / 2u), std::max(1u, (F.ViewH + 1u) / 2u)};
    usize TotalFloats = 0;
    State.LevelCount = 0;
    while (State.LevelCount < MaxDepthPyramidLevels) {
        State.LevelOffsets[State.LevelCount] = static_cast<u32>(TotalFloats);
        State.LevelSizes[State.LevelCount] = Size;
        TotalFloats += static_cast<usize>(Size[0]) * Size[1];
        ++State.LevelCount;
        if (Size[0] == 1u && Size[1] == 1u) {
            break;
        }
        Size = {std::max(1u, (Size[0] + 1u) / 2u), std::max(1u, (Size[1] + 1u) / 2u)};
    }
    if (State.DepthPyramidCapacityFloats < TotalFloats || !State.DepthPyramid.IsValid()) {
        if (!EnsureGpuStorageBuffer(
                State.DepthPyramid,
                State.DepthPyramidBindless,
                TotalFloats * sizeof(f32),
                "DepthPyramid"
            )) {
            State.DepthPyramidCapacityFloats = 0;
            F.RunOcclusionCulling = false;
            return;
        }
        State.DepthPyramidCapacityFloats = TotalFloats;
    }

    GpuOcclusionCullParams Params{};
    Params.FrustumPlanes = ExtractFrustumPlanesZo(F.UnjitteredViewProj);
    Params.ViewProj = F.UnjitteredViewProj;
    Params.InstanceCount = F.PbrInstanceCount;
    Params.IndirectSliceCapacity = std::max(1u, F.PbrInstanceCount);
    Params.DepthPyramidLevelCount = State.LevelCount;
    Params.DepthSize = core::Vec2{static_cast<f32>(std::max(1u, F.ViewW)), static_cast<f32>(std::max(1u, F.ViewH))};
    Params.DepthPyramidBaseSize = State.LevelSizes[0];
    Params.Slots = {
        interop::IndirectViewMainSingleSided,
        interop::IndirectViewMainDoubleSided,
        interop::IndirectViewMainLateSingleSided,
        interop::IndirectViewMainLateDoubleSided,
    };
    std::ranges::copy(State.LevelOffsets, Params.DepthPyramidLevelOffsets.begin());
    State.Params.Upload(RhiDevice, F.RingSlot, &Params, sizeof(Params));
}

void Renderer::ImplState::AddUnlitDemoScenePasses(FrameState& F) {
    bool& DoCapture = F.DoCapture;
    DemoSceneKind& Mode = F.Mode;
    bool& HasDebugLines = F.HasDebugLines;
    bool& HasOverlay = F.HasOverlay;
    core::Vec3& SafeSun = F.SafeSun;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    CameraData& Camera = F.Camera;
    RenderGraphTextureHandle& RenderGraphViewportColor = F.RenderGraphViewportColor;
    RenderGraphTextureHandle& RenderGraphViewportDepth = F.RenderGraphViewportDepth;
    bool& HasSelectionOutline = F.HasSelectionOutline;

    const RenderGraphTextureHandle RenderGraphChecker =
        Graph.ImportTexture("BindlessChecker", CheckerTexture, rhi::ResourceState::ShaderRead);
    const RenderGraphBufferHandle RenderGraphPalette =
        Graph.ImportBuffer("BindlessPalette", PaletteStorageBuffer, rhi::ResourceState::ShaderRead);

    Graph.AddPass(
        "OpaqueGeometryPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteColor(RenderGraphViewportColor, true, core::Vec4{0.05f, 0.07f, 0.11f, 1.0f});
            Builder.WriteDepth(RenderGraphViewportDepth, true, 1.0f);
            if (Mode != DemoSceneKind::Triangle) {
                Builder.ReadTexture(RenderGraphChecker, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphPalette, rhi::ResourceState::ShaderRead);
            }
            if (!HasSelectionOutline && !HasDebugLines && !HasOverlay && !ViewportCompositionMode && !DoCapture &&
                !RhiDevice.HasSwapchain()) {
                Builder.MarkSideEffect();
            }
        },
        [this, Mode, ViewW, ViewH, Camera, SafeSun](rhi::CommandList& PassCommand) {
            PassCommand.SetViewportAndScissor(ViewW, ViewH, true);

            if (Mode == DemoSceneKind::Triangle) {
                PassCommand.BindGraphicsPipeline(Pipelines.TrianglePipeline);
                PassCommand.BindVertexBuffer(TriangleVertexBuffer);
                PassCommand.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
                LastStats.TrianglesSubmitted += 1;
                return;
            }

            if (ActiveScene.Objects.empty()) {
                return;
            }

            PassCommand.BindGraphicsPipeline(Pipelines.CubePipeline);
            PassCommand.BindVertexBuffer(MeshVertexBuffer);
            PassCommand.BindIndexBufferU32(MeshIndexBuffer);

            const core::Mat4 ViewProj = Camera.ComputeCameraRelativeViewProj();
            for (const RenderObject& Object : ActiveScene.Objects) {
                const MeshSlice& Slice = GeometryAtlas.GetSlice(Object.MeshKind);
                const core::Mat4 CameraRelativeModel = Object.BuildCameraRelativeModelMatrix(Camera.WorldOrigin);
                const core::Mat3 NormalMatrix = Object.BuildNormalMatrix();

                GpuDrawPushConstants Push{};
                Push.CameraRelativeMvp = ViewProj * CameraRelativeModel;
                Push.NormalColumn0AndLightX =
                    core::Vec4{NormalMatrix[0].x, NormalMatrix[0].y, NormalMatrix[0].z, SafeSun.x};
                Push.NormalColumn1AndLightY =
                    core::Vec4{NormalMatrix[1].x, NormalMatrix[1].y, NormalMatrix[1].z, SafeSun.y};
                Push.NormalColumn2AndLightZ =
                    core::Vec4{NormalMatrix[2].x, NormalMatrix[2].y, NormalMatrix[2].z, SafeSun.z};
                Push.BindlessTextureIndex = CheckerBindlessIndex;
                Push.BindlessBufferIndex = PaletteBindlessIndex;
                Push.TintRgba8 = PackColorRgba8(Object.TintColor);
                Push.Flags = PackDrawFlags(Object.UseBindlessChecker, Object.UvScale);

                PassCommand.PushConstants(Pipelines.CubePipeline, &Push, sizeof(Push), 0);
                PassCommand.DrawIndexed(Slice.IndexCount, 1, Slice.FirstIndex, Slice.VertexOffset, 0);
                ++LastStats.DrawCalls;
                ++LastStats.InstancesSubmitted;
                LastStats.TrianglesSubmitted += Slice.IndexCount / 3u;
            }
        }
    );
}

void Renderer::ImplState::ImportPbrResources(FrameState& F) {
    u32& PbrInstanceCount = F.PbrInstanceCount;
    u32& TotalPbrTriangles = F.TotalPbrTriangles;
    u32& ToonInstanceCount = F.ToonInstanceCount;
    u32& HairStencilInstanceCount = F.HairStencilInstanceCount;
    u32& RingSlot = F.RingSlot;
    u32& ActiveCascadeCount = F.ActiveCascadeCount;
    RenderGraphBufferHandle& RenderGraphGlobals = F.RenderGraphGlobals;
    RenderGraphBufferHandle& RenderGraphInstances = F.RenderGraphInstances;
    RenderGraphBufferHandle& RenderGraphMaterials = F.RenderGraphMaterials;
    RenderGraphBufferHandle& RenderGraphSkinVertex = F.RenderGraphSkinVertex;
    RenderGraphBufferHandle& RenderGraphBones = F.RenderGraphBones;
    RenderGraphBufferHandle& RenderGraphMorphDeltas = F.RenderGraphMorphDeltas;
    RenderGraphBufferHandle& RenderGraphActiveMorphs = F.RenderGraphActiveMorphs;
    RenderGraphTextureHandle& RenderGraphHdrColor = F.RenderGraphHdrColor;
    RenderGraphTextureHandle& RenderGraphVelocity = F.RenderGraphVelocity;
    RenderGraphTextureHandle& RenderGraphShadowArray = F.RenderGraphShadowArray;
    RenderGraphBufferHandle& RenderGraphIndirect = F.RenderGraphIndirect;
    RenderGraphBufferHandle& RenderGraphCounts = F.RenderGraphCounts;
    RenderGraphBufferHandle& RenderGraphExtraVertex = F.RenderGraphExtraVertex;
    RenderGraphBufferHandle& RenderGraphHistogram = F.RenderGraphHistogram;
    RenderGraphBufferHandle& RenderGraphExposure = F.RenderGraphExposure;

    RenderGraphHdrColor = Graph.ImportTexture("HdrSceneColor", this->HdrSceneColor, HdrColorState);
    RenderGraphVelocity = Graph.ImportTexture("VelocityBuffer", VelocityTexture, VelocityState);
    RenderGraphShadowArray =
        Graph.ImportTexture("CsmShadowArray", ShadowArrayTexture, ShadowArrayState, 1u, ImplState::MaxShadowCascades);
    RenderGraphGlobals = Graph.ImportBuffer("PbrGlobals", GlobalsBuffers[RingSlot], rhi::ResourceState::ShaderRead);
    RenderGraphInstances =
        Graph.ImportBuffer("PbrInstances", InstanceBuffers[RingSlot], rhi::ResourceState::ShaderRead);
    RenderGraphIndirect =
        Graph.ImportBuffer("PbrIndirectCommands", IndirectBuffers[RingSlot], rhi::ResourceState::Undefined);
    RenderGraphCounts = Graph.ImportBuffer("PbrDrawCounts", DrawCountBuffers[RingSlot], rhi::ResourceState::Undefined);
    RenderGraphMaterials =
        Graph.ImportBuffer("GlobalMaterialTable", AssetCache.GetMaterialBuffer(), rhi::ResourceState::ShaderRead);
    RenderGraphExtraVertex =
        Graph.ImportBuffer("GlobalExtraVertexArena", AssetCache.GetExtraVertexBuffer(), rhi::ResourceState::ShaderRead);
    RenderGraphSkinVertex =
        Graph.ImportBuffer("GlobalSkinVertexArena", AssetCache.GetSkinVertexBuffer(), rhi::ResourceState::ShaderRead);
    RenderGraphBones =
        Graph.ImportBuffer("PbrBonePalettes", BonePaletteBuffers[RingSlot], rhi::ResourceState::ShaderRead);
    RenderGraphMorphDeltas =
        Graph.ImportBuffer("GlobalMorphDeltaArena", AssetCache.GetMorphDeltaBuffer(), rhi::ResourceState::ShaderRead);
    RenderGraphActiveMorphs =
        Graph.ImportBuffer("PbrActiveMorphs", ActiveMorphBuffers[RingSlot], rhi::ResourceState::ShaderRead);
    RenderGraphHistogram =
        Graph.ImportBuffer("LuminanceHistogram", LuminanceHistogramBuffer, rhi::ResourceState::StorageReadWrite);
    RenderGraphExposure = Graph.ImportBuffer("ExposureState", ExposureStateBuffer, rhi::ResourceState::ShaderRead);

    LastStats.InstancesSubmitted = PbrInstanceCount;
    LastStats.TrianglesSubmitted = TotalPbrTriangles;
    LastStats.ShadowCascadesRendered = ActiveCascadeCount;
    LastStats.UploadedAssetBytes = AssetCache.GetLastFrameUploadedBytes();
    LastStats.ToonInstances = ToonInstanceCount;
    LastStats.HairStencilInstances = HairStencilInstanceCount;
}

void Renderer::ImplState::AddCullPasses(FrameState& F) {
    u32& PbrInstanceCount = F.PbrInstanceCount;
    bool& HasDoubleSidedInstances = F.HasDoubleSidedInstances;
    u32& OutlineInstanceCount = F.OutlineInstanceCount;
    bool& RunSeeThrough = F.RunSeeThrough;
    u32& RingSlot = F.RingSlot;
    u32& ActiveCascadeCount = F.ActiveCascadeCount;
    std::array<core::Mat4, 4>& CascadeMatrices = F.CascadeMatrices;
    core::Mat4& UnjitteredViewProj = F.UnjitteredViewProj;
    RenderGraphBufferHandle& RenderGraphInstances = F.RenderGraphInstances;
    RenderGraphBufferHandle& RenderGraphIndirect = F.RenderGraphIndirect;
    RenderGraphBufferHandle& RenderGraphCounts = F.RenderGraphCounts;
    u32& IndirectSliceCapacity = F.IndirectSliceCapacity;
    std::vector<LocalShadowView>& FrameLocalShadowViews = F.FrameLocalShadowViews;
    bool& GpuCullOn = F.GpuCullOn;

    // Pass 1: Clear GPU indirect draw count buffer (and indirect commands if fallback path)
    const bool NeedsZeroIndirect = !RhiDevice.GetProperties().SupportsDrawIndirectCount;
    Graph.AddPass(
        "ResetIndirectCountsPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteBuffer(RenderGraphCounts, rhi::ResourceState::TransferDestination);
            if (NeedsZeroIndirect) {
                Builder.WriteBuffer(RenderGraphIndirect, rhi::ResourceState::TransferDestination);
            }
        },
        [this, RingSlot, NeedsZeroIndirect, PbrInstanceCount](rhi::CommandList& PassCommand) {
            PassCommand.FillBufferU32(DrawCountBuffers[RingSlot], 0, interop::IndirectViewCount * sizeof(u32), 0u);
            if (NeedsZeroIndirect && PbrInstanceCount > 0u) {
                const u64 IndirectBytes = static_cast<u64>(PbrInstanceCount) * interop::IndirectViewCount *
                    sizeof(rhi::DrawIndexedIndirectCommand);
                PassCommand.FillBufferU32(IndirectBuffers[RingSlot], 0, IndirectBytes, 0u);
            }
        }
    );

    // Pass 2: GPU Frustum Culling Compute Pass (CSM Cascades + Main Camera Views + local light shadow tiles)
    IndirectSliceCapacity = std::max(1u, PbrInstanceCount);
    FrameLocalShadowViews = LocalShadowViews;
    GpuCullOn = ActiveScene.PostProcess.GpuCullingEnabled;

    const bool RunOcclusionCulling = F.RunOcclusionCulling;
    Graph.AddPass(
        "GpuCullInstancesPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadBuffer(RenderGraphInstances, rhi::ResourceState::ShaderRead);
            Builder.WriteBuffer(RenderGraphIndirect, rhi::ResourceState::StorageReadWrite);
            Builder.WriteBuffer(RenderGraphCounts, rhi::ResourceState::StorageReadWrite);
        },
        [this,
         RingSlot,
         PbrInstanceCount,
         IndirectSliceCapacity,
         ActiveCascadeCount,
         CascadeMatrices,
         UnjitteredViewProj,
         GpuCullOn,
         HasDoubleSidedInstances,
         OutlineInstanceCount,
         RunSeeThrough,
         FrameLocalShadowViews,
         ProbeCapture = Probes.Capture,
         RunOcclusionCulling](rhi::CommandList& PassCommand) {
            if (PbrInstanceCount == 0u) {
                return;
            }
            PassCommand.BindComputePipeline(Pipelines.CullPipeline);
            const u32 GroupCountX = (PbrInstanceCount + 63u) / 64u;

            // Reflection probe capture faces: static geometry only, slots IndirectViewProbeFace0 + face.
            for (u32 Face = 0; ProbeCapture.Active && Face < interop::ProbeFaceViewCount; ++Face) {
                const u32 Slot = interop::IndirectViewProbeFace0 + Face;
                CullPushConstants Push{};
                Push.FrustumPlanes = ExtractFrustumPlanesZo(ProbeCapture.FaceViewProj[Face]);
                Push.InstanceCount = PbrInstanceCount;
                Push.InstanceBufferBindless = InstanceBindless[RingSlot];
                Push.IndirectBufferBindless = IndirectBindless[RingSlot];
                Push.CountBufferBindless = DrawCountBindless[RingSlot];
                Push.CountElementIndex = Slot;
                Push.IndirectBaseOffset = Slot * IndirectSliceCapacity;
                Push.FilterFlags = interop::CullFilterStaticOnly;
                Push.CullingEnabled = GpuCullOn ? 1u : 0u;
                PassCommand.PushComputeConstants(Pipelines.CullPipeline, &Push, sizeof(Push), 0);
                PassCommand.Dispatch(GroupCountX, 1, 1);
            }

            for (u32 CascadeIndex = 0; CascadeIndex < ActiveCascadeCount; ++CascadeIndex) {
                CullPushConstants Push{};
                Push.FrustumPlanes = ExtractFrustumPlanesZo(CascadeMatrices[CascadeIndex]);
                // Disable ortho near plane because ShadowPipeline uses DepthClampEnable=true
                // to clamp tall/distant sunward shadow casters to z=0.0.
                Push.FrustumPlanes[4] = core::Vec4{0.0f, 0.0f, 0.0f, 1.0f};
                Push.InstanceCount = PbrInstanceCount;
                Push.InstanceBufferBindless = InstanceBindless[RingSlot];
                Push.IndirectBufferBindless = IndirectBindless[RingSlot];
                Push.CountBufferBindless = DrawCountBindless[RingSlot];
                Push.CountElementIndex = CascadeIndex;
                Push.IndirectBaseOffset = CascadeIndex * IndirectSliceCapacity;
                Push.FilterFlags = interop::CullFilterShadowCasters;
                Push.CullingEnabled = GpuCullOn ? 1u : 0u;
                PassCommand.PushComputeConstants(Pipelines.CullPipeline, &Push, sizeof(Push), 0);
                PassCommand.Dispatch(GroupCountX, 1, 1);
            }

            // Local shadow tiles: slots IndirectViewLocalShadow0 + tile index (shadow casters only).
            for (u32 TileIndex = 0; TileIndex < static_cast<u32>(FrameLocalShadowViews.size()); ++TileIndex) {
                const u32 Slot = interop::IndirectViewLocalShadow0 + TileIndex;
                CullPushConstants Push{};
                Push.FrustumPlanes = ExtractFrustumPlanesZo(FrameLocalShadowViews[TileIndex].ViewProj);
                Push.InstanceCount = PbrInstanceCount;
                Push.InstanceBufferBindless = InstanceBindless[RingSlot];
                Push.IndirectBufferBindless = IndirectBindless[RingSlot];
                Push.CountBufferBindless = DrawCountBindless[RingSlot];
                Push.CountElementIndex = Slot;
                Push.IndirectBaseOffset = Slot * IndirectSliceCapacity;
                Push.FilterFlags = interop::CullFilterShadowCasters;
                Push.CullingEnabled = GpuCullOn ? 1u : 0u;
                PassCommand.PushComputeConstants(Pipelines.CullPipeline, &Push, sizeof(Push), 0);
                PassCommand.Dispatch(GroupCountX, 1, 1);
            }

            // Main View Slots 4 / 5 (single / double sided): filled by OcclusionCullEarlyPass instead when occlusion
            // culling runs.
            CullPushConstants MainPush{};
            MainPush.FrustumPlanes = ExtractFrustumPlanesZo(UnjitteredViewProj);
            MainPush.InstanceCount = PbrInstanceCount;
            MainPush.InstanceBufferBindless = InstanceBindless[RingSlot];
            MainPush.IndirectBufferBindless = IndirectBindless[RingSlot];
            MainPush.CountBufferBindless = DrawCountBindless[RingSlot];
            MainPush.CountElementIndex = interop::IndirectViewMainSingleSided;
            MainPush.IndirectBaseOffset = interop::IndirectViewMainSingleSided * IndirectSliceCapacity;
            MainPush.FilterFlags = HasDoubleSidedInstances ? interop::CullFilterSingleSided : 0u;
            MainPush.CullingEnabled = GpuCullOn ? 1u : 0u;
            if (!RunOcclusionCulling) {
                PassCommand.PushComputeConstants(Pipelines.CullPipeline, &MainPush, sizeof(MainPush), 0);
                PassCommand.Dispatch(GroupCountX, 1, 1);
            }

            if (HasDoubleSidedInstances && !RunOcclusionCulling) {
                MainPush.CountElementIndex = interop::IndirectViewMainDoubleSided;
                MainPush.IndirectBaseOffset = interop::IndirectViewMainDoubleSided * IndirectSliceCapacity;
                MainPush.FilterFlags = interop::CullFilterDoubleSided;
                PassCommand.PushComputeConstants(Pipelines.CullPipeline, &MainPush, sizeof(MainPush), 0);
                PassCommand.Dispatch(GroupCountX, 1, 1);
            }

            // Main View Slot 6: Toon instances drawn again as inverted-hull outlines
            if (OutlineInstanceCount > 0u) {
                MainPush.CountElementIndex = interop::IndirectViewOutline;
                MainPush.IndirectBaseOffset = interop::IndirectViewOutline * IndirectSliceCapacity;
                MainPush.FilterFlags = interop::CullFilterOutline;
                PassCommand.PushComputeConstants(Pipelines.CullPipeline, &MainPush, sizeof(MainPush), 0);
                PassCommand.Dispatch(GroupCountX, 1, 1);
            }

            // Main View Slot 7: Toon hair instances re-drawn to tag the prepass stencil
            if (RunSeeThrough) {
                MainPush.CountElementIndex = interop::IndirectViewHairStencil;
                MainPush.IndirectBaseOffset = interop::IndirectViewHairStencil * IndirectSliceCapacity;
                MainPush.FilterFlags = interop::CullFilterHairStencil;
                PassCommand.PushComputeConstants(Pipelines.CullPipeline, &MainPush, sizeof(MainPush), 0);
                PassCommand.Dispatch(GroupCountX, 1, 1);
            }
        }
    );
    if (F.RunOcclusionCulling) {
        AddOcclusionCullEarlyPass(F);
    }
}

// Early occlusion phase: main view instances in the frustum that were visible last frame (OcclusionCulling.slang).
void Renderer::ImplState::AddOcclusionCullEarlyPass(FrameState& F) {
    F.RenderGraphOcclusionVisibility =
        Graph.ImportBuffer("OcclusionVisibility", Occlusion.Visibility, rhi::ResourceState::StorageReadWrite);
    // Each frame ends with the late phase reading the depth pyramid and writing the visibility words.
    F.RenderGraphDepthPyramid =
        Graph.ImportBuffer("DepthPyramid", Occlusion.DepthPyramid, rhi::ResourceState::ShaderRead);
    LastStats.OcclusionCullingRan = true;
    LastStats.OcclusionCulledInstances = Occlusion.LastOccluded;
    LastStats.OcclusionLateInstances = Occlusion.LastLateDrawn;

    if (Occlusion.VisibilityNeedsReset) {
        // New buffer: count everything as visible so the early phase draws it (the late phase then corrects).
        Occlusion.VisibilityNeedsReset = false;
        const u64 Bytes = static_cast<u64>(Occlusion.VisibilityCapacity) * sizeof(u32);
        Graph.AddPass(
            "OcclusionVisibilityResetPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteBuffer(F.RenderGraphOcclusionVisibility, rhi::ResourceState::TransferDestination);
            },
            [this, Bytes](rhi::CommandList& PassCommand) {
                PassCommand.FillBufferU32(Occlusion.Visibility, 0, Bytes, 1u);
            }
        );
    }

    OcclusionCullPushConstants Push{};
    Push.ParamsBufferBindless = Occlusion.Params.Bindless[F.RingSlot];
    Push.InstanceBufferBindless = InstanceBindless[F.RingSlot];
    Push.IndirectBufferBindless = IndirectBindless[F.RingSlot];
    Push.CountBufferBindless = DrawCountBindless[F.RingSlot];
    Push.VisibilityBufferBindless = Occlusion.VisibilityBindless;
    Push.DepthPyramidBufferBindless = Occlusion.DepthPyramidBindless;
    Push.StatsBufferBindless = Occlusion.Stats.Bindless[F.RingSlot];
    Push.Phase = 0u;
    const u32 GroupCountX = (F.PbrInstanceCount + 63u) / 64u;
    Graph.AddPass(
        "OcclusionCullEarlyPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadBuffer(F.RenderGraphInstances, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphOcclusionVisibility, rhi::ResourceState::ShaderRead);
            Builder.WriteBuffer(F.RenderGraphIndirect, rhi::ResourceState::StorageReadWrite);
            Builder.WriteBuffer(F.RenderGraphCounts, rhi::ResourceState::StorageReadWrite);
        },
        [this, Push, GroupCountX](rhi::CommandList& PassCommand) {
            PassCommand.BindComputePipeline(Pipelines.OcclusionCullPipeline);
            PassCommand.PushComputeConstants(Pipelines.OcclusionCullPipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch(GroupCountX, 1, 1);
        }
    );
}

// After the early prepass: reduce its depth into the depth pyramid levels, test every main view instance against them
// (late phase: draws the newly visible ones into late slots and stores next frame's visibility), then add the late
// instances (and the hair stencil, which needs every hair's depth) to the prepass.
void Renderer::ImplState::AddOcclusionCullLatePasses(FrameState& F) {
    for (u32 Level = 0; Level < Occlusion.LevelCount; ++Level) {
        DepthPyramidBuildPushConstants Push{};
        Push.SourceDepthBindless = PrepassDepthBindless;
        Push.DepthPyramidBufferBindless = Occlusion.DepthPyramidBindless;
        Push.Mode = (Level == 0u) ? 0u : 1u;
        Push.SourceOffset = (Level == 0u) ? 0u : Occlusion.LevelOffsets[Level - 1u];
        Push.SourceSize = (Level == 0u) ? std::array<u32, 2>{std::max(1u, F.ViewW), std::max(1u, F.ViewH)}
                                        : Occlusion.LevelSizes[Level - 1u];
        Push.TargetOffset = Occlusion.LevelOffsets[Level];
        Push.TargetSize = Occlusion.LevelSizes[Level];
        Graph.AddPass(
            "DepthPyramidBuildPass_" + std::to_string(Level),
            [&](RenderGraph::PassBuilder& Builder) {
                if (Level == 0u) {
                    Builder.ReadTexture(F.RenderGraphPrepassDepth, rhi::ResourceState::ShaderRead);
                }
                Builder.WriteBuffer(F.RenderGraphDepthPyramid, rhi::ResourceState::StorageReadWrite);
            },
            [this, Push](rhi::CommandList& PassCommand) {
                PassCommand.BindComputePipeline(Pipelines.DepthPyramidBuildPipeline);
                PassCommand.PushComputeConstants(Pipelines.DepthPyramidBuildPipeline, &Push, sizeof(Push), 0);
                PassCommand.Dispatch((Push.TargetSize[0] + 7u) / 8u, (Push.TargetSize[1] + 7u) / 8u, 1);
            }
        );
    }

    OcclusionCullPushConstants CullPush{};
    CullPush.ParamsBufferBindless = Occlusion.Params.Bindless[F.RingSlot];
    CullPush.InstanceBufferBindless = InstanceBindless[F.RingSlot];
    CullPush.IndirectBufferBindless = IndirectBindless[F.RingSlot];
    CullPush.CountBufferBindless = DrawCountBindless[F.RingSlot];
    CullPush.VisibilityBufferBindless = Occlusion.VisibilityBindless;
    CullPush.DepthPyramidBufferBindless = Occlusion.DepthPyramidBindless;
    CullPush.StatsBufferBindless = Occlusion.Stats.Bindless[F.RingSlot];
    CullPush.Phase = 1u;
    const u32 GroupCountX = (F.PbrInstanceCount + 63u) / 64u;
    Graph.AddPass(
        "OcclusionCullLatePass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadBuffer(F.RenderGraphInstances, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphDepthPyramid, rhi::ResourceState::ShaderRead);
            Builder.WriteBuffer(F.RenderGraphOcclusionVisibility, rhi::ResourceState::StorageReadWrite);
            Builder.WriteBuffer(F.RenderGraphIndirect, rhi::ResourceState::StorageReadWrite);
            Builder.WriteBuffer(F.RenderGraphCounts, rhi::ResourceState::StorageReadWrite);
        },
        [this, CullPush, GroupCountX](rhi::CommandList& PassCommand) {
            PassCommand.BindComputePipeline(Pipelines.OcclusionCullPipeline);
            PassCommand.PushComputeConstants(Pipelines.OcclusionCullPipeline, &CullPush, sizeof(CullPush), 0);
            PassCommand.Dispatch(GroupCountX, 1, 1);
        }
    );

    const u32 RingSlot = F.RingSlot;
    const u32 ViewW = F.ViewW;
    const u32 ViewH = F.ViewH;
    const u32 PbrInstanceCount = F.PbrInstanceCount;
    const u32 IndirectSliceCapacity = F.IndirectSliceCapacity;
    const bool HasDoubleSidedInstances = F.HasDoubleSidedInstances;
    const bool RunSeeThrough = F.RunSeeThrough;
    Graph.AddPass(
        "DepthStencilPrepassLate",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteDepth(F.RenderGraphPrepassDepth, false, 1.0f);
            DeclarePbrGeometryReads(F, Builder);
            Builder.ReadBuffer(F.RenderGraphIndirect, rhi::ResourceState::IndirectArgument);
            Builder.ReadBuffer(F.RenderGraphCounts, rhi::ResourceState::IndirectArgument);
        },
        [this, RingSlot, ViewW, ViewH, PbrInstanceCount, IndirectSliceCapacity, HasDoubleSidedInstances, RunSeeThrough](
            rhi::CommandList& PassCommand
        ) {
            PassCommand.SetViewportAndScissor(ViewW, ViewH, true);
            PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer());
            PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer());
            PbrPushConstants Push{};
            Push.GlobalsBufferBindless = GlobalsBindless[RingSlot];
            Push.InstanceBufferBindless = InstanceBindless[RingSlot];
            Push.PassFlags = interop::PassFlagNoSceneDepth;
            const auto DrawView = [&](rhi::GraphicsPipelineHandle Pipeline, u32 ViewSlot) {
                PassCommand.BindGraphicsPipeline(Pipeline);
                PassCommand.PushConstants(Pipeline, &Push, sizeof(Push), 0);
                PassCommand.DrawIndexedIndirectCount(
                    IndirectBuffers[RingSlot],
                    static_cast<u64>(ViewSlot) * IndirectSliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand),
                    DrawCountBuffers[RingSlot],
                    ViewSlot * sizeof(u32),
                    PbrInstanceCount
                );
                ++LastStats.DrawCalls;
                LastStats.IndirectDrawMaxCount += PbrInstanceCount;
            };
            DrawView(Pipelines.PrepassSingleSidedPipeline, interop::IndirectViewMainLateSingleSided);
            if (HasDoubleSidedInstances) {
                DrawView(Pipelines.PrepassDoubleSidedPipeline, interop::IndirectViewMainLateDoubleSided);
            }
            if (RunSeeThrough) {
                // Hair re-drawn at equal depth: stencil = StencilRefHair where bangs are front-most.
                DrawView(Pipelines.PrepassHairStencilPipeline, interop::IndirectViewHairStencil);
            }
        }
    );
}

void Renderer::ImplState::AddShadowPasses(FrameState& F) {
    u32& PbrInstanceCount = F.PbrInstanceCount;
    u32& RingSlot = F.RingSlot;
    u32& ActiveCascadeCount = F.ActiveCascadeCount;
    std::array<core::Mat4, 4>& CascadeMatrices = F.CascadeMatrices;
    RenderGraphBufferHandle& RenderGraphInstances = F.RenderGraphInstances;
    RenderGraphBufferHandle& RenderGraphMaterials = F.RenderGraphMaterials;
    RenderGraphBufferHandle& RenderGraphSkinVertex = F.RenderGraphSkinVertex;
    RenderGraphBufferHandle& RenderGraphBones = F.RenderGraphBones;
    RenderGraphBufferHandle& RenderGraphMorphDeltas = F.RenderGraphMorphDeltas;
    RenderGraphBufferHandle& RenderGraphActiveMorphs = F.RenderGraphActiveMorphs;
    RenderGraphTextureHandle& RenderGraphShadowArray = F.RenderGraphShadowArray;
    RenderGraphTextureHandle& RenderGraphLocalShadowAtlas = F.RenderGraphLocalShadowAtlas;
    RenderGraphBufferHandle& RenderGraphIndirect = F.RenderGraphIndirect;
    RenderGraphBufferHandle& RenderGraphCounts = F.RenderGraphCounts;
    RenderGraphBufferHandle& RenderGraphExtraVertex = F.RenderGraphExtraVertex;
    u32& IndirectSliceCapacity = F.IndirectSliceCapacity;
    std::vector<LocalShadowView>& FrameLocalShadowViews = F.FrameLocalShadowViews;

    // Pass 3..6: Directional Cascaded Shadow Map Depth Passes
    const u32 ShadowResolution = ShadowMapResolution;
    for (u32 CascadeIndex = 0; CascadeIndex < ActiveCascadeCount; ++CascadeIndex) {
        const core::Mat4 CascadeMatrix = CascadeMatrices[CascadeIndex];
        Graph.AddPass(
            "CsmShadowPass_" + std::to_string(CascadeIndex),
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteDepthSubresource(RenderGraphShadowArray, 0, CascadeIndex, true, 1.0f);
                Builder.ReadBuffer(RenderGraphInstances, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphMaterials, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphExtraVertex, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphSkinVertex, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphBones, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphMorphDeltas, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphActiveMorphs, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphIndirect, rhi::ResourceState::IndirectArgument);
                Builder.ReadBuffer(RenderGraphCounts, rhi::ResourceState::IndirectArgument);
            },
            [this, RingSlot, CascadeIndex, CascadeMatrix, ShadowResolution, PbrInstanceCount, IndirectSliceCapacity](
                rhi::CommandList& PassCommand
            ) {
                if (PbrInstanceCount == 0u) {
                    return;
                }
                PassCommand.SetViewportAndScissor(ShadowResolution, ShadowResolution, true);
                PassCommand.BindGraphicsPipeline(Pipelines.ShadowPipeline);
                PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer());
                PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer());

                ShadowPushConstants Push{};
                Push.LightViewProj = CascadeMatrix;
                Push.InstanceBufferBindless = InstanceBindless[RingSlot];
                Push.MaterialBufferBindless = AssetCache.GetMaterialBindlessIndex();
                Push.ExtraVertexBufferBindless = AssetCache.GetExtraVertexBindlessIndex();
                Push.SkinVertexBufferBindless = AssetCache.GetSkinVertexBindlessIndex();
                Push.BonePaletteBufferBindless = BonePaletteBindless[RingSlot];
                Push.MorphDeltaBufferBindless = AssetCache.GetMorphDeltaBindlessIndex();
                Push.ActiveMorphBufferBindless = ActiveMorphBindless[RingSlot];
                PassCommand.PushConstants(Pipelines.ShadowPipeline, &Push, sizeof(Push), 0);

                const u64 CommandOffset =
                    static_cast<u64>(CascadeIndex) * IndirectSliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand);
                PassCommand.DrawIndexedIndirectCount(
                    IndirectBuffers[RingSlot],
                    CommandOffset,
                    DrawCountBuffers[RingSlot],
                    CascadeIndex * sizeof(u32),
                    PbrInstanceCount
                );
                ++LastStats.DrawCalls;
                LastStats.IndirectDrawMaxCount += PbrInstanceCount;
            }
        );
    }

    // Pass 6a: local light shadow atlas, one viewport tile per shadowed spot and six per shadowed point light.
    if (!FrameLocalShadowViews.empty()) {
        RenderGraphLocalShadowAtlas =
            Graph.ImportTexture("LocalShadowAtlas", LocalShadowAtlasTexture, LocalShadowAtlasState, 1u, 1u);
        LastStats.LocalShadowTiles = static_cast<u32>(FrameLocalShadowViews.size());
        Graph.AddPass(
            "LocalShadowAtlasPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteDepthSubresource(RenderGraphLocalShadowAtlas, 0, 0, true, 1.0f);
                Builder.ReadBuffer(RenderGraphInstances, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphMaterials, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphExtraVertex, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphSkinVertex, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphBones, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphMorphDeltas, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphActiveMorphs, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphIndirect, rhi::ResourceState::IndirectArgument);
                Builder.ReadBuffer(RenderGraphCounts, rhi::ResourceState::IndirectArgument);
            },
            [this, RingSlot, PbrInstanceCount, IndirectSliceCapacity, FrameLocalShadowViews](
                rhi::CommandList& PassCommand
            ) {
                if (PbrInstanceCount == 0u) {
                    return;
                }
                PassCommand.BindGraphicsPipeline(Pipelines.ShadowPipeline);
                PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer());
                PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer());
                for (u32 TileIndex = 0; TileIndex < static_cast<u32>(FrameLocalShadowViews.size()); ++TileIndex) {
                    const ImplState::LocalShadowView& View = FrameLocalShadowViews[TileIndex];
                    PassCommand.SetViewportRect(
                        static_cast<i32>(View.X),
                        static_cast<i32>(View.Y),
                        View.Size,
                        View.Size,
                        true
                    );
                    ShadowPushConstants Push{};
                    Push.LightViewProj = View.ViewProj;
                    Push.InstanceBufferBindless = InstanceBindless[RingSlot];
                    Push.MaterialBufferBindless = AssetCache.GetMaterialBindlessIndex();
                    Push.ExtraVertexBufferBindless = AssetCache.GetExtraVertexBindlessIndex();
                    Push.SkinVertexBufferBindless = AssetCache.GetSkinVertexBindlessIndex();
                    Push.BonePaletteBufferBindless = BonePaletteBindless[RingSlot];
                    Push.MorphDeltaBufferBindless = AssetCache.GetMorphDeltaBindlessIndex();
                    Push.ActiveMorphBufferBindless = ActiveMorphBindless[RingSlot];
                    PassCommand.PushConstants(Pipelines.ShadowPipeline, &Push, sizeof(Push), 0);

                    const u32 Slot = interop::IndirectViewLocalShadow0 + TileIndex;
                    const u64 CommandOffset =
                        static_cast<u64>(Slot) * IndirectSliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand);
                    PassCommand.DrawIndexedIndirectCount(
                        IndirectBuffers[RingSlot],
                        CommandOffset,
                        DrawCountBuffers[RingSlot],
                        Slot * sizeof(u32),
                        PbrInstanceCount
                    );
                    ++LastStats.DrawCalls;
                    LastStats.IndirectDrawMaxCount += PbrInstanceCount;
                }
            }
        );
    }
}

// Pass 6b: reflection probe capture. Each face renders the static geometry (double-sided, lit like the main view
// with the shadow maps of this frame) and the sky into the scratch targets, then copies itself into a face of the
// capture cube. AddReflectionProbeFilterPasses turns the capture cube into the probe's cubemaps.
void Renderer::ImplState::AddReflectionProbeCapturePasses(FrameState& F) {
    LastStats.ReflectionProbes = static_cast<u32>(Probes.CpuProbes.size());
    if (!Probes.Capture.Active) {
        return;
    }
    LastStats.ReflectionProbeCaptured = true;
    LastStats.ReflectionProbeCaptures = Probes.CapturesDone;
    F.RenderGraphProbeFaceColor =
        Graph.ImportTexture("ReflectionProbeFaceColor", Probes.FaceColor, Probes.FaceColorState);
    F.RenderGraphProbeFaceVelocity =
        Graph.ImportTexture("ReflectionProbeFaceVelocity", Probes.FaceVelocity, Probes.FaceVelocityState);
    F.RenderGraphProbeFaceDepth =
        Graph.ImportTexture("ReflectionProbeFaceDepth", Probes.FaceDepth, Probes.FaceDepthState);
    F.RenderGraphProbeCaptureCube =
        Graph.ImportTexture("ReflectionProbeCaptureCube", Probes.CaptureCube, Probes.CaptureCubeState, 1u, 6u);

    const u32 RingSlot = F.RingSlot;
    const u32 PbrInstanceCount = F.PbrInstanceCount;
    const u32 IndirectSliceCapacity = F.IndirectSliceCapacity;
    for (u32 Face = 0; Face < ReflectionProbeFaceCount; ++Face) {
        const u32 FaceGlobalsBindless = Probes.FaceGlobals[Face].Bindless[RingSlot];
        Graph.AddPass(
            "ReflectionProbeFacePass_" + std::to_string(Face),
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteColor(F.RenderGraphProbeFaceColor, true, core::Vec4{0.0f, 0.0f, 0.0f, 1.0f});
                Builder.WriteColor(F.RenderGraphProbeFaceVelocity, true, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
                Builder.WriteDepth(F.RenderGraphProbeFaceDepth, true, 1.0f);
                Builder.ReadTexture(F.RenderGraphShadowArray, rhi::ResourceState::ShaderRead);
                if (F.RenderGraphLocalShadowAtlas.IsValid()) {
                    Builder.ReadTexture(F.RenderGraphLocalShadowAtlas, rhi::ResourceState::ShaderRead);
                }
                DeclarePbrGeometryReads(F, Builder);
                Builder.ReadBuffer(F.RenderGraphIndirect, rhi::ResourceState::IndirectArgument);
                Builder.ReadBuffer(F.RenderGraphCounts, rhi::ResourceState::IndirectArgument);
            },
            [this, RingSlot, Face, FaceGlobalsBindless, PbrInstanceCount, IndirectSliceCapacity](
                rhi::CommandList& PassCommand
            ) {
                PassCommand.SetViewportAndScissor(ProbeCaptureDimension, ProbeCaptureDimension, true);
                if (PbrInstanceCount > 0u) {
                    PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer());
                    PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer());
                    PbrPushConstants PbrPush{};
                    PbrPush.GlobalsBufferBindless = FaceGlobalsBindless;
                    PbrPush.InstanceBufferBindless = InstanceBindless[RingSlot];
                    PassCommand.BindGraphicsPipeline(Pipelines.PbrDoubleSidedPipeline);
                    PassCommand.PushConstants(Pipelines.PbrDoubleSidedPipeline, &PbrPush, sizeof(PbrPush), 0);
                    const u32 Slot = interop::IndirectViewProbeFace0 + Face;
                    const u64 CommandOffset =
                        static_cast<u64>(Slot) * IndirectSliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand);
                    PassCommand.DrawIndexedIndirectCount(
                        IndirectBuffers[RingSlot],
                        CommandOffset,
                        DrawCountBuffers[RingSlot],
                        Slot * sizeof(u32),
                        PbrInstanceCount
                    );
                    ++LastStats.DrawCalls;
                    LastStats.IndirectDrawMaxCount += PbrInstanceCount;
                }
                PassCommand.SetViewportAndScissor(ProbeCaptureDimension, ProbeCaptureDimension, false);
                PassCommand.BindGraphicsPipeline(Pipelines.SkyboxPipeline);
                SkyboxPushConstants SkyPush{};
                SkyPush.GlobalsBufferBindless = FaceGlobalsBindless;
                PassCommand.PushConstants(Pipelines.SkyboxPipeline, &SkyPush, sizeof(SkyPush), 0);
                PassCommand.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );

        const core::Mat4 RotationViewProj = Probes.Capture.FaceRotationViewProj[Face];
        Graph.AddPass(
            "ReflectionProbeCopyPass_" + std::to_string(Face),
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteColorSubresource(F.RenderGraphProbeCaptureCube, 0u, Face, false);
                Builder.ReadTexture(F.RenderGraphProbeFaceColor, rhi::ResourceState::ShaderRead);
            },
            [this, Face, RotationViewProj](rhi::CommandList& PassCommand) {
                PassCommand.SetViewportAndScissor(ProbeCaptureDimension, ProbeCaptureDimension, false);
                PassCommand.BindGraphicsPipeline(Pipelines.ReflectionProbeCapturePipeline);
                ReflectionProbeCapturePushConstants Push{};
                Push.FaceViewProj = RotationViewProj;
                Push.Mode = 0u;
                Push.FaceIndex = Face;
                Push.SourceBindless = Probes.FaceColorBindless;
                Push.TargetDimension = ProbeCaptureDimension;
                PassCommand.PushConstants(Pipelines.ReflectionProbeCapturePipeline, &Push, sizeof(Push), 0);
                PassCommand.Draw(3, 1, 0, 0);
            }
        );
    }
    AddReflectionProbeFilterPasses(F);
}

// Capture cube -> SourceCube mips (box filter) -> the probe slot's irradiance cube and GGX prefiltered mips (the
// sky IBL's bake modes 1 and 2). The last pass leaves both probe cubes readable for this frame's shading.
void Renderer::ImplState::AddReflectionProbeFilterPasses(FrameState& F) {
    ReflectionProbeSlot& Slot = Probes.Slots[Probes.Capture.SlotIndex];
    F.RenderGraphProbeSourceCube =
        Graph
            .ImportTexture("ReflectionProbeSourceCube", Probes.SourceCube, Probes.SourceCubeState, ProbeSourceMips, 6u);
    F.RenderGraphProbeIrradiance =
        Graph.ImportTexture("ReflectionProbeIrradiance", Slot.Irradiance, Slot.IrradianceState, 1u, 6u);
    F.RenderGraphProbePrefiltered = Graph.ImportTexture(
        "ReflectionProbePrefiltered",
        Slot.Prefiltered,
        Slot.PrefilteredState,
        PrefilterCubeMips,
        6u
    );

    // One fullscreen pass per (target, mip, face); Setup declares the subresource written and the cube read.
    const auto AddCubeFacePass = [&](std::string Name,
                                     RenderGraphTextureHandle Target,
                                     RenderGraphTextureHandle Source,
                                     u32 Mip,
                                     u32 Face,
                                     RenderGraphPassExecuteFunction Execute) {
        Graph.AddPass(
            std::move(Name),
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteColorSubresource(Target, Mip, Face, false);
                Builder.ReadTexture(Source, rhi::ResourceState::ShaderRead);
            },
            std::move(Execute)
        );
    };

    for (u32 Mip = 0; Mip < ProbeSourceMips; ++Mip) {
        const u32 MipDimension = std::max(1u, ProbeCaptureDimension >> Mip);
        for (u32 Face = 0; Face < ReflectionProbeFaceCount; ++Face) {
            AddCubeFacePass(
                "ReflectionProbeSourcePass_" + std::to_string(Mip) + "_" + std::to_string(Face),
                F.RenderGraphProbeSourceCube,
                F.RenderGraphProbeCaptureCube,
                Mip,
                Face,
                [this, Face, MipDimension](rhi::CommandList& PassCommand) {
                    PassCommand.SetViewportAndScissor(MipDimension, MipDimension, false);
                    PassCommand.BindGraphicsPipeline(Pipelines.ReflectionProbeCapturePipeline);
                    ReflectionProbeCapturePushConstants Push{};
                    Push.Mode = 1u;
                    Push.FaceIndex = Face;
                    Push.SourceBindless = Probes.CaptureCubeBindless;
                    Push.TargetDimension = MipDimension;
                    PassCommand.PushConstants(Pipelines.ReflectionProbeCapturePipeline, &Push, sizeof(Push), 0);
                    PassCommand.Draw(3, 1, 0, 0);
                }
            );
        }
    }

    const u32 SourceBindless = Probes.SourceCubeBindless;
    const auto BakeExecute = [this, SourceBindless](u32 Mode, u32 Face, u32 Dimension, f32 Roughness) {
        return [this, SourceBindless, Mode, Face, Dimension, Roughness](rhi::CommandList& PassCommand) {
            PassCommand.SetViewportAndScissor(Dimension, Dimension, false);
            PassCommand.BindGraphicsPipeline(Pipelines.IblCubeBakePipeline);
            IblBakePushConstants Push{};
            Push.SunDirectionAndRoughness.w = Roughness;
            Push.Mode = Mode;
            Push.FaceIndex = Face;
            Push.SourceCubeBindless = SourceBindless;
            Push.SampleCount = 64;
            PassCommand.PushConstants(Pipelines.IblCubeBakePipeline, &Push, sizeof(Push), 0);
            PassCommand.Draw(3, 1, 0, 0);
        };
    };
    for (u32 Face = 0; Face < ReflectionProbeFaceCount; ++Face) {
        AddCubeFacePass(
            "ReflectionProbeIrradiancePass_" + std::to_string(Face),
            F.RenderGraphProbeIrradiance,
            F.RenderGraphProbeSourceCube,
            0u,
            Face,
            BakeExecute(1u, Face, IrradianceCubeDimension, 0.0f)
        );
    }
    for (u32 Mip = 0; Mip < PrefilterCubeMips; ++Mip) {
        const u32 MipDimension = std::max(1u, PrefilterCubeDimension >> Mip);
        const f32 Roughness = static_cast<f32>(Mip) / static_cast<f32>(PrefilterCubeMips - 1u);
        for (u32 Face = 0; Face < ReflectionProbeFaceCount; ++Face) {
            AddCubeFacePass(
                "ReflectionProbePrefilterPass_" + std::to_string(Mip) + "_" + std::to_string(Face),
                F.RenderGraphProbePrefiltered,
                F.RenderGraphProbeSourceCube,
                Mip,
                Face,
                BakeExecute(2u, Face, MipDimension, Roughness)
            );
        }
    }

    Graph.AddPass(
        "ReflectionProbeFinishPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadTexture(F.RenderGraphProbeIrradiance, rhi::ResourceState::ShaderRead);
            Builder.ReadTexture(F.RenderGraphProbePrefiltered, rhi::ResourceState::ShaderRead);
            Builder.MarkSideEffect();
        },
        [](rhi::CommandList& /*PassCommand*/) {}
    );
}

void Renderer::ImplState::StoreReflectionProbeStates(const FrameState& F) {
    const auto Store = [&](RenderGraphTextureHandle Handle, rhi::ResourceState& State) {
        if (Handle.IsValid()) {
            State = Graph.GetFinalTextureState(Handle);
        }
    };
    Store(F.RenderGraphProbeFaceColor, Probes.FaceColorState);
    Store(F.RenderGraphProbeFaceVelocity, Probes.FaceVelocityState);
    Store(F.RenderGraphProbeFaceDepth, Probes.FaceDepthState);
    Store(F.RenderGraphProbeCaptureCube, Probes.CaptureCubeState);
    Store(F.RenderGraphProbeSourceCube, Probes.SourceCubeState);
    if (Probes.Capture.Active) {
        ReflectionProbeSlot& Slot = Probes.Slots[Probes.Capture.SlotIndex];
        Store(F.RenderGraphProbeIrradiance, Slot.IrradianceState);
        Store(F.RenderGraphProbePrefiltered, Slot.PrefilteredState);
    }
}

void Renderer::ImplState::AddPrepassAndOcclusionPasses(FrameState& F) {
    core::Vec3& SafeSun = F.SafeSun;
    u32& PbrInstanceCount = F.PbrInstanceCount;
    bool& HasDoubleSidedInstances = F.HasDoubleSidedInstances;
    bool& RunDepthPrepass = F.RunDepthPrepass;
    bool& RunSeeThrough = F.RunSeeThrough;
    bool& RunScreenOcclusion = F.RunScreenOcclusion;
    core::Vec2& ScreenJitterNdc = F.ScreenJitterNdc;
    u32& RingSlot = F.RingSlot;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    CameraData& Camera = F.Camera;
    RenderGraphTextureHandle& RenderGraphPrepassDepth = F.RenderGraphPrepassDepth;
    std::array<RenderGraphTextureHandle, 2>& RenderGraphScreenOcclusion = F.RenderGraphScreenOcclusion;
    RenderGraphBufferHandle& RenderGraphIndirect = F.RenderGraphIndirect;
    RenderGraphBufferHandle& RenderGraphCounts = F.RenderGraphCounts;
    u32& IndirectSliceCapacity = F.IndirectSliceCapacity;

    // Pass 6b (Optional): Depth / Stencil Prepass for Toon screen-space effects. Rendered into
    // a dedicated D32FloatS8Uint target (the forward pass keeps its own depth buffer) with the
    // same jittered view-projection, so rim-light / bangs-shadow lookups align per pixel.
    const bool RunOcclusionCulling = F.RunOcclusionCulling;
    if (RunDepthPrepass || RunOcclusionCulling) {
        RenderGraphPrepassDepth = Graph.ImportTexture("DepthStencilPrepass", PrepassDepth, PrepassDepthState);
        LastStats.DepthPrepassRendered = true;
        Graph.AddPass(
            "DepthStencilPrepass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteDepth(RenderGraphPrepassDepth, true, 1.0f);
                DeclarePbrGeometryReads(F, Builder);
                Builder.ReadBuffer(RenderGraphIndirect, rhi::ResourceState::IndirectArgument);
                Builder.ReadBuffer(RenderGraphCounts, rhi::ResourceState::IndirectArgument);
            },
            [this,
             RingSlot,
             ViewW,
             ViewH,
             PbrInstanceCount,
             IndirectSliceCapacity,
             HasDoubleSidedInstances,
             RunSeeThrough,
             RunOcclusionCulling](rhi::CommandList& PassCommand) {
                if (PbrInstanceCount == 0u) {
                    return;
                }
                PassCommand.SetViewportAndScissor(ViewW, ViewH, true);
                PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer());
                PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer());

                PbrPushConstants Push{};
                Push.GlobalsBufferBindless = GlobalsBindless[RingSlot];
                Push.InstanceBufferBindless = InstanceBindless[RingSlot];
                Push.PassFlags = interop::PassFlagNoSceneDepth;

                const auto DrawView = [&](rhi::GraphicsPipelineHandle Pipeline, u32 ViewSlot) {
                    PassCommand.BindGraphicsPipeline(Pipeline);
                    PassCommand.PushConstants(Pipeline, &Push, sizeof(Push), 0);
                    PassCommand.DrawIndexedIndirectCount(
                        IndirectBuffers[RingSlot],
                        static_cast<u64>(ViewSlot) * IndirectSliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand),
                        DrawCountBuffers[RingSlot],
                        ViewSlot * sizeof(u32),
                        PbrInstanceCount
                    );
                    ++LastStats.DrawCalls;
                    LastStats.IndirectDrawMaxCount += PbrInstanceCount;
                };
                DrawView(Pipelines.PrepassSingleSidedPipeline, interop::IndirectViewMainSingleSided);
                if (HasDoubleSidedInstances) {
                    DrawView(Pipelines.PrepassDoubleSidedPipeline, interop::IndirectViewMainDoubleSided);
                }
                if (RunSeeThrough && !RunOcclusionCulling) {
                    // Hair re-drawn at equal depth: stencil = StencilRefHair where bangs are front-most (after the
                    // late occlusion phase instead when occlusion culling runs).
                    DrawView(Pipelines.PrepassHairStencilPipeline, interop::IndirectViewHairStencil);
                }
            }
        );
        if (RunOcclusionCulling) {
            AddOcclusionCullLatePasses(F);
        }
    }

    // Pass 6c (Optional): screen-space AO + sun contact shadows from the prepass depth (ScreenOcclusion.slang),
    // then a depth-aware 4x4 denoise. The forward passes read the result at each pixel's own position.
    if (RunScreenOcclusion) {
        const RenderAmbientOcclusionSettings& AoConfig = ActiveScene.PostProcess.AmbientOcclusion;
        const f32 ContactLengthM = ActiveScene.Environment.ContactShadowLengthM;
        for (u32 Index = 0; Index < 2u; ++Index) {
            RenderGraphScreenOcclusion[Index] = Graph.ImportTexture(
                (Index == 0u) ? "ScreenOcclusionRaw" : "ScreenOcclusion",
                this->ScreenOcclusion[Index],
                ScreenOcclusionStates[Index]
            );
        }
        LastStats.ScreenOcclusionRendered = true;

        ScreenOcclusionPushConstants OcclusionPush{};
        OcclusionPush.DepthBindless = PrepassDepthBindless;
        OcclusionPush.SourceBindless = ScreenOcclusionBindless[0];
        OcclusionPush.Flags =
            (AoConfig.Enabled ? ScreenOcclusionFlagAo : 0u) | (ContactLengthM > 0.0f ? ScreenOcclusionFlagContact : 0u);
        // A moving sample pattern only helps when TAA averages frames; otherwise it would flicker.
        OcclusionPush.NoiseFrame = (ActiveScene.PostProcess.AntiAliasing == AntiAliasingMode::Taa)
            ? static_cast<u32>(TemporalFrame() % 64ULL)
            : 0u;
        OcclusionPush.InverseResolution =
            core::Vec2{1.0f / static_cast<f32>(std::max(1u, ViewW)), 1.0f / static_cast<f32>(std::max(1u, ViewH))};
        OcclusionPush.NearPlane = Camera.NearPlane;
        OcclusionPush.FarPlane = Camera.FarPlane;
        OcclusionPush.HalfFovSlopeY = std::tan(Camera.FovYRadians * 0.5f);
        OcclusionPush.HalfFovSlopeX = OcclusionPush.HalfFovSlopeY * Camera.AspectRatio;
        OcclusionPush.AoRadiusM = AoConfig.RadiusM;
        OcclusionPush.AoFalloffRange = AoConfig.FalloffRange;
        OcclusionPush.AoPower = AoConfig.Power;
        OcclusionPush.AoSliceCount = std::clamp(AoConfig.SliceCount, 1u, 4u);
        OcclusionPush.AoStepsPerSlice = std::clamp(AoConfig.StepsPerSlice, 1u, 8u);
        OcclusionPush.ContactLengthM = ContactLengthM;
        // The shader's view space looks down +Z (engine view space negated along z).
        const core::Vec3 SunView = core::Vec3{Camera.ComputeCameraRelativeView() * core::Vec4{SafeSun, 0.0f}};
        OcclusionPush.SunDirectionView = core::Vec4{glm::normalize(core::Vec3{SunView.x, SunView.y, -SunView.z}), 0.0f};
        OcclusionPush.JitterNdc = ScreenJitterNdc;

        const RenderGraphTextureHandle RenderGraphOcclusionRaw = RenderGraphScreenOcclusion[0];
        const RenderGraphTextureHandle RenderGraphOcclusion = RenderGraphScreenOcclusion[1];
        Graph.AddPass(
            "ScreenOcclusionPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(RenderGraphPrepassDepth, rhi::ResourceState::ShaderRead);
                Builder.WriteColor(RenderGraphOcclusionRaw, false);
            },
            [this, ViewW, ViewH, OcclusionPush](rhi::CommandList& PassCommand) {
                PassCommand.SetViewportAndScissor(ViewW, ViewH, false);
                PassCommand.BindGraphicsPipeline(Pipelines.ScreenOcclusionPipeline);
                PassCommand.PushConstants(Pipelines.ScreenOcclusionPipeline, &OcclusionPush, sizeof(OcclusionPush), 0);
                PassCommand.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );
        Graph.AddPass(
            "ScreenOcclusionDenoisePass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(RenderGraphPrepassDepth, rhi::ResourceState::ShaderRead);
                Builder.ReadTexture(RenderGraphOcclusionRaw, rhi::ResourceState::ShaderRead);
                Builder.WriteColor(RenderGraphOcclusion, false);
            },
            [this, ViewW, ViewH, OcclusionPush](rhi::CommandList& PassCommand) {
                PassCommand.SetViewportAndScissor(ViewW, ViewH, false);
                PassCommand.BindGraphicsPipeline(Pipelines.ScreenOcclusionDenoisePipeline);
                PassCommand
                    .PushConstants(Pipelines.ScreenOcclusionDenoisePipeline, &OcclusionPush, sizeof(OcclusionPush), 0);
                PassCommand.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );
    }
}

// Wireframe visualization mode: the triangle edges of every opaque instance (both cull slices) on top of the dark
// surfaces the opaque draws just wrote.
void Renderer::ImplState::DrawWireframeOverlay(
    rhi::CommandList& PassCommand,
    PbrPushConstants Push,
    u32 RingSlot,
    u32 PbrInstanceCount,
    u32 IndirectSliceCapacity,
    bool IncludeOcclusionLateViews
) {
    Push.PassFlags = interop::PassFlagWireframe;
    PassCommand.BindGraphicsPipeline(Pipelines.PbrWireframePipeline);
    PassCommand.PushConstants(Pipelines.PbrWireframePipeline, &Push, sizeof(Push), 0);
    const u32 ViewCount = IncludeOcclusionLateViews ? 4u : 2u;
    const std::array<u32, 4> Views{
        interop::IndirectViewMainSingleSided,
        interop::IndirectViewMainDoubleSided,
        interop::IndirectViewMainLateSingleSided,
        interop::IndirectViewMainLateDoubleSided,
    };
    for (u32 ViewIndex = 0u; ViewIndex < ViewCount; ++ViewIndex) {
        const u32 View = Views[ViewIndex];
        PassCommand.DrawIndexedIndirectCount(
            IndirectBuffers[RingSlot],
            static_cast<u64>(View) * IndirectSliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand),
            DrawCountBuffers[RingSlot],
            View * sizeof(u32),
            PbrInstanceCount
        );
        ++LastStats.DrawCalls;
        LastStats.IndirectDrawMaxCount += PbrInstanceCount;
    }
}

void Renderer::ImplState::AddOpaquePass(FrameState& F) {
    u32& PbrInstanceCount = F.PbrInstanceCount;
    bool& HasDoubleSidedInstances = F.HasDoubleSidedInstances;
    u32& RingSlot = F.RingSlot;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    RenderGraphTextureHandle& RenderGraphViewportDepth = F.RenderGraphViewportDepth;
    RenderGraphBufferHandle& RenderGraphGlobals = F.RenderGraphGlobals;
    RenderGraphBufferHandle& RenderGraphInstances = F.RenderGraphInstances;
    RenderGraphBufferHandle& RenderGraphMaterials = F.RenderGraphMaterials;
    RenderGraphBufferHandle& RenderGraphSkinVertex = F.RenderGraphSkinVertex;
    RenderGraphBufferHandle& RenderGraphBones = F.RenderGraphBones;
    RenderGraphBufferHandle& RenderGraphMorphDeltas = F.RenderGraphMorphDeltas;
    RenderGraphBufferHandle& RenderGraphActiveMorphs = F.RenderGraphActiveMorphs;
    RenderGraphTextureHandle& RenderGraphHdrColor = F.RenderGraphHdrColor;
    RenderGraphTextureHandle& RenderGraphVelocity = F.RenderGraphVelocity;
    RenderGraphTextureHandle& RenderGraphShadowArray = F.RenderGraphShadowArray;
    RenderGraphTextureHandle& RenderGraphLocalShadowAtlas = F.RenderGraphLocalShadowAtlas;
    RenderGraphTextureHandle& RenderGraphPrepassDepth = F.RenderGraphPrepassDepth;
    std::array<RenderGraphTextureHandle, 2>& RenderGraphScreenOcclusion = F.RenderGraphScreenOcclusion;
    RenderGraphBufferHandle& RenderGraphIndirect = F.RenderGraphIndirect;
    RenderGraphBufferHandle& RenderGraphCounts = F.RenderGraphCounts;
    RenderGraphBufferHandle& RenderGraphExtraVertex = F.RenderGraphExtraVertex;
    u32& IndirectSliceCapacity = F.IndirectSliceCapacity;

    const bool RunOcclusionCulling = F.RunOcclusionCulling;
    const bool DrawWireframe = ActiveScene.PostProcess.VisualizationMode == interop::VisualizationModeWireframe &&
        Pipelines.PbrWireframePipeline.IsValid();

    // Pass 7: HDR Opaque PBR + Skybox Pass (MRT: HdrSceneColor + VelocityBuffer + Depth)
    Graph.AddPass(
        "HdrPbrAndSkyboxPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteColor(RenderGraphHdrColor, true, core::Vec4{0.0f, 0.0f, 0.0f, 1.0f});
            Builder.WriteColor(RenderGraphVelocity, true, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
            Builder.WriteDepth(RenderGraphViewportDepth, true, 1.0f);
            if (RenderGraphPrepassDepth.IsValid()) {
                Builder.ReadTexture(RenderGraphPrepassDepth, rhi::ResourceState::ShaderRead);
            }
            if (RenderGraphScreenOcclusion[1].IsValid()) {
                Builder.ReadTexture(RenderGraphScreenOcclusion[1], rhi::ResourceState::ShaderRead);
            }
            Builder.ReadTexture(RenderGraphShadowArray, rhi::ResourceState::ShaderRead);
            if (RenderGraphLocalShadowAtlas.IsValid()) {
                Builder.ReadTexture(RenderGraphLocalShadowAtlas, rhi::ResourceState::ShaderRead);
            }
            // A probe captured this frame is sampled here.
            if (F.RenderGraphProbeIrradiance.IsValid()) {
                Builder.ReadTexture(F.RenderGraphProbeIrradiance, rhi::ResourceState::ShaderRead);
                Builder.ReadTexture(F.RenderGraphProbePrefiltered, rhi::ResourceState::ShaderRead);
            }
            Builder.ReadBuffer(RenderGraphGlobals, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(RenderGraphInstances, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(RenderGraphMaterials, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(RenderGraphExtraVertex, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(RenderGraphSkinVertex, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(RenderGraphBones, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(RenderGraphMorphDeltas, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(RenderGraphActiveMorphs, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(RenderGraphIndirect, rhi::ResourceState::IndirectArgument);
            Builder.ReadBuffer(RenderGraphCounts, rhi::ResourceState::IndirectArgument);
        },
        [this,
         RingSlot,
         ViewW,
         ViewH,
         PbrInstanceCount,
         IndirectSliceCapacity,
         HasDoubleSidedInstances,
         RunOcclusionCulling,
         DrawWireframe](rhi::CommandList& PassCommand) {
            PassCommand.SetViewportAndScissor(ViewW, ViewH, true);

            if (PbrInstanceCount > 0u) {
                PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer());
                PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer());

                PbrPushConstants PbrPush{};
                PbrPush.GlobalsBufferBindless = GlobalsBindless[RingSlot];
                PbrPush.InstanceBufferBindless = InstanceBindless[RingSlot];
                PbrPush.ExplicitInstanceIndex = 0;
                PbrPush.UseExplicitInstance = 0;

                PassCommand.BindGraphicsPipeline(Pipelines.PbrSingleSidedPipeline);
                PassCommand.PushConstants(Pipelines.PbrSingleSidedPipeline, &PbrPush, sizeof(PbrPush), 0);
                const u64 SingleOffset = static_cast<u64>(interop::IndirectViewMainSingleSided) *
                    IndirectSliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand);
                PassCommand.DrawIndexedIndirectCount(
                    IndirectBuffers[RingSlot],
                    SingleOffset,
                    DrawCountBuffers[RingSlot],
                    interop::IndirectViewMainSingleSided * sizeof(u32),
                    PbrInstanceCount
                );
                ++LastStats.DrawCalls;
                LastStats.IndirectDrawMaxCount += PbrInstanceCount;

                if (HasDoubleSidedInstances) {
                    PassCommand.BindGraphicsPipeline(Pipelines.PbrDoubleSidedPipeline);
                    PassCommand.PushConstants(Pipelines.PbrDoubleSidedPipeline, &PbrPush, sizeof(PbrPush), 0);
                    const u64 DoubleOffset = static_cast<u64>(interop::IndirectViewMainDoubleSided) *
                        IndirectSliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand);
                    PassCommand.DrawIndexedIndirectCount(
                        IndirectBuffers[RingSlot],
                        DoubleOffset,
                        DrawCountBuffers[RingSlot],
                        interop::IndirectViewMainDoubleSided * sizeof(u32),
                        PbrInstanceCount
                    );
                    ++LastStats.DrawCalls;
                    LastStats.IndirectDrawMaxCount += PbrInstanceCount;
                }

                // Instances the late occlusion phase found newly visible.
                const auto DrawLate = [&](rhi::GraphicsPipelineHandle Pipeline, u32 ViewSlot) {
                    PassCommand.BindGraphicsPipeline(Pipeline);
                    PassCommand.PushConstants(Pipeline, &PbrPush, sizeof(PbrPush), 0);
                    PassCommand.DrawIndexedIndirectCount(
                        IndirectBuffers[RingSlot],
                        static_cast<u64>(ViewSlot) * IndirectSliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand),
                        DrawCountBuffers[RingSlot],
                        ViewSlot * sizeof(u32),
                        PbrInstanceCount
                    );
                    ++LastStats.DrawCalls;
                    LastStats.IndirectDrawMaxCount += PbrInstanceCount;
                };
                if (RunOcclusionCulling) {
                    DrawLate(Pipelines.PbrSingleSidedPipeline, interop::IndirectViewMainLateSingleSided);
                    if (HasDoubleSidedInstances) {
                        DrawLate(Pipelines.PbrDoubleSidedPipeline, interop::IndirectViewMainLateDoubleSided);
                    }
                }
                if (DrawWireframe) {
                    DrawWireframeOverlay(
                        PassCommand,
                        PbrPush,
                        RingSlot,
                        PbrInstanceCount,
                        IndirectSliceCapacity,
                        RunOcclusionCulling
                    );
                }
            }

            // Skybox background at depth == 1.0 (unflipped fullscreen triangle)
            PassCommand.SetViewportAndScissor(ViewW, ViewH, false);
            PassCommand.BindGraphicsPipeline(Pipelines.SkyboxPipeline);
            SkyboxPushConstants SkyPush{};
            SkyPush.GlobalsBufferBindless = GlobalsBindless[RingSlot];
            PassCommand.PushConstants(Pipelines.SkyboxPipeline, &SkyPush, sizeof(SkyPush), 0);
            PassCommand.Draw(3, 1, 0, 0);
            ++LastStats.DrawCalls;
        }
    );
}

void Renderer::ImplState::AddOutlineAndSeeThroughPasses(FrameState& F) {
    u32& PbrInstanceCount = F.PbrInstanceCount;
    std::vector<TransparentDrawItem>& SeeThroughDraws = F.SeeThroughDraws;
    u32& OutlineInstanceCount = F.OutlineInstanceCount;
    bool& RunSeeThrough = F.RunSeeThrough;
    RenderToonSettings& ToonConfig = F.ToonConfig;
    u32& RingSlot = F.RingSlot;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    RenderGraphTextureHandle& RenderGraphViewportDepth = F.RenderGraphViewportDepth;
    RenderGraphTextureHandle& RenderGraphHdrColor = F.RenderGraphHdrColor;
    RenderGraphTextureHandle& RenderGraphVelocity = F.RenderGraphVelocity;
    RenderGraphTextureHandle& RenderGraphShadowArray = F.RenderGraphShadowArray;
    RenderGraphTextureHandle& RenderGraphLocalShadowAtlas = F.RenderGraphLocalShadowAtlas;
    RenderGraphTextureHandle& RenderGraphPrepassDepth = F.RenderGraphPrepassDepth;
    RenderGraphBufferHandle& RenderGraphIndirect = F.RenderGraphIndirect;
    RenderGraphBufferHandle& RenderGraphCounts = F.RenderGraphCounts;
    u32& IndirectSliceCapacity = F.IndirectSliceCapacity;

    // Pass 7a (Optional): CharacterOutlinePass (inverted hull over the opaque Toon surfaces)
    if (OutlineInstanceCount > 0u) {
        LastStats.OutlineInstances = OutlineInstanceCount;
        Graph.AddPass(
            "CharacterOutlinePass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteColor(RenderGraphHdrColor, false);
                Builder.WriteColor(RenderGraphVelocity, false);
                Builder.WriteDepth(RenderGraphViewportDepth, false);
                DeclarePbrGeometryReads(F, Builder);
                Builder.ReadBuffer(RenderGraphIndirect, rhi::ResourceState::IndirectArgument);
                Builder.ReadBuffer(RenderGraphCounts, rhi::ResourceState::IndirectArgument);
            },
            [this, RingSlot, ViewW, ViewH, PbrInstanceCount, IndirectSliceCapacity](rhi::CommandList& PassCommand) {
                if (PbrInstanceCount == 0u) {
                    return;
                }
                PassCommand.SetViewportAndScissor(ViewW, ViewH, true);
                PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer());
                PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer());

                PbrPushConstants Push{};
                Push.GlobalsBufferBindless = GlobalsBindless[RingSlot];
                Push.InstanceBufferBindless = InstanceBindless[RingSlot];
                Push.PassFlags = interop::PassFlagNoSceneDepth;
                PassCommand.BindGraphicsPipeline(Pipelines.CharacterOutlinePipeline);
                PassCommand.PushConstants(Pipelines.CharacterOutlinePipeline, &Push, sizeof(Push), 0);
                PassCommand.DrawIndexedIndirectCount(
                    IndirectBuffers[RingSlot],
                    static_cast<u64>(interop::IndirectViewOutline) * IndirectSliceCapacity *
                        sizeof(rhi::DrawIndexedIndirectCommand),
                    DrawCountBuffers[RingSlot],
                    interop::IndirectViewOutline * sizeof(u32),
                    PbrInstanceCount
                );
                ++LastStats.DrawCalls;
                LastStats.IndirectDrawMaxCount += PbrInstanceCount;
            }
        );
    }

    // Pass 7c (Optional): Toon eye / eyebrow see-through over bangs. The prepass target is bound
    // as the (read-only in practice) depth/stencil attachment: depth test off, stencil ==
    // StencilRefHair, so only pixels whose front-most opaque surface is hair receive the blend.
    if (RunSeeThrough) {
        LastStats.SeeThroughDraws = static_cast<u32>(SeeThroughDraws.size());
        const f32 SeeThroughOpacity = std::clamp(ToonConfig.Shading.SeeThroughOpacity, 0.0f, 1.0f);
        Graph.AddPass(
            "ToonSeeThroughPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteColor(RenderGraphHdrColor, false);
                Builder.WriteDepth(RenderGraphPrepassDepth, false);
                Builder.ReadTexture(RenderGraphShadowArray, rhi::ResourceState::ShaderRead);
                if (RenderGraphLocalShadowAtlas.IsValid()) {
                    Builder.ReadTexture(RenderGraphLocalShadowAtlas, rhi::ResourceState::ShaderRead);
                }
                DeclarePbrGeometryReads(F, Builder);
            },
            [this, RingSlot, ViewW, ViewH, SeeThroughDraws, SeeThroughOpacity](rhi::CommandList& PassCommand) {
                PassCommand.SetViewportAndScissor(ViewW, ViewH, true);
                PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer());
                PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer());

                PbrPushConstants Push{};
                Push.GlobalsBufferBindless = GlobalsBindless[RingSlot];
                Push.InstanceBufferBindless = InstanceBindless[RingSlot];
                Push.UseExplicitInstance = 1u;
                Push.PassFlags =
                    interop::PassFlagSeeThrough | interop::PassFlagNoSceneDepth | interop::PassFlagNoScreenOcclusion;
                Push.PassAlphaScale = SeeThroughOpacity;

                bool BoundDoubleSided = false;
                bool HasBoundPipeline = false;
                for (const TransparentDrawItem& Item : SeeThroughDraws) {
                    const rhi::GraphicsPipelineHandle DesiredPipe = Item.DoubleSided
                        ? Pipelines.SeeThroughDoubleSidedPipeline
                        : Pipelines.SeeThroughSingleSidedPipeline;
                    if (!HasBoundPipeline || BoundDoubleSided != Item.DoubleSided) {
                        PassCommand.BindGraphicsPipeline(DesiredPipe);
                        HasBoundPipeline = true;
                        BoundDoubleSided = Item.DoubleSided;
                    }
                    Push.ExplicitInstanceIndex = Item.InstanceIndex;
                    PassCommand.PushConstants(DesiredPipe, &Push, sizeof(Push), 0);
                    PassCommand.DrawIndexed(Item.IndexCount, 1, Item.FirstIndex, Item.BaseVertex, 0);
                    ++LastStats.DrawCalls;
                }
            }
        );
    }
}

void Renderer::ImplState::AddVolumetricFogPasses(FrameState& F) {
    u32& RingSlot = F.RingSlot;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    RenderGraphTextureHandle& RenderGraphViewportDepth = F.RenderGraphViewportDepth;
    RenderGraphBufferHandle& RenderGraphGlobals = F.RenderGraphGlobals;
    RenderGraphTextureHandle& RenderGraphHdrColor = F.RenderGraphHdrColor;
    RenderGraphTextureHandle& RenderGraphShadowArray = F.RenderGraphShadowArray;
    RenderGraphTextureHandle& RenderGraphLocalShadowAtlas = F.RenderGraphLocalShadowAtlas;

    // Pass 7d (Optional): volumetric fog. Froxel in-scatter -> front-to-back integration -> blended over the
    // HDR color with ray-marched spot beams. Runs before TAA so the temporal resolve also smooths the march noise.
    const u32 FogDepthBindless = ViewportCompositionMode ? ViewportDepthBindless : SceneDepthBindless;
    if (FogActive && FogDepthBindless != rhi::Device::InvalidBindlessIndex) {
        const u32 CurrentIndex = FogCurrentIndex;
        const u32 PreviousIndex = 1u - CurrentIndex;
        const RenderGraphBufferHandle RenderGraphFogCurrent =
            Graph.ImportBuffer("FogScatterCurrent", FogScatter[CurrentIndex], FogScatterStates[CurrentIndex]);
        const RenderGraphBufferHandle RenderGraphFogPrevious =
            Graph.ImportBuffer("FogScatterPrevious", FogScatter[PreviousIndex], FogScatterStates[PreviousIndex]);
        const RenderGraphBufferHandle RenderGraphFogIntegrated =
            Graph.ImportBuffer("FogIntegrated", this->FogIntegrated, FogIntegratedState);
        const RenderGraphBufferHandle RenderGraphFogParams =
            Graph.ImportBuffer("FogParams", FogParamsRing.Buffers[RingSlot], rhi::ResourceState::ShaderRead);
        const GpuFogParams& FogParams = CpuFogParams;
        VolumetricPushConstants FogPush{};
        FogPush.GlobalsBufferBindless = GlobalsBindless[RingSlot];
        FogPush.FogParamsBindless = FogParamsRing.Bindless[RingSlot];
        FogPush.ScatterCurrentBindless = FogScatterBindless[CurrentIndex];
        FogPush.ScatterPreviousBindless = FogScatterBindless[PreviousIndex];
        FogPush.IntegratedBindless = FogIntegratedBindless;
        FogPush.DepthTextureBindless = FogDepthBindless;
        const bool StableFroxels = (FogParams.Flags & FogFlagStableFroxels) != 0u;
        FogPush.RawBindless = StableFroxels ? FogRawBindless : rhi::Device::InvalidBindlessIndex;
        const RenderGraphBufferHandle RenderGraphFogRaw =
            StableFroxels ? Graph.ImportBuffer("FogRaw", this->FogRaw, FogRawState) : RenderGraphBufferHandle{};
        const u32 GridX = FogParams.GridX;
        const u32 GridY = FogParams.GridY;
        const u32 GridZ = FogParams.GridZ;

        Graph.AddPass(
            "FogInjectPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadBuffer(RenderGraphGlobals, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphFogParams, rhi::ResourceState::ShaderRead);
                Builder.ReadTexture(RenderGraphShadowArray, rhi::ResourceState::ShaderRead);
                if (RenderGraphLocalShadowAtlas.IsValid()) {
                    Builder.ReadTexture(RenderGraphLocalShadowAtlas, rhi::ResourceState::ShaderRead);
                }
                if (StableFroxels) {
                    Builder.WriteBuffer(RenderGraphFogRaw, rhi::ResourceState::StorageReadWrite);
                } else {
                    Builder.ReadBuffer(RenderGraphFogPrevious, rhi::ResourceState::ShaderRead);
                    Builder.WriteBuffer(RenderGraphFogCurrent, rhi::ResourceState::StorageReadWrite);
                }
            },
            [this, FogPush, GridX, GridY, GridZ](rhi::CommandList& PassCommand) {
                PassCommand.BindComputePipeline(Pipelines.FogInjectPipeline);
                PassCommand.PushComputeConstants(Pipelines.FogInjectPipeline, &FogPush, sizeof(FogPush), 0);
                PassCommand.Dispatch((GridX + 7u) / 8u, (GridY + 7u) / 8u, GridZ);
            }
        );
        // StableFroxels: blend the reprojected history, clamped to the raw neighborhood, into the current froxels.
        if (StableFroxels) {
            Graph.AddPass(
                "FogTemporalPass",
                [&](RenderGraph::PassBuilder& Builder) {
                    Builder.ReadBuffer(RenderGraphGlobals, rhi::ResourceState::ShaderRead);
                    Builder.ReadBuffer(RenderGraphFogParams, rhi::ResourceState::ShaderRead);
                    Builder.ReadBuffer(RenderGraphFogRaw, rhi::ResourceState::ShaderRead);
                    Builder.ReadBuffer(RenderGraphFogPrevious, rhi::ResourceState::ShaderRead);
                    Builder.WriteBuffer(RenderGraphFogCurrent, rhi::ResourceState::StorageReadWrite);
                },
                [this, FogPush, GridX, GridY, GridZ](rhi::CommandList& PassCommand) {
                    PassCommand.BindComputePipeline(Pipelines.FogTemporalPipeline);
                    PassCommand.PushComputeConstants(Pipelines.FogTemporalPipeline, &FogPush, sizeof(FogPush), 0);
                    PassCommand.Dispatch((GridX + 7u) / 8u, (GridY + 7u) / 8u, GridZ);
                }
            );
            FogRawState = rhi::ResourceState::ShaderRead;
        }
        Graph.AddPass(
            "FogIntegratePass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadBuffer(RenderGraphFogParams, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphFogCurrent, rhi::ResourceState::ShaderRead);
                Builder.WriteBuffer(RenderGraphFogIntegrated, rhi::ResourceState::StorageReadWrite);
            },
            [this, FogPush, GridX, GridY](rhi::CommandList& PassCommand) {
                PassCommand.BindComputePipeline(Pipelines.FogIntegratePipeline);
                PassCommand.PushComputeConstants(Pipelines.FogIntegratePipeline, &FogPush, sizeof(FogPush), 0);
                PassCommand.Dispatch((GridX + 7u) / 8u, (GridY + 7u) / 8u, 1u);
            }
        );
        Graph.AddPass(
            "FogApplyPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteColor(RenderGraphHdrColor, false);
                Builder.ReadTexture(RenderGraphViewportDepth, rhi::ResourceState::ShaderRead);
                Builder.ReadTexture(RenderGraphShadowArray, rhi::ResourceState::ShaderRead);
                if (RenderGraphLocalShadowAtlas.IsValid()) {
                    Builder.ReadTexture(RenderGraphLocalShadowAtlas, rhi::ResourceState::ShaderRead);
                }
                Builder.ReadBuffer(RenderGraphGlobals, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphFogParams, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RenderGraphFogIntegrated, rhi::ResourceState::ShaderRead);
            },
            [this, FogPush, ViewW, ViewH](rhi::CommandList& PassCommand) {
                PassCommand.SetViewportAndScissor(ViewW, ViewH, false);
                PassCommand.BindGraphicsPipeline(Pipelines.FogApplyPipeline);
                PassCommand.PushConstants(Pipelines.FogApplyPipeline, &FogPush, sizeof(FogPush), 0);
                PassCommand.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );
        FogScatterStates[CurrentIndex] = rhi::ResourceState::ShaderRead;
        FogScatterStates[PreviousIndex] = rhi::ResourceState::ShaderRead;
        FogIntegratedState = rhi::ResourceState::ShaderRead;
        FogHistoryValid = true;
        LastStats.VolumetricFroxels = GridX * GridY * GridZ;
        LastStats.VolumetricBeams = FogParams.BeamCount;
    } else {
        FogHistoryValid = false;
    }
}

namespace {

// GPU particle slots: the first layout makes at least this many, and no frame may need more (8 MiB of 48-byte
// states).
constexpr u32 ParticleMinSlotCapacity = 16384u;
constexpr u32 ParticleMaxSlotCapacity = 1u << 22u;
// Pairs sorted by one workgroup of ParticleSimulate.slang (SortLocalMain / SortMergeMain).
constexpr u32 ParticleSortBlock = 1024u;
constexpr u32 ParticleSimulateGroupSize = 64u;
constexpr u32 ParticleSortStepGroupSize = 256u;

// TextureBindless: the emitter's texture, ParticleNoTexture for a round dot.
[[nodiscard]] GpuParticleEmitter MakeGpuParticleEmitter(
    const RenderParticleEmitter& Emitter,
    const core::WorldPosition64& Anchor,
    const core::WorldPosition64& CameraOrigin,
    u32 TextureBindless
) {
    const f32 AxisLengthSquared = glm::dot(Emitter.Axis, Emitter.Axis);
    const core::Vec3 Axis =
        (AxisLengthSquared > 1e-8f) ? Emitter.Axis / std::sqrt(AxisLengthSquared) : core::Vec3{0.0f, 0.0f, 1.0f};
    GpuParticleEmitter Gpu{};
    Gpu.AnchorAndDrag = core::Vec4{Anchor.ToCameraRelative(CameraOrigin), std::max(Emitter.DragPerSec, 0.0f)};
    Gpu.SpawnOffsetAndRadius =
        core::Vec4{Emitter.Origin.ToCameraRelative(Anchor), std::max(Emitter.SpawnSphereRadiusM, 0.0f)};
    Gpu.AxisAndConeAngle = core::Vec4{Axis, Emitter.ConeHalfAngleRadians};
    Gpu.SpeedAndLifetime =
        core::Vec4{Emitter.SpeedMps.x, Emitter.SpeedMps.y, Emitter.LifetimeSec.x, Emitter.LifetimeSec.y};
    Gpu.SizeAndEmissive = core::Vec4{
        Emitter.SizeM.x,
        Emitter.SizeM.y,
        std::max(Emitter.EmissiveScale, 0.0f),
        std::max(Emitter.VelocityStretchSec, 0.0f),
    };
    Gpu.ColorMin = Emitter.ColorMin;
    Gpu.ColorMax = Emitter.ColorMax;
    Gpu.Acceleration = core::Vec4{Emitter.AccelerationMps2, 0.0f};
    const u32 SizeKeyCount = std::min<u32>(Emitter.SizeKeyCount, RenderParticleCurveMaxKeys);
    const u32 ColorKeyCount = std::min<u32>(Emitter.ColorKeyCount, RenderParticleCurveMaxKeys);
    Gpu.Keys = {
        Emitter.SpawnSeed,
        SizeKeyCount,
        ColorKeyCount,
        (Emitter.Lit ? ParticleFlagLit : 0u) | (Emitter.Additive ? ParticleFlagAdditive : 0u),
    };
    for (u32 Key = 0; Key < SizeKeyCount; ++Key) {
        const u32 Lane = (Key % 2u) * 2u;
        Gpu.SizeKeys[Key / 2u][static_cast<i32>(Lane)] = Emitter.SizeKeys[Key].x;
        Gpu.SizeKeys[Key / 2u][static_cast<i32>(Lane + 1u)] = Emitter.SizeKeys[Key].y;
    }
    for (u32 Key = 0; Key < ColorKeyCount; ++Key) {
        Gpu.ColorKeyLifeFractions[Key / 4u][static_cast<i32>(Key % 4u)] = Emitter.ColorKeyLifeFractions[Key];
        Gpu.ColorKeys[Key] = Emitter.ColorKeys[Key];
    }
    Gpu.Rotation = core::Vec4{
        Emitter.RotationRadians.x,
        Emitter.RotationRadians.y,
        Emitter.RotationSpeedRadiansPerSec.x,
        Emitter.RotationSpeedRadiansPerSec.y,
    };
    Gpu.Flipbook = core::Vec4{
        std::max(Emitter.FlipbookFramesPerSec, 0.0f),
        Emitter.FlipbookRandomStartFrame ? 1.0f : 0.0f,
        0.0f,
        0.0f
    };
    Gpu.Texture = {
        TextureBindless,
        std::clamp(Emitter.FlipbookColumns, 1u, 0xFFFFu),
        std::clamp(Emitter.FlipbookRows, 1u, 0xFFFFu),
        0u,
    };
    return Gpu;
}

}  // namespace

// Live counts of the frame that last used this ring slot (two frames back), keyed by that frame's emitters.
void Renderer::ImplState::ReadParticleLiveCounts(u32 RingSlot) {
    ParticleGpuState& State = Particles;
    std::vector<u64>& Keys = State.StatsKeys[RingSlot];
    if (Keys.empty() || !State.Stats.Buffers[RingSlot].IsValid() ||
        (Keys.size() + 1u) * sizeof(u32) > State.Stats.CapacityBytes) {
        return;
    }
    const void* Mapped = RhiDevice.MapBuffer(State.Stats.Buffers[RingSlot]);
    if (Mapped == nullptr) {
        return;
    }
    std::vector<u32> Words(Keys.size() + 1u);
    std::memcpy(Words.data(), Mapped, Words.size() * sizeof(u32));
    RhiDevice.UnmapBuffer(State.Stats.Buffers[RingSlot]);
    State.LiveCounts.clear();
    for (usize Index = 0; Index < Keys.size(); ++Index) {
        State.LiveCounts.push_back(RenderParticleLiveCount{.Key = Keys[Index], .Live = Words[Index + 1u]});
    }
    Keys.clear();
}

// Creates or grows the particle state and sprite buffers (old particles are lost) and the sort pair buffer.
bool Renderer::ImplState::EnsureParticleBuffers(u32 SlotCapacity, u32 SortCount) {
    ParticleGpuState& State = Particles;
    if (SlotCapacity > 0u && (SlotCapacity != State.Slots.GetCapacity() || !State.StateBuffer.IsValid())) {
        const usize StateBytes = static_cast<usize>(SlotCapacity) * sizeof(GpuParticleState);
        const usize SpriteBytes = static_cast<usize>(SlotCapacity) * sizeof(GpuParticle);
        if (!EnsureGpuStorageBuffer(State.StateBuffer, State.StateBindless, StateBytes, "ParticleState") ||
            !EnsureGpuStorageBuffer(State.DrawBuffer, State.DrawBindless, SpriteBytes, "ParticleSprites")) {
            State.Slots.Reset(0u);
            return false;
        }
        State.StateBufferState = rhi::ResourceState::Undefined;
        State.DrawBufferState = rhi::ResourceState::Undefined;
        State.Slots.Reset(SlotCapacity);
    }
    if (SortCount > State.SortCapacity || !State.SortKeyBuffer.IsValid()) {
        const u32 Capacity = std::max(SortCount, ParticleSortBlock);
        const usize Bytes = static_cast<usize>(Capacity) * 2u * sizeof(u32);
        if (!EnsureGpuStorageBuffer(State.SortKeyBuffer, State.SortKeyBindless, Bytes, "ParticleSortPairs")) {
            State.SortCapacity = 0;
            return false;
        }
        State.SortKeyBufferState = rhi::ResourceState::Undefined;
        State.SortCapacity = Capacity;
    }
    return true;
}

// Keeps the slot range of every emitter whose key and MaxParticles are unchanged, frees the ranges of emitters that
// are gone and gives new emitters cleared ranges. When the free slots do not fit them, every emitter is laid out
// again in bigger buffers (the particles alive then are lost). False = this frame needs more than
// ParticleMaxSlotCapacity slots or a buffer could not be made: particles are skipped.
bool Renderer::ImplState::LayOutParticleSlots() {
    ParticleGpuState& State = Particles;
    const std::vector<RenderParticleEmitter>& Emitters = ActiveScene.ParticleEmitters;
    u64 Required = 0;
    for (const RenderParticleEmitter& Emitter : Emitters) {
        Required += std::max(Emitter.MaxParticles, 1u);
    }
    if (Required > ParticleMaxSlotCapacity) {
        PLANA_LOG_WARN("Renderer", "Particles need {} slots (most {}): none drawn", Required, ParticleMaxSlotCapacity);
        return false;
    }
    for (auto& [Key, Range] : State.Ranges) {
        Range.Seen = false;
    }
    for (const RenderParticleEmitter& Emitter : Emitters) {
        const auto Found = State.Ranges.find(Emitter.Key);
        if (Found != State.Ranges.end() && Found->second.Capacity == std::max(Emitter.MaxParticles, 1u)) {
            Found->second.Seen = true;
        }
    }
    for (auto Range = State.Ranges.begin(); Range != State.Ranges.end();) {
        if (Range->second.Seen) {
            ++Range;
            continue;
        }
        State.Slots.Free(Range->second.Offset, Range->second.Capacity);
        Range = State.Ranges.erase(Range);
    }
    const auto AddRanges = [&State, &Emitters]() {
        for (const RenderParticleEmitter& Emitter : Emitters) {
            if (State.Ranges.contains(Emitter.Key)) {
                continue;
            }
            const u32 Capacity = std::max(Emitter.MaxParticles, 1u);
            const std::optional<u32> Offset = State.Slots.Allocate(Capacity);
            if (!Offset.has_value()) {
                return false;
            }
            State.Ranges.emplace(
                Emitter.Key,
                ParticleSlotRange{.Offset = *Offset, .Capacity = Capacity, .Anchor = Emitter.Origin, .Seen = true}
            );
            State.PendingClears.push_back({*Offset, Capacity});
        }
        return true;
    };
    if (AddRanges()) {
        return true;
    }
    const u32 NewCapacity = std::max(
        {State.Slots.GetCapacity(),
         ParticleMinSlotCapacity,
         std::min(std::bit_ceil(static_cast<u32>(Required) * 2u), ParticleMaxSlotCapacity)}
    );
    State.Ranges.clear();
    State.PendingClears.clear();
    if (!EnsureParticleBuffers(NewCapacity, 0u)) {
        return false;
    }
    State.Slots.Reset(NewCapacity);
    return AddRanges();
}

u32 Renderer::ImplState::ResolveParticleTexture(const RenderParticleEmitter& Emitter) {
    if (Emitter.TexturePath.empty() || Assets == nullptr) {
        return ParticleNoTexture;
    }
    const u32 Bindless = AssetCache.ResolveTexture(*Assets, Emitter.TexturePath, true);
    return Bindless == rhi::Device::InvalidBindlessIndex ? ParticleNoTexture : Bindless;
}

// This frame's GPU emitter records and their stats keys; spawns only when the frame is simulated.
void Renderer::ImplState::BuildParticleEmitters(const CameraData& Camera, bool Simulate, u32 RingSlot) {
    ParticleGpuState& State = Particles;
    State.CpuEmitters.clear();
    std::vector<u64>& Keys = State.StatsKeys[RingSlot];
    Keys.clear();
    State.FrameMaxSpawn = 0;
    State.FrameMaxCapacity = 0;
    State.FrameSlotCount = 0;
    std::ranges::fill(State.RunSlotCounts, 0u);
    for (usize Index = 0; Index < ActiveScene.ParticleEmitters.size(); ++Index) {
        const RenderParticleEmitter& Emitter = ActiveScene.ParticleEmitters[Index];
        ParticleSlotRange& Range = State.Ranges.at(Emitter.Key);
        GpuParticleEmitter Gpu =
            MakeGpuParticleEmitter(Emitter, Range.Anchor, Camera.WorldOrigin, ResolveParticleTexture(Emitter));
        const u32 Run = State.EmitterRuns[Index];
        Gpu.Texture[3] = Run;
        State.RunSlotCounts[Run] += Range.Capacity;
        const u32 Spawn = Simulate ? std::min(Emitter.SpawnCount, Range.Capacity) : 0u;
        Gpu.Slots = {Range.Offset, Range.Capacity, Range.SpawnCursor, Spawn};
        Range.SpawnCursor = (Range.SpawnCursor + Spawn) % Range.Capacity;
        State.CpuEmitters.push_back(Gpu);
        Keys.push_back(Emitter.Key);
        State.FrameMaxSpawn = std::max(State.FrameMaxSpawn, Spawn);
        State.FrameMaxCapacity = std::max(State.FrameMaxCapacity, Range.Capacity);
        State.FrameSlotCount += Range.Capacity;
    }
}

// Reads back the live counts, lays out the slots, builds and uploads this frame's emitters and clears the stats.
// FrameEmitterCount stays 0 (no particle passes) when there is nothing to simulate.
bool Renderer::ImplState::PrepareParticles(const CameraData& Camera, u32 RingSlot) {
    ParticleGpuState& State = Particles;
    ReadParticleLiveCounts(RingSlot);
    State.FrameEmitterCount = 0;
    const bool Simulate = ActiveScene.ParticleFrameSerial != State.LastSimulatedSerial;
    State.LastSimulatedSerial = ActiveScene.ParticleFrameSerial;
    State.FrameDeltaSec = Simulate ? std::max(ActiveScene.ParticleDeltaSec, 0.0f) : 0.0f;
    if (ActiveScene.ParticleEmitters.empty()) {
        State.Ranges.clear();
        State.Slots.Reset(State.Slots.GetCapacity());
        State.PendingClears.clear();
        State.LiveCounts.clear();
        return true;
    }
    if (!LayOutParticleSlots()) {
        State.StatsKeys[RingSlot].clear();
        return true;
    }
    BuildParticleEmitters(Camera, Simulate, RingSlot);
    State.FrameSortCount = std::max(ParticleSortBlock, std::bit_ceil(State.FrameSlotCount));
    if (!EnsureParticleBuffers(0u, State.FrameSortCount)) {
        return false;
    }
    const usize EmitterBytes = State.CpuEmitters.size() * sizeof(GpuParticleEmitter);
    // Live counts of the emitters, then the sprite count and first sorted pair of each draw run.
    const usize StatsWords = 1u + State.CpuEmitters.size() + 2u * State.RunSlotCounts.size();
    const usize StatsBytes = StatsWords * sizeof(u32);
    const usize StatsCapacityBefore = State.Stats.CapacityBytes;
    if (!State.Emitters.Ensure(RhiDevice, EmitterBytes, "ParticleEmitters") ||
        !State.Stats.Ensure(RhiDevice, StatsBytes, "ParticleStats")) {
        return false;
    }
    if (State.Stats.CapacityBytes != StatsCapacityBefore) {
        // New stats buffers hold nothing the other ring slots wrote.
        for (u32 Slot = 0; Slot < FrameRingSlots; ++Slot) {
            if (Slot != RingSlot) {
                State.StatsKeys[Slot].clear();
            }
        }
    }
    State.Emitters.Upload(RhiDevice, RingSlot, State.CpuEmitters.data(), EmitterBytes);
    const std::vector<u32> Zeros(StatsWords, 0u);
    State.Stats.Upload(RhiDevice, RingSlot, Zeros.data(), StatsBytes);
    State.FrameEmitterCount = static_cast<u32>(State.CpuEmitters.size());
    return true;
}

// Clears new slot ranges and the sort pairs, then spawns, updates (appending sprites) and sorts every particle.
void Renderer::ImplState::AddParticleSimulatePass(FrameState& F) {
    ParticleGpuState& State = Particles;
    const u32 RingSlot = F.RingSlot;
    const RenderGraphBufferHandle RenderGraphState =
        Graph.ImportBuffer("ParticleState", State.StateBuffer, State.StateBufferState);
    F.RenderGraphParticleSprites = Graph.ImportBuffer("ParticleSprites", State.DrawBuffer, State.DrawBufferState);
    F.RenderGraphParticleSortPairs =
        Graph.ImportBuffer("ParticleSortPairs", State.SortKeyBuffer, State.SortKeyBufferState);
    F.RenderGraphParticleStats =
        Graph.ImportBuffer("ParticleStats", State.Stats.Buffers[RingSlot], rhi::ResourceState::ShaderRead);
    const RenderGraphBufferHandle RenderGraphEmitters =
        Graph.ImportBuffer("ParticleEmitters", State.Emitters.Buffers[RingSlot], rhi::ResourceState::ShaderRead);

    const std::vector<std::array<u32, 2>> Clears = std::exchange(State.PendingClears, {});
    const u64 SortBytes = static_cast<u64>(State.FrameSortCount) * 2u * sizeof(u32);
    Graph.AddPass(
        "ParticleResetPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteBuffer(F.RenderGraphParticleSortPairs, rhi::ResourceState::TransferDestination);
            if (!Clears.empty()) {
                Builder.WriteBuffer(RenderGraphState, rhi::ResourceState::TransferDestination);
            }
        },
        [Clears, SortBytes, StateBuffer = State.StateBuffer, SortBuffer = State.SortKeyBuffer](
            rhi::CommandList& PassCommand
        ) {
            PassCommand.FillBufferU32(SortBuffer, 0, SortBytes, 0xFFFFFFFFu);
            for (const std::array<u32, 2>& Clear : Clears) {
                PassCommand.FillBufferU32(
                    StateBuffer,
                    static_cast<u64>(Clear[0]) * sizeof(GpuParticleState),
                    static_cast<u64>(Clear[1]) * sizeof(GpuParticleState),
                    0u
                );
            }
        }
    );

    ParticleSimulatePushConstants Push{};
    Push.EmitterBufferBindless = State.Emitters.Bindless[RingSlot];
    Push.StateBufferBindless = State.StateBindless;
    Push.DrawBufferBindless = State.DrawBindless;
    Push.SortKeyBufferBindless = State.SortKeyBindless;
    Push.StatsBufferBindless = State.Stats.Bindless[RingSlot];
    Push.EmitterCount = State.FrameEmitterCount;
    Push.SortCount = State.FrameSortCount;
    Push.DeltaSec = State.FrameDeltaSec;
    Push.GlobalsBufferBindless = GlobalsBindless[RingSlot];
    Push.RunCount = static_cast<u32>(State.RunSlotCounts.size());
    const u32 SpawnGroups = (State.FrameMaxSpawn + ParticleSimulateGroupSize - 1u) / ParticleSimulateGroupSize;
    const u32 UpdateGroups = (State.FrameMaxCapacity + ParticleSimulateGroupSize - 1u) / ParticleSimulateGroupSize;
    Graph.AddPass(
        "ParticleSimulatePass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadBuffer(RenderGraphEmitters, rhi::ResourceState::ShaderRead);
            // Lit particles read the sun cascades and the local light shadow atlas.
            Builder.ReadBuffer(F.RenderGraphGlobals, rhi::ResourceState::ShaderRead);
            Builder.ReadTexture(F.RenderGraphShadowArray, rhi::ResourceState::ShaderRead);
            if (F.RenderGraphLocalShadowAtlas.IsValid()) {
                Builder.ReadTexture(F.RenderGraphLocalShadowAtlas, rhi::ResourceState::ShaderRead);
            }
            Builder.WriteBuffer(RenderGraphState, rhi::ResourceState::StorageReadWrite);
            Builder.WriteBuffer(F.RenderGraphParticleSprites, rhi::ResourceState::StorageReadWrite);
            Builder.WriteBuffer(F.RenderGraphParticleSortPairs, rhi::ResourceState::StorageReadWrite);
            Builder.WriteBuffer(F.RenderGraphParticleStats, rhi::ResourceState::StorageReadWrite);
        },
        [this,
         Push,
         SpawnGroups,
         UpdateGroups,
         StateBuffer = State.StateBuffer,
         SortBuffer = State.SortKeyBuffer,
         StatsBuffer = State.Stats.Buffers[RingSlot]](rhi::CommandList& PassCommand) {
            constexpr rhi::ResourceState ReadWrite = rhi::ResourceState::StorageReadWrite;
            if (SpawnGroups > 0u) {
                PassCommand.BindComputePipeline(Pipelines.ParticleSpawnPipeline);
                PassCommand.PushComputeConstants(Pipelines.ParticleSpawnPipeline, &Push, sizeof(Push), 0);
                PassCommand.Dispatch(SpawnGroups, Push.EmitterCount, 1);
                PassCommand.BufferTransition(StateBuffer, ReadWrite, ReadWrite);
            }
            PassCommand.BindComputePipeline(Pipelines.ParticleUpdatePipeline);
            PassCommand.PushComputeConstants(Pipelines.ParticleUpdatePipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch(UpdateGroups, Push.EmitterCount, 1);
            PassCommand.BufferTransition(StatsBuffer, ReadWrite, ReadWrite);
            PassCommand.BindComputePipeline(Pipelines.ParticleRunRangesPipeline);
            PassCommand.PushComputeConstants(Pipelines.ParticleRunRangesPipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch(1, 1, 1);

            // Bitonic sort: whole blocks of 1024 pairs first, then for each bigger block size the global steps
            // (compare distance >= 1024) and the rest inside the blocks.
            const u32 Blocks = Push.SortCount / ParticleSortBlock;
            PassCommand.BufferTransition(SortBuffer, ReadWrite, ReadWrite);
            PassCommand.BindComputePipeline(Pipelines.ParticleSortLocalPipeline);
            PassCommand.PushComputeConstants(Pipelines.ParticleSortLocalPipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch(Blocks, 1, 1);
            ParticleSimulatePushConstants StepPush = Push;
            for (u32 BlockSize = ParticleSortBlock * 2u; BlockSize <= Push.SortCount; BlockSize <<= 1u) {
                StepPush.SortBlockSize = BlockSize;
                for (u32 Distance = BlockSize / 2u; Distance >= ParticleSortBlock; Distance >>= 1u) {
                    StepPush.SortCompareDistance = Distance;
                    PassCommand.BufferTransition(SortBuffer, ReadWrite, ReadWrite);
                    PassCommand.BindComputePipeline(Pipelines.ParticleSortStepPipeline);
                    PassCommand
                        .PushComputeConstants(Pipelines.ParticleSortStepPipeline, &StepPush, sizeof(StepPush), 0);
                    PassCommand.Dispatch(
                        (Push.SortCount / 2u + ParticleSortStepGroupSize - 1u) / ParticleSortStepGroupSize,
                        1,
                        1
                    );
                }
                PassCommand.BufferTransition(SortBuffer, ReadWrite, ReadWrite);
                PassCommand.BindComputePipeline(Pipelines.ParticleSortMergePipeline);
                PassCommand.PushComputeConstants(Pipelines.ParticleSortMergePipeline, &StepPush, sizeof(StepPush), 0);
                PassCommand.Dispatch(Blocks, 1, 1);
            }
        }
    );
    State.StateBufferState = rhi::ResourceState::StorageReadWrite;
    State.DrawBufferState = rhi::ResourceState::StorageReadWrite;
    State.SortKeyBufferState = rhi::ResourceState::StorageReadWrite;
}

void Renderer::ImplState::OrderTransparentRuns(FrameState& F) {
    const std::vector<RenderParticleEmitter>& Emitters = ActiveScene.ParticleEmitters;
    std::vector<TransparentOrderItem> Items;
    Items.reserve(F.TransparentDraws.size() + Emitters.size());
    for (usize Index = 0; Index < F.TransparentDraws.size(); ++Index) {
        const TransparentDrawItem& Draw = F.TransparentDraws[Index];
        Items.push_back(
            TransparentOrderItem{
                .SortPriority = 0,
                .CameraDistanceSquared = Draw.CameraDepthSquared,
                .TieKey = Draw.TieKey,
                .ParticleEmitter = false,
                .Index = static_cast<u32>(Index),
            }
        );
    }
    for (usize Index = 0; Index < Emitters.size(); ++Index) {
        const core::Vec3 Offset = Emitters[Index].Origin.ToCameraRelative(F.Camera.WorldOrigin);
        Items.push_back(
            TransparentOrderItem{
                .SortPriority = Emitters[Index].SortPriority,
                .CameraDistanceSquared = glm::dot(Offset, Offset),
                .TieKey = Emitters[Index].Key,
                .ParticleEmitter = true,
                .Index = static_cast<u32>(Index),
            }
        );
    }
    F.TransparentRuns = render::OrderTransparentRuns(Items);
    ParticleGpuState& State = Particles;
    State.EmitterRuns.assign(Emitters.size(), 0u);
    u32 Run = 0;
    for (const TransparentRun& Step : F.TransparentRuns) {
        if (!Step.ParticleEmitters) {
            continue;
        }
        for (const u32 Emitter : Step.Indices) {
            State.EmitterRuns[Emitter] = Run;
        }
        ++Run;
    }
    State.RunSlotCounts.assign(Run, 0u);
}

void Renderer::ImplState::AddTransparentAndParticlePasses(FrameState& F) {
    LastStats.Particles = 0;
    LastStats.ParticleEmitters = 0;
    ParticleGpuState& State = Particles;
    const u32 DepthBindless = ViewportCompositionMode ? ViewportDepthBindless : SceneDepthBindless;
    const bool DrawParticles = State.FrameEmitterCount > 0u && DepthBindless != rhi::Device::InvalidBindlessIndex;
    if (State.FrameEmitterCount > 0u) {
        AddParticleSimulatePass(F);
        LastStats.Particles = State.FrameSlotCount;
        LastStats.ParticleEmitters = State.FrameEmitterCount;
    }

    // Pass 7e: the transparent surfaces and the particle sprites over the lit, fogged scene, back to front by runs.
    // Each fogs itself at its own depth (ray-marched spot beams are not in front of them).
    u32 ParticleRun = 0;
    for (const TransparentRun& Step : F.TransparentRuns) {
        if (Step.ParticleEmitters) {
            if (DrawParticles) {
                AddParticleDrawPass(F, ParticleRun, ParticleRun == 0u);
            }
            ++ParticleRun;
            continue;
        }
        std::vector<TransparentDrawItem> Draws;
        Draws.reserve(Step.Indices.size());
        for (const u32 Index : Step.Indices) {
            Draws.push_back(F.TransparentDraws[Index]);
        }
        AddTransparentSurfacePass(F, Draws);
    }
    if (DrawParticles) {
        State.DrawBufferState = rhi::ResourceState::ShaderRead;
        State.SortKeyBufferState = rhi::ResourceState::ShaderRead;
    }
}

// Sorted back-to-front AlphaMode::Blend surfaces: one color attachment (the HDR color) and the depth for testing
// only, so the velocity buffer is untouched.
void Renderer::ImplState::AddTransparentSurfacePass(FrameState& F, const std::vector<TransparentDrawItem>& Draws) {
    const u32 RingSlot = F.RingSlot;
    const u32 ViewW = F.ViewW;
    const u32 ViewH = F.ViewH;
    Graph.AddPass(
        "HdrTransparentPbrPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteColor(F.RenderGraphHdrColor, false);
            Builder.WriteDepth(F.RenderGraphViewportDepth, false);
            if (F.RenderGraphPrepassDepth.IsValid()) {
                Builder.ReadTexture(F.RenderGraphPrepassDepth, rhi::ResourceState::ShaderRead);
            }
            Builder.ReadTexture(F.RenderGraphShadowArray, rhi::ResourceState::ShaderRead);
            if (F.RenderGraphLocalShadowAtlas.IsValid()) {
                Builder.ReadTexture(F.RenderGraphLocalShadowAtlas, rhi::ResourceState::ShaderRead);
            }
            Builder.ReadBuffer(F.RenderGraphGlobals, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphInstances, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphMaterials, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphExtraVertex, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphSkinVertex, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphBones, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphMorphDeltas, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphActiveMorphs, rhi::ResourceState::ShaderRead);
        },
        [this, RingSlot, ViewW, ViewH, Draws](rhi::CommandList& PassCommand) {
            PassCommand.SetViewportAndScissor(ViewW, ViewH, true);
            PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer());
            PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer());

            bool BoundDoubleSided = false;
            bool HasBoundPipeline = false;

            PbrPushConstants PbrPush{};
            PbrPush.GlobalsBufferBindless = GlobalsBindless[RingSlot];
            PbrPush.InstanceBufferBindless = InstanceBindless[RingSlot];
            PbrPush.UseExplicitInstance = 1u;
            PbrPush.PassFlags = interop::PassFlagNoScreenOcclusion | interop::PassFlagApplyFog;

            for (const TransparentDrawItem& Item : Draws) {
                const rhi::GraphicsPipelineHandle DesiredPipe = Item.DoubleSided
                    ? Pipelines.PbrTransparentDoubleSidedPipeline
                    : Pipelines.PbrTransparentSingleSidedPipeline;
                if (!HasBoundPipeline || BoundDoubleSided != Item.DoubleSided) {
                    PassCommand.BindGraphicsPipeline(DesiredPipe);
                    HasBoundPipeline = true;
                    BoundDoubleSided = Item.DoubleSided;
                }
                PbrPush.ExplicitInstanceIndex = Item.InstanceIndex;
                PassCommand.PushConstants(DesiredPipe, &PbrPush, sizeof(PbrPush), 0);
                PassCommand.DrawIndexed(Item.IndexCount, 1, Item.FirstIndex, Item.BaseVertex, 0);
                ++LastStats.DrawCalls;
            }
        }
    );
}

// The sprites of one draw run, before TAA (so they get anti-aliased and bloom) and without velocity (they keep the
// motion vectors of the surface behind them). Their coverage goes to the reactive mask, so the TAA resolve leaves no
// trails behind fast ones; the first particle pass clears it.
void Renderer::ImplState::AddParticleDrawPass(FrameState& F, u32 Run, bool FirstParticlePass) {
    ParticleGpuState& State = Particles;
    const u32 RingSlot = F.RingSlot;
    const u32 ViewW = F.ViewW;
    const u32 ViewH = F.ViewH;

    // Billboard axes: the camera's right and up (local -X and +Y, AGENTS.md rule `axis-convention`).
    const core::Vec3 Forward = glm::normalize(F.Camera.Forward);
    const core::Vec3 Right = glm::normalize(glm::cross(Forward, F.Camera.Up));
    const core::Vec3 Up = glm::cross(Right, Forward);
    const u32 RunCount = static_cast<u32>(State.RunSlotCounts.size());
    ParticlePushConstants Push{};
    Push.GlobalsBufferBindless = GlobalsBindless[RingSlot];
    Push.DrawBufferBindless = State.DrawBindless;
    Push.DepthTextureBindless = ViewportCompositionMode ? ViewportDepthBindless : SceneDepthBindless;
    Push.SlotCount = State.RunSlotCounts[Run];
    Push.SortKeyBufferBindless = State.SortKeyBindless;
    Push.StatsBufferBindless = State.Stats.Bindless[RingSlot];
    Push.RunCountWord = 1u + State.FrameEmitterCount + Run;
    Push.RunFirstWord = 1u + State.FrameEmitterCount + RunCount + Run;
    Push.CameraRight = core::Vec4{Right, 0.0f};
    Push.CameraUp = core::Vec4{Up, 0.0f};
    Push.CameraForward = core::Vec4{Forward, 0.0f};

    if (FirstParticlePass) {
        F.RenderGraphParticleReactive =
            Graph.ImportTexture("ParticleReactive", ParticleReactiveTexture, ParticleReactiveState);
    }
    Graph.AddPass(
        "ParticlePass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteColor(F.RenderGraphHdrColor, false);
            Builder.WriteColor(F.RenderGraphParticleReactive, FirstParticlePass, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
            Builder.ReadTexture(F.RenderGraphViewportDepth, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphGlobals, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphParticleSprites, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphParticleSortPairs, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(F.RenderGraphParticleStats, rhi::ResourceState::ShaderRead);
        },
        [this, Push, ViewW, ViewH](rhi::CommandList& PassCommand) {
            PassCommand.SetViewportAndScissor(ViewW, ViewH, true);
            PassCommand.BindGraphicsPipeline(Pipelines.ParticlePipeline);
            PassCommand.PushConstants(Pipelines.ParticlePipeline, &Push, sizeof(Push), 0);
            PassCommand.Draw(Push.SlotCount * 6u, 1, 0, 0);
            ++LastStats.DrawCalls;
        }
    );
}

void Renderer::ImplState::AddTaaAndDofPasses(FrameState& F) {
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    CameraData& Camera = F.Camera;
    RenderGraphTextureHandle& RenderGraphViewportDepth = F.RenderGraphViewportDepth;
    RenderGraphTextureHandle& RenderGraphHdrColor = F.RenderGraphHdrColor;
    RenderGraphTextureHandle& RenderGraphVelocity = F.RenderGraphVelocity;
    RenderGraphTextureHandle& RenderGraphDofColor = F.RenderGraphDofColor;
    RenderGraphTextureHandle& RenderGraphResolvedHdr = F.RenderGraphResolvedHdr;
    u32& ResolvedHdrBindless = F.ResolvedHdrBindless;
    AntiAliasingMode& AaMode = F.AaMode;
    RenderPostProcessSettings& PostConfig = F.PostConfig;
    bool& RawVisualizationMode = F.RawVisualizationMode;

    // Pass 8 (Optional): Temporal Anti-Aliasing (TAA) Resolve Pass
    RenderGraphResolvedHdr = RenderGraphHdrColor;
    ResolvedHdrBindless = HdrSceneBindless;
    AaMode = ActiveScene.PostProcess.AntiAliasing;

    if (AaMode == AntiAliasingMode::Taa) {
        const u32 CurrentIndex = static_cast<u32>(RenderedFrames % 2ULL);
        const u32 PreviousIndex = 1u - CurrentIndex;
        const RenderGraphTextureHandle RenderGraphTaaCurrent =
            Graph.ImportTexture("TaaHistoryCurrent", this->TaaHistory[CurrentIndex], TaaHistoryStates[CurrentIndex]);
        const RenderGraphTextureHandle RenderGraphTaaPrevious =
            Graph.ImportTexture("TaaHistoryPrevious", this->TaaHistory[PreviousIndex], TaaHistoryStates[PreviousIndex]);
        const bool ResetHistory = !TaaHistoryValid;
        const bool HasReactive = F.RenderGraphParticleReactive.IsValid();

        Graph.AddPass(
            "TaaResolvePass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(RenderGraphHdrColor, rhi::ResourceState::ShaderRead);
                Builder.ReadTexture(RenderGraphVelocity, rhi::ResourceState::ShaderRead);
                if (F.RenderGraphParticleReactive.IsValid()) {
                    Builder.ReadTexture(F.RenderGraphParticleReactive, rhi::ResourceState::ShaderRead);
                }
                Builder.ReadTexture(RenderGraphTaaPrevious, rhi::ResourceState::ShaderRead);
                Builder.WriteColor(RenderGraphTaaCurrent, false);
            },
            [this, ViewW, ViewH, PreviousIndex, ResetHistory, HasReactive](rhi::CommandList& PassCommand) {
                PassCommand.SetViewportAndScissor(ViewW, ViewH, false);
                PassCommand.BindGraphicsPipeline(Pipelines.TaaPipeline);

                TaaPushConstants Push{};
                Push.CurrentHdrBindless = HdrSceneBindless;
                Push.PreviousHistoryBindless = TaaHistoryBindless[PreviousIndex];
                Push.VelocityBindless = VelocityBindless;
                Push.ResetHistory = ResetHistory ? 1u : 0u;
                Push.InverseResolution = core::Vec2{
                    1.0f / static_cast<f32>(std::max(1u, ViewW)),
                    1.0f / static_cast<f32>(std::max(1u, ViewH)),
                };
                Push.BlendFactor = 0.10f;
                Push.ReactiveBindless = HasReactive ? ParticleReactiveBindless : rhi::Device::InvalidBindlessIndex;
                PassCommand.PushConstants(Pipelines.TaaPipeline, &Push, sizeof(Push), 0);
                PassCommand.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );

        TaaHistoryStates[PreviousIndex] = rhi::ResourceState::ShaderRead;
        // TaaHistory[CurrentIndex] will be transitioned to ShaderRead by Histogram & ToneMap passes!
        TaaHistoryStates[CurrentIndex] = rhi::ResourceState::ShaderRead;
        TaaHistoryValid = true;
        RenderGraphResolvedHdr = RenderGraphTaaCurrent;
        ResolvedHdrBindless = TaaHistoryBindless[CurrentIndex];
    } else {
        TaaHistoryValid = false;
    }

    // Data visualization modes (normals, material, occlusion, Toon terms, ...) show raw shader values: no exposure,
    // bloom, depth of field or color grading, and a near-identity tone curve (IsRawVisualizationMode).
    PostConfig = ActiveScene.PostProcess;
    RawVisualizationMode = IsRawVisualizationMode(PostConfig.VisualizationMode);
    if (RawVisualizationMode) {
        PostConfig.DepthOfField.Enabled = false;
        PostConfig.MotionBlur.Enabled = false;
        PostConfig.Bloom.Enabled = false;
        PostConfig.ColorGrading.Enabled = false;
        PostConfig.ToneMapper = ToneMapOperator::Neutral;
    }

    // Pass 8b (Optional): Physically based Bokeh Depth of Field (thin-lens CoC from scene depth)
    const RenderDepthOfFieldSettings& DofConfig = PostConfig.DepthOfField;
    const u32 DofDepthBindless = ViewportCompositionMode ? ViewportDepthBindless : SceneDepthBindless;
    if (DofConfig.Enabled && DofColor.IsValid() && DofDepthBindless != rhi::Device::InvalidBindlessIndex) {
        RenderGraphDofColor = Graph.ImportTexture("BokehDofColor", DofColor, DofColorState);
        LastStats.DepthOfFieldRendered = true;

        const f32 ViewHf = static_cast<f32>(std::max(1u, ViewH));
        const f32 SensorHeightM = std::max(DofConfig.SensorHeightMm, 1.0f) * 0.001f;
        const f32 FocalLengthM = (SensorHeightM * 0.5f) / std::max(std::tan(Camera.FovYRadians * 0.5f), 1e-3f);
        const f32 FocusDistanceM = std::max(DofConfig.FocusDistanceM, FocalLengthM + 0.01f);
        const f32 ApertureDiameterM = FocalLengthM / std::max(DofConfig.ApertureFStop, 0.1f);
        DofPushConstants DofPush{};
        DofPush.HdrTextureBindless = ResolvedHdrBindless;
        DofPush.DepthTextureBindless = DofDepthBindless;
        DofPush.InverseResolution = core::Vec2{1.0f / static_cast<f32>(std::max(1u, ViewW)), 1.0f / ViewHf};
        DofPush.NearPlane = Camera.NearPlane;
        DofPush.FarPlane = Camera.FarPlane;
        DofPush.FocusDistance = FocusDistanceM;
        DofPush.CocPixelScale =
            (ApertureDiameterM * FocalLengthM / (FocusDistanceM - FocalLengthM)) / SensorHeightM * ViewHf;
        DofPush.MaxCocRadiusPixels = std::clamp(
            DofConfig.MaxCocRadiusPixels * ViewHf / std::max(1.0f, DofConfig.ReferenceHeightPixels),
            1.0f,
            32.0f
        );
        DofPush.RadiusStepScale = std::max(1.0f, DofPush.MaxCocRadiusPixels / 12.0f);

        const RenderGraphTextureHandle RenderGraphDofSource = RenderGraphResolvedHdr;
        Graph.AddPass(
            "BokehDepthOfFieldPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(RenderGraphDofSource, rhi::ResourceState::ShaderRead);
                Builder.ReadTexture(RenderGraphViewportDepth, rhi::ResourceState::ShaderRead);
                Builder.WriteColor(RenderGraphDofColor, false);
            },
            [this, ViewW, ViewH, DofPush](rhi::CommandList& PassCommand) {
                PassCommand.SetViewportAndScissor(ViewW, ViewH, false);
                PassCommand.BindGraphicsPipeline(Pipelines.DofPipeline);
                PassCommand.PushConstants(Pipelines.DofPipeline, &DofPush, sizeof(DofPush), 0);
                PassCommand.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );
        RenderGraphResolvedHdr = RenderGraphDofColor;
        ResolvedHdrBindless = DofColorBindless;
    }
}

void Renderer::ImplState::AddMotionBlurPass(FrameState& F) {
    const u32 ViewW = F.ViewW;
    const u32 ViewH = F.ViewH;
    const RenderMotionBlurSettings& BlurConfig = F.PostConfig.MotionBlur;
    const u32 DepthBindless = ViewportCompositionMode ? ViewportDepthBindless : SceneDepthBindless;
    if (!BlurConfig.Enabled || BlurConfig.ShutterFraction <= 0.0f || !MotionBlurColor.IsValid() ||
        DepthBindless == rhi::Device::InvalidBindlessIndex || VelocityBindless == rhi::Device::InvalidBindlessIndex) {
        return;
    }

    // Pass 8c (Optional): motion blur reconstruction along the velocity buffer (MotionBlur.slang).
    F.RenderGraphMotionBlurColor = Graph.ImportTexture("MotionBlurColor", MotionBlurColor, MotionBlurColorState);
    LastStats.MotionBlurRendered = true;

    const f32 ViewHf = static_cast<f32>(std::max(1u, ViewH));
    MotionBlurPushConstants Push{};
    Push.HdrTextureBindless = F.ResolvedHdrBindless;
    Push.VelocityBindless = VelocityBindless;
    Push.DepthTextureBindless = DepthBindless;
    Push.SampleCount = std::clamp(BlurConfig.SampleCount, 2u, 32u);
    Push.Resolution = core::Vec2{static_cast<f32>(std::max(1u, ViewW)), ViewHf};
    Push.InverseResolution = core::Vec2{1.0f / Push.Resolution.x, 1.0f / ViewHf};
    Push.NearPlane = F.Camera.NearPlane;
    Push.FarPlane = F.Camera.FarPlane;
    Push.ShutterFraction = std::clamp(BlurConfig.ShutterFraction, 0.0f, 1.0f);
    Push.MaxBlurRadiusPixels = std::clamp(
        BlurConfig.MaxBlurRadiusPixels * ViewHf / std::max(1.0f, BlurConfig.ReferenceHeightPixels),
        1.0f,
        64.0f
    );
    Push.FrameIndex = static_cast<u32>(TemporalFrame() % 1024ULL);

    const RenderGraphTextureHandle RenderGraphSource = F.RenderGraphResolvedHdr;
    const RenderGraphTextureHandle RenderGraphVelocity = F.RenderGraphVelocity;
    const RenderGraphTextureHandle RenderGraphDepth = F.RenderGraphViewportDepth;
    const RenderGraphTextureHandle RenderGraphTarget = F.RenderGraphMotionBlurColor;
    Graph.AddPass(
        "MotionBlurPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadTexture(RenderGraphSource, rhi::ResourceState::ShaderRead);
            Builder.ReadTexture(RenderGraphVelocity, rhi::ResourceState::ShaderRead);
            Builder.ReadTexture(RenderGraphDepth, rhi::ResourceState::ShaderRead);
            Builder.WriteColor(RenderGraphTarget, false);
        },
        [this, ViewW, ViewH, Push](rhi::CommandList& PassCommand) {
            PassCommand.SetViewportAndScissor(ViewW, ViewH, false);
            PassCommand.BindGraphicsPipeline(Pipelines.MotionBlurPipeline);
            PassCommand.PushConstants(Pipelines.MotionBlurPipeline, &Push, sizeof(Push), 0);
            PassCommand.Draw(3, 1, 0, 0);
            ++LastStats.DrawCalls;
        }
    );
    F.RenderGraphResolvedHdr = F.RenderGraphMotionBlurColor;
    F.ResolvedHdrBindless = MotionBlurColorBindless;
}

void Renderer::ImplState::AddExposureAndBloomPasses(FrameState& F) {
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    RenderGraphBufferHandle& RenderGraphHistogram = F.RenderGraphHistogram;
    RenderGraphBufferHandle& RenderGraphExposure = F.RenderGraphExposure;
    RenderGraphTextureHandle& RenderGraphResolvedHdr = F.RenderGraphResolvedHdr;
    u32& ResolvedHdrBindless = F.ResolvedHdrBindless;
    RenderPostProcessSettings& PostConfig = F.PostConfig;

    // Pass 9 & 10: Auto-Exposure Luminance Histogram + Temporal Adaptation Compute Passes
    const bool ForceInstant = !ExposureInitialized || PostConfig.ForceInstantExposure;
    const f32 FrameDeltaSec = std::clamp(ActiveScene.DeltaSec, 1.0f / 240.0f, 0.25f);

    Graph.AddPass(
        "LuminanceHistogramPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadTexture(RenderGraphResolvedHdr, rhi::ResourceState::ShaderRead);
            Builder.WriteBuffer(RenderGraphHistogram, rhi::ResourceState::StorageReadWrite);
        },
        [this, ViewW, ViewH, ResolvedHdrBindless](rhi::CommandList& PassCommand) {
            PassCommand.BindComputePipeline(Pipelines.HistogramBuildPipeline);
            ExposurePushConstants Push{};
            Push.HdrTextureBindless = ResolvedHdrBindless;
            Push.HistogramBufferBindless = HistogramBindless;
            Push.ExposureBufferBindless = ExposureBindless;
            Push.Width = ViewW;
            Push.Height = ViewH;
            PassCommand.PushComputeConstants(Pipelines.HistogramBuildPipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch((ViewW + 15u) / 16u, (ViewH + 15u) / 16u, 1u);
        }
    );

    Graph.AddPass(
        "ExposureAdaptationPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteBuffer(RenderGraphHistogram, rhi::ResourceState::StorageReadWrite);
            Builder.WriteBuffer(RenderGraphExposure, rhi::ResourceState::StorageReadWrite);
        },
        [this, ViewW, ViewH, PostConfig, FrameDeltaSec, ForceInstant](rhi::CommandList& PassCommand) {
            PassCommand.BindComputePipeline(Pipelines.ExposureAdaptPipeline);
            ExposurePushConstants Push{};
            Push.HistogramBufferBindless = HistogramBindless;
            Push.ExposureBufferBindless = ExposureBindless;
            Push.Width = ViewW;
            Push.Height = ViewH;
            Push.DeltaSec = FrameDeltaSec;
            Push.AdaptationSpeed = std::max(0.1f, PostConfig.AdaptationSpeed);
            Push.TargetExposureScale = std::exp2(PostConfig.ExposureCompensationEv);
            Push.AutoExposureEnabled = PostConfig.AutoExposureEnabled ? 1u : 0u;
            Push.ManualExposureLinear = std::exp2(PostConfig.ExposureCompensationEv);
            Push.MinExposureScale =
                std::exp2(std::min(PostConfig.AutoExposureMinCompensationEv, PostConfig.AutoExposureMaxCompensationEv));
            Push.MaxExposureScale = std::exp2(PostConfig.AutoExposureMaxCompensationEv);
            Push.ForceInstantAdapt = ForceInstant ? 1u : 0u;
            PassCommand.PushComputeConstants(Pipelines.ExposureAdaptPipeline, &Push, sizeof(Push), 0);
            PassCommand.Dispatch(1u, 1u, 1u);
        }
    );
    ExposureInitialized = true;

    // Pass 10b (Optional): Mip-chain Dual-Kawase Bloom (prefilter -> downsample -> upsample)
    const RenderBloomSettings& BloomConfig = PostConfig.Bloom;
    if (!BloomConfig.Enabled) {
        return;
    }
    if (BloomConfig.Intensity > 0.0f && BloomChain.MipCount > 0u) {
        AddBloomChainPasses(
            F,
            BloomChain,
            F.BloomFrame,
            BloomChainRun{
                .PassPrefix = "Bloom",
                .Threshold = std::max(BloomConfig.Threshold, 0.0f),
                .SoftKnee = std::clamp(BloomConfig.SoftKnee, 0.0f, 1.0f),
                .Scatter = std::clamp(BloomConfig.Scatter, 0.0f, 1.0f),
                .MipCount = BloomConfig.MipCount,
            }
        );
        LastStats.BloomMipsRendered = F.BloomFrame.LevelsUsed;
    }

    // Pass 10c (Optional): Bloom diffusion, the same chain without a threshold. Tone mapping lightens the frame
    // toward this wide glow, so every lit area gets a soft halo, not only the pixels above the bloom threshold.
    if (BloomConfig.DiffusionStrength > 0.0f) {
        if (DiffusionChain.MipCount == 0u) {
            CreateBloomChain(DiffusionChain, "BloomDiffusion", ViewW, ViewH);
        }
        if (DiffusionChain.MipCount > 0u) {
            AddBloomChainPasses(
                F,
                DiffusionChain,
                F.DiffusionFrame,
                BloomChainRun{
                    .PassPrefix = "BloomDiffusion",
                    .Threshold = 0.0f,
                    .SoftKnee = 0.0f,
                    .Scatter = std::clamp(BloomConfig.DiffusionScatterFraction, 0.0f, 1.0f),
                    .MipCount = BloomConfig.MipCount,
                }
            );
            LastStats.BloomDiffusionMipsRendered = F.DiffusionFrame.LevelsUsed;
        }
    }
}

void Renderer::ImplState::AddBloomChainPasses(
    FrameState& F,
    const BloomChainTargets& Chain,
    BloomChainFrame& Frame,
    const BloomChainRun& Run
) {
    const u32 ViewW = F.ViewW;
    const u32 ViewH = F.ViewH;
    const RenderGraphBufferHandle RenderGraphExposure = F.RenderGraphExposure;
    const std::string Prefix(Run.PassPrefix);
    Frame.LevelsUsed = std::clamp(Run.MipCount, 1u, Chain.MipCount);
    for (u32 Level = 0; Level < Frame.LevelsUsed; ++Level) {
        Frame.Down[Level] =
            Graph.ImportTexture(Prefix + "Down" + std::to_string(Level), Chain.Down[Level], Chain.DownStates[Level]);
        Frame.Up[Level] =
            Graph.ImportTexture(Prefix + "Up" + std::to_string(Level), Chain.Up[Level], Chain.UpStates[Level]);
    }

    const auto AddChainPass = [&](const std::string& PassName,
                                  RenderGraphTextureHandle Source,
                                  RenderGraphTextureHandle AddSource,
                                  RenderGraphTextureHandle Target,
                                  u32 TargetLevel,
                                  const BloomPushConstants& BloomPush) {
        const u32 TargetW = static_cast<u32>(Chain.MipSize[TargetLevel].x);
        const u32 TargetH = static_cast<u32>(Chain.MipSize[TargetLevel].y);
        Graph.AddPass(
            PassName,
            [&, Source, AddSource, Target](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(Source, rhi::ResourceState::ShaderRead);
                if (AddSource.IsValid()) {
                    Builder.ReadTexture(AddSource, rhi::ResourceState::ShaderRead);
                }
                if (BloomPush.Mode == 0u) {
                    Builder.ReadBuffer(RenderGraphExposure, rhi::ResourceState::ShaderRead);
                }
                Builder.WriteColor(Target, false);
            },
            [this, TargetW, TargetH, BloomPush](rhi::CommandList& PassCommand) {
                PassCommand.SetViewportAndScissor(TargetW, TargetH, false);
                PassCommand.BindGraphicsPipeline(Pipelines.BloomPipeline);
                PassCommand.PushConstants(Pipelines.BloomPipeline, &BloomPush, sizeof(BloomPush), 0);
                PassCommand.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );
    };

    BloomPushConstants Prefilter{};
    Prefilter.SourceTextureBindless = F.ResolvedHdrBindless;
    Prefilter.ExposureBufferBindless = ExposureBindless;
    Prefilter.Mode = 0u;
    Prefilter.SourceTexelSize = core::Vec2{
        1.0f / static_cast<f32>(std::max(1u, ViewW)),
        1.0f / static_cast<f32>(std::max(1u, ViewH)),
    };
    Prefilter.Threshold = Run.Threshold;
    Prefilter.SoftKnee = Run.SoftKnee;
    AddChainPass(
        Prefix + "PrefilterPass",
        F.RenderGraphResolvedHdr,
        RenderGraphTextureHandle{},
        Frame.Down[0],
        0u,
        Prefilter
    );

    for (u32 Level = 1; Level < Frame.LevelsUsed; ++Level) {
        BloomPushConstants Down{};
        Down.SourceTextureBindless = Chain.DownBindless[Level - 1u];
        Down.Mode = 1u;
        Down.SourceTexelSize = core::Vec2{1.0f, 1.0f} / Chain.MipSize[Level - 1u];
        AddChainPass(
            Prefix + "DownsamplePass_" + std::to_string(Level),
            Frame.Down[Level - 1u],
            RenderGraphTextureHandle{},
            Frame.Down[Level],
            Level,
            Down
        );
    }

    Frame.Result = Frame.Down[0];
    Frame.ResultBindless = Chain.DownBindless[0];
    for (u32 Step = 1; Step < Frame.LevelsUsed; ++Step) {
        const u32 Level = Frame.LevelsUsed - 1u - Step;
        const bool SourceIsDeepestDown = (Step == 1u);
        BloomPushConstants Up{};
        Up.SourceTextureBindless = SourceIsDeepestDown ? Chain.DownBindless[Level + 1u] : Chain.UpBindless[Level + 1u];
        Up.AddTextureBindless = Chain.DownBindless[Level];
        Up.Mode = 2u;
        Up.SourceTexelSize = core::Vec2{1.0f, 1.0f} / Chain.MipSize[Level + 1u];
        Up.Scatter = Run.Scatter;
        AddChainPass(
            Prefix + "UpsamplePass_" + std::to_string(Level),
            SourceIsDeepestDown ? Frame.Down[Level + 1u] : Frame.Up[Level + 1u],
            Frame.Down[Level],
            Frame.Up[Level],
            Level,
            Up
        );
        Frame.Result = Frame.Up[Level];
        Frame.ResultBindless = Chain.UpBindless[Level];
    }
}

void Renderer::ImplState::AddToneMapPasses(FrameState& F) {
    bool& DoCapture = F.DoCapture;
    bool& HasDebugLines = F.HasDebugLines;
    bool& HasOverlay = F.HasOverlay;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    CameraData& Camera = F.Camera;
    core::Mat4& UnjitteredViewProj = F.UnjitteredViewProj;
    RenderGraphTextureHandle& RenderGraphViewportColor = F.RenderGraphViewportColor;
    bool& HasSelectionOutline = F.HasSelectionOutline;
    RenderGraphTextureHandle& RenderGraphLdrTemporary = F.RenderGraphLdrTemporary;
    RenderGraphBufferHandle& RenderGraphExposure = F.RenderGraphExposure;
    RenderGraphTextureHandle& RenderGraphResolvedHdr = F.RenderGraphResolvedHdr;
    u32& ResolvedHdrBindless = F.ResolvedHdrBindless;
    AntiAliasingMode& AaMode = F.AaMode;
    RenderPostProcessSettings& PostConfig = F.PostConfig;
    bool& RawVisualizationMode = F.RawVisualizationMode;
    const BloomChainFrame& BloomFrame = F.BloomFrame;
    const BloomChainFrame& DiffusionFrame = F.DiffusionFrame;
    const u32 BloomResultBindless = BloomFrame.ResultBindless;
    const u32 DiffusionResultBindless = DiffusionFrame.ResultBindless;

    // Pass 11: Tone Mapping (ACES / AgX / Khronos Neutral / GT) + Bloom composite + Color Grading
    const bool RunFxaa = (AaMode == AntiAliasingMode::Fxaa);
    RenderGraphLdrTemporary = RunFxaa
        ? Graph.ImportTexture("LdrToneMappedTemporary", LdrPostTemporary, LdrTemporaryState)
        : RenderGraphViewportColor;
    const bool FinalPassNeedsSideEffect = !RunFxaa && !HasSelectionOutline && !HasDebugLines && !HasOverlay &&
        !ViewportCompositionMode && !DoCapture && !RhiDevice.HasSwapchain();

    Graph.AddPass(
        "ToneMapPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadTexture(RenderGraphResolvedHdr, rhi::ResourceState::ShaderRead);
            if (BloomFrame.Result.IsValid()) {
                Builder.ReadTexture(BloomFrame.Result, rhi::ResourceState::ShaderRead);
            }
            if (DiffusionFrame.Result.IsValid()) {
                Builder.ReadTexture(DiffusionFrame.Result, rhi::ResourceState::ShaderRead);
            }
            Builder.ReadBuffer(RenderGraphExposure, rhi::ResourceState::ShaderRead);
            Builder.WriteColor(RenderGraphLdrTemporary, false);
            if (FinalPassNeedsSideEffect) {
                Builder.MarkSideEffect();
            }
        },
        [this,
         ViewW,
         ViewH,
         ResolvedHdrBindless,
         BloomResultBindless,
         DiffusionResultBindless,
         PostConfig,
         RawVisualizationMode](rhi::CommandList& PassCommand) {
            PassCommand.SetViewportAndScissor(ViewW, ViewH, false);
            PassCommand.BindGraphicsPipeline(Pipelines.ToneMapPipeline);

            ToneMapPushConstants Push{};
            Push.HdrTextureBindless = ResolvedHdrBindless;
            Push.ExposureBufferBindless = ExposureBindless;
            Push.ToneMapOperator = static_cast<u32>(PostConfig.ToneMapper);
            Push.TonyLutBindless = TonyLutBindless;
            Push.UseExposureBuffer = RawVisualizationMode ? 0u : 1u;
            Push.ManualExposureScale = RawVisualizationMode ? 1.0f : std::exp2(PostConfig.ExposureCompensationEv);
            Push.BloomTextureBindless = BloomResultBindless;
            Push.BloomIntensity = std::max(PostConfig.Bloom.Intensity, 0.0f);
            if (DiffusionResultBindless != rhi::Device::InvalidBindlessIndex) {
                Push.DiffusionTextureBindless = DiffusionResultBindless;
                Push.DiffusionStrength = std::clamp(PostConfig.Bloom.DiffusionStrength, 0.0f, 1.0f);
                Push.DiffusionGlowScale = BloomDiffusionGlowScale(
                    std::clamp(PostConfig.Bloom.DiffusionScatterFraction, 0.0f, 1.0f),
                    std::clamp(PostConfig.Bloom.MipCount, 1u, DiffusionChain.MipCount)
                );
            }
            const RenderColorGradingSettings& Grading = PostConfig.ColorGrading;
            if (Grading.Enabled) {
                Push.ColorGradingEnabled = 1u;
                Push.ShadowTintAndPivot = core::Vec4{Grading.ShadowTint, Grading.ShadowMidPivot};
                Push.MidtoneTintAndPivot = core::Vec4{Grading.MidtoneTint, Grading.MidHighlightPivot};
                Push.HighlightTintAndSaturation = core::Vec4{Grading.HighlightTint, Grading.Saturation};
                Push.Contrast = Grading.Contrast;
                Push.LutStrength = Grading.LutStrength;
                if (UploadedLutSize >= 2u && ColorLutBindless != rhi::Device::InvalidBindlessIndex) {
                    Push.LutTextureBindless = ColorLutBindless;
                    Push.LutSize = static_cast<f32>(UploadedLutSize);
                }
                LastStats.ColorGradingApplied = true;
            }
            PassCommand.PushConstants(Pipelines.ToneMapPipeline, &Push, sizeof(Push), 0);
            PassCommand.Draw(3, 1, 0, 0);
            ++LastStats.DrawCalls;
        }
    );

    // Pass 12 (Optional): FXAA Anti-Aliasing Pass
    if (RunFxaa) {
        Graph.AddPass(
            "FxaaPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(RenderGraphLdrTemporary, rhi::ResourceState::ShaderRead);
                Builder.WriteColor(RenderGraphViewportColor, false);
                if (!HasSelectionOutline && !HasDebugLines && !HasOverlay && !ViewportCompositionMode && !DoCapture &&
                    !RhiDevice.HasSwapchain()) {
                    Builder.MarkSideEffect();
                }
            },
            [this, ViewW, ViewH](rhi::CommandList& PassCommand) {
                PassCommand.SetViewportAndScissor(ViewW, ViewH, false);
                PassCommand.BindGraphicsPipeline(Pipelines.FxaaPipeline);

                FxaaPushConstants Push{};
                Push.SourceTextureBindless = LdrPostTemporaryBindless;
                Push.Enabled = 1u;
                Push.InverseResolution = core::Vec2{
                    1.0f / static_cast<f32>(std::max(1u, ViewW)),
                    1.0f / static_cast<f32>(std::max(1u, ViewH)),
                };
                PassCommand.PushConstants(Pipelines.FxaaPipeline, &Push, sizeof(Push), 0);
                PassCommand.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );
    }

    PreviousCameraOrigin = Camera.WorldOrigin;
    PreviousUnjitteredViewProj = UnjitteredViewProj;
    HasPreviousCamera = true;
}

void Renderer::ImplState::AddSelectionOutlinePass(FrameState& F) {
    bool& DoCapture = F.DoCapture;
    bool& HasDebugLines = F.HasDebugLines;
    bool& HasOverlay = F.HasOverlay;
    std::vector<SelectedOutlineDrawItem>& SelectedDraws = F.SelectedDraws;
    u32& RingSlot = F.RingSlot;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    core::Mat4& UnjitteredViewProj = F.UnjitteredViewProj;
    RenderGraphTextureHandle& RenderGraphViewportColor = F.RenderGraphViewportColor;
    RenderGraphBufferHandle& RenderGraphGlobals = F.RenderGraphGlobals;
    RenderGraphBufferHandle& RenderGraphInstances = F.RenderGraphInstances;
    RenderGraphBufferHandle& RenderGraphMaterials = F.RenderGraphMaterials;
    RenderGraphBufferHandle& RenderGraphSkinVertex = F.RenderGraphSkinVertex;
    RenderGraphBufferHandle& RenderGraphBones = F.RenderGraphBones;
    RenderGraphBufferHandle& RenderGraphMorphDeltas = F.RenderGraphMorphDeltas;
    RenderGraphBufferHandle& RenderGraphActiveMorphs = F.RenderGraphActiveMorphs;
    RenderGraphTextureHandle& RenderGraphSelectionMask = F.RenderGraphSelectionMask;

    RenderGraphSelectionMask = Graph.ImportTexture("SelectionMask", SelectionMaskTexture, SelectionMaskState);

    Graph.AddPass(
        "SelectionMaskPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteColor(RenderGraphSelectionMask, true, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
            if (RenderGraphGlobals.IsValid()) {
                Builder.ReadBuffer(RenderGraphGlobals, rhi::ResourceState::ShaderRead);
            }
            if (RenderGraphInstances.IsValid()) {
                Builder.ReadBuffer(RenderGraphInstances, rhi::ResourceState::ShaderRead);
            }
            if (RenderGraphMaterials.IsValid()) {
                Builder.ReadBuffer(RenderGraphMaterials, rhi::ResourceState::ShaderRead);
            }
            if (RenderGraphSkinVertex.IsValid()) {
                Builder.ReadBuffer(RenderGraphSkinVertex, rhi::ResourceState::ShaderRead);
            }
            if (RenderGraphBones.IsValid()) {
                Builder.ReadBuffer(RenderGraphBones, rhi::ResourceState::ShaderRead);
            }
            if (RenderGraphMorphDeltas.IsValid()) {
                Builder.ReadBuffer(RenderGraphMorphDeltas, rhi::ResourceState::ShaderRead);
            }
            if (RenderGraphActiveMorphs.IsValid()) {
                Builder.ReadBuffer(RenderGraphActiveMorphs, rhi::ResourceState::ShaderRead);
            }
        },
        [this, RingSlot, ViewW, ViewH, UnjitteredViewProj, SelectedDraws](rhi::CommandList& PassCommand) {
            PassCommand.SetViewportAndScissor(ViewW, ViewH, true);
            PassCommand.BindGraphicsPipeline(Pipelines.SelectionMaskPipeline);
            PassCommand.BindVertexBuffer(AssetCache.GetVertexBuffer());
            PassCommand.BindIndexBufferU32(AssetCache.GetIndexBuffer());

            const u32 MaterialBufferBindless = AssetCache.GetMaterialBindlessIndex();
            const u32 GlobalsBufferBindless = GlobalsBindless[RingSlot];
            const u32 InstanceBufferBindless = InstanceBindless[RingSlot];
            for (const SelectedOutlineDrawItem& Item : SelectedDraws) {
                SelectionOutlinePushConstants Push{};
                Push.Mvp = UnjitteredViewProj * Item.CameraRelativeModel;
                Push.OutlineColor = core::Vec4{1.0f, 1.0f, 1.0f, Item.TintAlpha};
                Push.UvScale = Item.UvScale;
                Push.MaterialBufferBindless =
                    Item.UseMaterialAlphaMask ? MaterialBufferBindless : rhi::Device::InvalidBindlessIndex;
                Push.MaterialIndex = Item.MaterialIndex;
                if (Item.UsePbrInstance) {
                    Push.GlobalsBufferBindless = GlobalsBufferBindless;
                    Push.InstanceBufferBindless = InstanceBufferBindless;
                    Push.InstanceIndex = Item.InstanceIndex;
                }
                PassCommand.PushConstants(Pipelines.SelectionMaskPipeline, &Push, sizeof(Push), 0);
                PassCommand.DrawIndexed(Item.IndexCount, 1, Item.FirstIndex, Item.BaseVertex, 0);
                ++LastStats.DrawCalls;
            }
        }
    );

    Graph.AddPass(
        "SelectionOutlinePass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadTexture(RenderGraphSelectionMask, rhi::ResourceState::ShaderRead);
            Builder.WriteColor(RenderGraphViewportColor, false);
            if (!HasDebugLines && !HasOverlay && !ViewportCompositionMode && !DoCapture && !RhiDevice.HasSwapchain()) {
                Builder.MarkSideEffect();
            }
        },
        [this, ViewW, ViewH](rhi::CommandList& PassCommand) {
            PassCommand.SetViewportAndScissor(ViewW, ViewH, false);
            PassCommand.BindGraphicsPipeline(Pipelines.SelectionOutlinePipeline);

            SelectionOutlinePushConstants Push{};
            Push.OutlineColor = core::Vec4{1.0f, 0.58f, 0.10f, 0.95f};
            Push.InverseResolution = core::Vec2{
                1.0f / static_cast<f32>(std::max(1u, ViewW)),
                1.0f / static_cast<f32>(std::max(1u, ViewH)),
            };
            Push.MaskTextureBindless = SelectionMaskBindless;
            Push.ThicknessPixels = 2.25f;
            PassCommand.PushConstants(Pipelines.SelectionOutlinePipeline, &Push, sizeof(Push), 0);
            PassCommand.Draw(3, 1, 0, 0);
            ++LastStats.DrawCalls;
        }
    );
}

void Renderer::ImplState::AddDebugLinePass(FrameState& F) {
    bool& DoCapture = F.DoCapture;
    u32& DepthLineVertexCount = F.DepthLineVertexCount;
    u32& OverlayLineVertexCount = F.OverlayLineVertexCount;
    bool& HasOverlay = F.HasOverlay;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    CameraData& Camera = F.Camera;
    rhi::BufferHandle& ActiveLineBuffer = F.ActiveLineBuffer;
    RenderGraphTextureHandle& RenderGraphViewportColor = F.RenderGraphViewportColor;
    RenderGraphTextureHandle& RenderGraphViewportDepth = F.RenderGraphViewportDepth;

    const RenderGraphBufferHandle RenderGraphDebugVb =
        Graph.ImportBuffer("DebugLineVB", ActiveLineBuffer, rhi::ResourceState::VertexAndIndexBuffer);

    Graph.AddPass(
        "DebugLinePass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteColor(RenderGraphViewportColor, false);
            Builder.WriteDepth(RenderGraphViewportDepth, false);
            Builder.ReadBuffer(RenderGraphDebugVb, rhi::ResourceState::VertexAndIndexBuffer);
            if (!HasOverlay && !ViewportCompositionMode && !DoCapture && !RhiDevice.HasSwapchain()) {
                Builder.MarkSideEffect();
            }
        },
        [this, ViewW, ViewH, Camera, ActiveLineBuffer, DepthLineVertexCount, OverlayLineVertexCount](
            rhi::CommandList& PassCommand
        ) {
            PassCommand.SetViewportAndScissor(ViewW, ViewH, true);

            GpuLinePushConstants LinePush{};
            LinePush.CameraRelativeViewProj = Camera.ComputeCameraRelativeViewProj();

            PassCommand.BindVertexBuffer(ActiveLineBuffer);
            if (DepthLineVertexCount > 0) {
                PassCommand.BindGraphicsPipeline(Pipelines.DebugLineDepthPipeline);
                PassCommand.PushConstants(Pipelines.DebugLineDepthPipeline, &LinePush, sizeof(LinePush), 0);
                PassCommand.Draw(DepthLineVertexCount, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
            if (OverlayLineVertexCount > 0) {
                PassCommand.BindGraphicsPipeline(Pipelines.DebugLineOverlayPipeline);
                PassCommand.PushConstants(Pipelines.DebugLineOverlayPipeline, &LinePush, sizeof(LinePush), 0);
                PassCommand.Draw(OverlayLineVertexCount, 1, DepthLineVertexCount, 0);
                ++LastStats.DrawCalls;
            }
            LastStats.DebugLinesSubmitted = (DepthLineVertexCount + OverlayLineVertexCount) / 2u;
        }
    );
}

void Renderer::ImplState::AddOverlayCompositionPass(FrameState& F) {
    bool& DoCapture = F.DoCapture;
    bool& HasOverlay = F.HasOverlay;
    rhi::BufferHandle& ActiveOverlayVb = F.ActiveOverlayVb;
    rhi::BufferHandle& ActiveOverlayIb = F.ActiveOverlayIb;
    RenderGraphTextureHandle& RenderGraphSceneColor = F.RenderGraphSceneColor;
    RenderGraphTextureHandle& RenderGraphViewportColor = F.RenderGraphViewportColor;

    const u32 OutW = TargetWidth;
    const u32 OutH = TargetHeight;
    const bool ClearBg = ViewportCompositionMode;
    const u64 UploadedOverlayIndexCount = PendingOverlay.Indices.size();
    ActiveOverlayDisplayW = PendingOverlay.DisplayWidth;
    ActiveOverlayDisplayH = PendingOverlay.DisplayHeight;
    ActiveOverlayCommands = std::move(PendingOverlay.Commands);
    PendingOverlay.Clear();

    RenderGraphBufferHandle RenderGraphOverlayVb{};
    RenderGraphBufferHandle RenderGraphOverlayIb{};
    if (HasOverlay) {
        RenderGraphOverlayVb =
            Graph.ImportBuffer("OverlayVB", ActiveOverlayVb, rhi::ResourceState::VertexAndIndexBuffer);
        RenderGraphOverlayIb =
            Graph.ImportBuffer("OverlayIB", ActiveOverlayIb, rhi::ResourceState::VertexAndIndexBuffer);
    }

    Graph.AddPass(
        "Overlay2DPass",
        [&](RenderGraph::PassBuilder& Builder) {
            if (ViewportCompositionMode) {
                Builder.ReadTexture(RenderGraphViewportColor, rhi::ResourceState::ShaderRead);
            }
            if (HasOverlay) {
                Builder.ReadBuffer(RenderGraphOverlayVb, rhi::ResourceState::VertexAndIndexBuffer);
                Builder.ReadBuffer(RenderGraphOverlayIb, rhi::ResourceState::VertexAndIndexBuffer);
            }
            Builder.WriteColor(RenderGraphSceneColor, ClearBg, core::Vec4{0.09f, 0.10f, 0.12f, 1.0f});
            if (!DoCapture && !RhiDevice.HasSwapchain()) {
                Builder.MarkSideEffect();
            }
        },
        [this, OutW, OutH, HasOverlay, ActiveOverlayVb, ActiveOverlayIb, UploadedOverlayIndexCount](
            rhi::CommandList& PassCommand
        ) {
            PassCommand.SetViewportAndScissor(OutW, OutH, false);
            if (!HasOverlay) {
                return;
            }

            PassCommand.BindGraphicsPipeline(Pipelines.OverlayPipeline);
            PassCommand.BindVertexBuffer(ActiveOverlayVb);
            PassCommand.BindIndexBufferU32(ActiveOverlayIb);

            const f32 DisplayWidth =
                static_cast<f32>(std::max(1u, ActiveOverlayDisplayW > 0 ? ActiveOverlayDisplayW : OutW));
            const f32 DisplayHeight =
                static_cast<f32>(std::max(1u, ActiveOverlayDisplayH > 0 ? ActiveOverlayDisplayH : OutH));

            OverlayPushConstants Push{};
            Push.Scale = core::Vec2{2.0f / DisplayWidth, 2.0f / DisplayHeight};
            Push.Translate = core::Vec2{-1.0f, -1.0f};

            for (const OverlayDrawCommand& CommandItem : ActiveOverlayCommands) {
                if (CommandItem.IndexCount == 0 || CommandItem.ScissorWidth == 0 || CommandItem.ScissorHeight == 0) {
                    continue;
                }
                if (static_cast<u64>(CommandItem.FirstIndex) + CommandItem.IndexCount > UploadedOverlayIndexCount) {
                    continue;
                }
                const i64 X0 = std::clamp<i64>(CommandItem.ScissorX, 0, static_cast<i64>(OutW));
                const i64 Y0 = std::clamp<i64>(CommandItem.ScissorY, 0, static_cast<i64>(OutH));
                const i64 X1 = std::clamp<i64>(
                    static_cast<i64>(CommandItem.ScissorX) + CommandItem.ScissorWidth,
                    0,
                    static_cast<i64>(OutW)
                );
                const i64 Y1 = std::clamp<i64>(
                    static_cast<i64>(CommandItem.ScissorY) + CommandItem.ScissorHeight,
                    0,
                    static_cast<i64>(OutH)
                );
                if (X1 <= X0 || Y1 <= Y0) {
                    continue;
                }

                PassCommand.SetScissorRect(
                    static_cast<i32>(X0),
                    static_cast<i32>(Y0),
                    static_cast<u32>(X1 - X0),
                    static_cast<u32>(Y1 - Y0)
                );
                Push.BindlessTextureIndex = (CommandItem.BindlessTextureIndex == rhi::Device::InvalidBindlessIndex)
                    ? AssetCache.GetDefaultWhiteBindlessIndex()
                    : CommandItem.BindlessTextureIndex;
                PassCommand.PushConstants(Pipelines.OverlayPipeline, &Push, sizeof(Push), 0);
                PassCommand.DrawIndexed(CommandItem.IndexCount, 1, CommandItem.FirstIndex, CommandItem.VertexOffset, 0);
                ++LastStats.DrawCalls;
                ++LastStats.OverlayDrawCalls;
            }
        }
    );
}

void Renderer::ImplState::DeclarePbrGeometryReads(const FrameState& F, RenderGraph::PassBuilder& Builder) const {
    Builder.ReadBuffer(F.RenderGraphGlobals, rhi::ResourceState::ShaderRead);
    Builder.ReadBuffer(F.RenderGraphInstances, rhi::ResourceState::ShaderRead);
    Builder.ReadBuffer(F.RenderGraphMaterials, rhi::ResourceState::ShaderRead);
    Builder.ReadBuffer(F.RenderGraphExtraVertex, rhi::ResourceState::ShaderRead);
    Builder.ReadBuffer(F.RenderGraphSkinVertex, rhi::ResourceState::ShaderRead);
    Builder.ReadBuffer(F.RenderGraphBones, rhi::ResourceState::ShaderRead);
    Builder.ReadBuffer(F.RenderGraphMorphDeltas, rhi::ResourceState::ShaderRead);
    Builder.ReadBuffer(F.RenderGraphActiveMorphs, rhi::ResourceState::ShaderRead);
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
bool Renderer::RenderFrame(bool CaptureFrame) {
    PLANA_PROFILE_SCOPE("Renderer::RenderFrame");
    if (!IsInitialized()) {
        return false;
    }

    ImplState::FrameState F{};
    bool& DoCapture = F.DoCapture;
    DemoSceneKind& Mode = F.Mode;
    bool& UsePbr = F.UsePbr;
    bool& HasDebugLines = F.HasDebugLines;
    bool& HasOverlay = F.HasOverlay;
    core::Vec3& SafeSun = F.SafeSun;
    u32& PbrInstanceCount = F.PbrInstanceCount;
    u32& TotalPbrTriangles = F.TotalPbrTriangles;
    bool& HasDoubleSidedInstances = F.HasDoubleSidedInstances;
    std::vector<SelectedOutlineDrawItem>& SelectedDraws = F.SelectedDraws;
    u32& ToonInstanceCount = F.ToonInstanceCount;
    u32& OutlineInstanceCount = F.OutlineInstanceCount;
    u32& HairStencilInstanceCount = F.HairStencilInstanceCount;
    bool& RunDepthPrepass = F.RunDepthPrepass;
    bool& RunSeeThrough = F.RunSeeThrough;
    bool& RunScreenOcclusion = F.RunScreenOcclusion;
    RenderToonSettings& ToonConfig = F.ToonConfig;
    u32& RingSlot = F.RingSlot;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    CameraData& Camera = F.Camera;
    u32& ActiveCascadeCount = F.ActiveCascadeCount;
    core::Mat4& UnjitteredViewProj = F.UnjitteredViewProj;
    RenderGraphTextureHandle& RenderGraphSceneColor = F.RenderGraphSceneColor;
    RenderGraphTextureHandle& RenderGraphSceneDepth = F.RenderGraphSceneDepth;
    RenderGraphBufferHandle& RenderGraphReadback = F.RenderGraphReadback;
    RenderGraphTextureHandle& RenderGraphViewportColor = F.RenderGraphViewportColor;
    RenderGraphTextureHandle& RenderGraphViewportDepth = F.RenderGraphViewportDepth;
    bool& HasSelectionOutline = F.HasSelectionOutline;
    RenderGraphTextureHandle& RenderGraphHdrColor = F.RenderGraphHdrColor;
    RenderGraphTextureHandle& RenderGraphVelocity = F.RenderGraphVelocity;
    RenderGraphTextureHandle& RenderGraphShadowArray = F.RenderGraphShadowArray;
    RenderGraphTextureHandle& RenderGraphLocalShadowAtlas = F.RenderGraphLocalShadowAtlas;
    RenderGraphTextureHandle& RenderGraphLdrTemporary = F.RenderGraphLdrTemporary;
    RenderGraphTextureHandle& RenderGraphSelectionMask = F.RenderGraphSelectionMask;
    RenderGraphTextureHandle& RenderGraphPrepassDepth = F.RenderGraphPrepassDepth;
    std::array<RenderGraphTextureHandle, 2>& RenderGraphScreenOcclusion = F.RenderGraphScreenOcclusion;
    RenderGraphTextureHandle& RenderGraphDofColor = F.RenderGraphDofColor;
    RenderGraphTextureHandle& RenderGraphMotionBlurColor = F.RenderGraphMotionBlurColor;
    DoCapture = CaptureFrame || Impl->Config.EnableReadback;
    Mode = Impl->Config.DemoScene;
    UsePbr = (Mode != DemoSceneKind::Triangle) && Impl->ActiveScene.UsePbrPipeline;

    // 1. Handle swapchain or DevTools docked viewport resizing BEFORE BeginFrame.
    if (Impl->RhiDevice.HasSwapchain()) {
        const u32 SwapW = Impl->RhiDevice.GetSwapchainWidth();
        const u32 SwapH = Impl->RhiDevice.GetSwapchainHeight();
        if (SwapW > 0 && SwapH > 0 && (SwapW != Impl->TargetWidth || SwapH != Impl->TargetHeight)) {
            Impl->RecreateRenderTargets(SwapW, SwapH);
        }
    }

    if (Impl->ViewportCompositionMode) {
        const u32 DesiredW = (Impl->RequestedViewportWidth > 0) ? Impl->RequestedViewportWidth : Impl->TargetWidth;
        const u32 DesiredH = (Impl->RequestedViewportHeight > 0) ? Impl->RequestedViewportHeight : Impl->TargetHeight;
        if (DesiredW != Impl->ViewportWidth || DesiredH != Impl->ViewportHeight) {
            Impl->RecreateViewportTargets(DesiredW, DesiredH);
        }
    } else if (Impl->ViewportWidth != Impl->TargetWidth || Impl->ViewportHeight != Impl->TargetHeight) {
        Impl->RecreateViewportTargets(Impl->TargetWidth, Impl->TargetHeight);
    }
    Impl->ApplyCameraCutIfNeeded();

    if (!Impl->PrepareDebugLinesAndOverlay(F)) {
        return false;
    }

    // 4. Prepare PBR Assets, IBL, and CPU Instance list BEFORE BeginFrame (uses ImmediateSubmit)
    SafeSun = (glm::dot(Impl->ActiveScene.SunDirection, Impl->ActiveScene.SunDirection) > 1e-8f)
        ? glm::normalize(Impl->ActiveScene.SunDirection)
        : core::Vec3{0.0f, 1.0f, 0.0f};

    PbrInstanceCount = 0;
    TotalPbrTriangles = 0;
    HasDoubleSidedInstances = false;
    ToonInstanceCount = 0;
    OutlineInstanceCount = 0;
    HairStencilInstanceCount = 0;
    RunDepthPrepass = false;
    RunSeeThrough = false;
    // Screen-space AO / sun contact shadows; both need the depth prepass.
    RunScreenOcclusion = false;
    ToonConfig = Impl->ActiveScene.Toon;

    if (UsePbr) {
        if (!Impl->PreparePbrFrame(F)) {
            return false;
        }
    } else if (Mode != DemoSceneKind::Triangle && Impl->SelectedEntityId != 0ULL) {
        for (const RenderObject& Object : Impl->ActiveScene.Objects) {
            if (Object.EntityId != Impl->SelectedEntityId) {
                continue;
            }
            const GpuSubmeshDrawSlice ProceduralSlice =
                Impl->AssetCache.GetProceduralSlice(Object.MeshKind, Object.UseBindlessChecker);
            if (ProceduralSlice.IndexCount == 0u) {
                continue;
            }
            SelectedDraws.push_back(
                SelectedOutlineDrawItem{
                    .CameraRelativeModel = Object.BuildCameraRelativeModelMatrix(Impl->ActiveScene.Camera.WorldOrigin),
                    .FirstIndex = ProceduralSlice.FirstIndex,
                    .IndexCount = ProceduralSlice.IndexCount,
                    .BaseVertex = ProceduralSlice.BaseVertex,
                    .MaterialIndex = ProceduralSlice.MaterialIndex,
                    .UvScale = Object.UvScale,
                    .TintAlpha = Object.TintColor.w,
                    .UseMaterialAlphaMask = false,
                }
            );
        }
    }

    // 5. Begin RHI Command Recording (waits on InFlightFence for CurrentFrameSlot!)
    rhi::CommandList Command;
    if (!Impl->RhiDevice.BeginFrame(Command)) {
        return !DoCapture && Impl->Config.EnableSwapchain;
    }

    // Re-check swapchain size if recreated inside BeginFrame
    if (Impl->RhiDevice.HasSwapchain()) {
        const u32 SwapW = Impl->RhiDevice.GetSwapchainWidth();
        const u32 SwapH = Impl->RhiDevice.GetSwapchainHeight();
        if (SwapW > 0 && SwapH > 0 && (SwapW != Impl->TargetWidth || SwapH != Impl->TargetHeight)) {
            Impl->RecreateRenderTargets(SwapW, SwapH);
        }
    }

    PLANA_PROFILE_SCOPE("Renderer::RecordFrame");
    RingSlot = Impl->RhiDevice.GetCurrentFrameSlot() % ImplState::FrameRingSlots;
    ViewW = Impl->ViewportCompositionMode ? Impl->ViewportWidth : Impl->TargetWidth;
    ViewH = Impl->ViewportCompositionMode ? Impl->ViewportHeight : Impl->TargetHeight;

    Camera = Impl->ActiveScene.Camera;
    if (ViewH > 0) {
        Camera.AspectRatio = static_cast<f32>(ViewW) / static_cast<f32>(ViewH);
    }

    Impl->UploadDebugLinesAndOverlay(F);

    ActiveCascadeCount = 0;
    UnjitteredViewProj = Camera.ComputeCameraRelativeViewProj();

    if (UsePbr && !Impl->UploadPbrFrameData(F)) {
        return false;
    }

    Impl->LastStats = RenderFrameStats{};
    if (UsePbr) {
        Impl->LastStats.LocalLights = Impl->LastClusterStats.LightCount;
        Impl->LastStats.LightClustersNonEmpty = Impl->LastClusterStats.NonEmptyClusters;
        Impl->LastStats.MaxLightsPerCluster = Impl->LastClusterStats.MaxLightsPerCluster;
        Impl->LastStats.AverageLightsPerCluster = Impl->LastClusterStats.AverageLightsPerNonEmptyCluster;
    }
    Impl->Graph.Reset();

    RenderGraphSceneColor = Impl->Graph.ImportTexture("SceneColor", Impl->SceneColor, Impl->SceneColorState);
    RenderGraphSceneDepth = Impl->Graph.ImportTexture("SceneDepth", Impl->SceneDepth, Impl->SceneDepthState);
    RenderGraphReadback =
        Impl->Graph.ImportBuffer("ReadbackStaging", Impl->ReadbackBuffer, rhi::ResourceState::Undefined);

    RenderGraphViewportColor = Impl->ViewportCompositionMode
        ? Impl->Graph.ImportTexture("ViewportColor", Impl->ViewportColor, Impl->ViewportColorState)
        : RenderGraphSceneColor;
    RenderGraphViewportDepth = Impl->ViewportCompositionMode
        ? Impl->Graph.ImportTexture("ViewportDepth", Impl->ViewportDepth, Impl->ViewportDepthState)
        : RenderGraphSceneDepth;
    HasSelectionOutline = !SelectedDraws.empty();

    if (!UsePbr) {
        Impl->AddUnlitDemoScenePasses(F);
    } else {
        Impl->ImportPbrResources(F);
        Impl->AddCullPasses(F);
        Impl->AddShadowPasses(F);
        Impl->AddReflectionProbeCapturePasses(F);
        Impl->AddPrepassAndOcclusionPasses(F);
        Impl->AddOpaquePass(F);
        Impl->AddOutlineAndSeeThroughPasses(F);
        Impl->AddVolumetricFogPasses(F);
        Impl->AddTransparentAndParticlePasses(F);
        Impl->AddTaaAndDofPasses(F);
        Impl->AddMotionBlurPass(F);
        Impl->AddExposureAndBloomPasses(F);
        Impl->AddToneMapPasses(F);
    }

    if (HasSelectionOutline) {
        Impl->AddSelectionOutlinePass(F);
    }
    if (HasDebugLines) {
        Impl->AddDebugLinePass(F);
    }
    if (Impl->ViewportCompositionMode || HasOverlay) {
        Impl->AddOverlayCompositionPass(F);
    }

    if (DoCapture) {
        Impl->Graph.AddPass(
            "OffscreenReadbackPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(RenderGraphSceneColor, rhi::ResourceState::TransferSource);
                Builder.WriteBuffer(RenderGraphReadback, rhi::ResourceState::TransferDestination);
                Builder.MarkSideEffect();
            },
            [this](rhi::CommandList& PassCommand) {
                PassCommand.CopyTextureToBuffer(Impl->SceneColor, Impl->ReadbackBuffer);
            }
        );
    }

    if (Impl->RhiDevice.HasSwapchain()) {
        Impl->Graph.AddPass(
            "SwapchainPresentBlitPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(RenderGraphSceneColor, rhi::ResourceState::TransferSource);
                Builder.MarkSideEffect();
            },
            [this](rhi::CommandList& PassCommand) {
                PassCommand.BlitToSwapchain(Impl->SceneColor);
            }
        );
    }

    if (!Impl->Graph.Compile()) {
        Impl->RhiDevice.CancelFrame();
        return false;
    }

    Impl->Graph.Execute(Command, Impl->RhiDevice);

    Impl->SceneColorState = Impl->Graph.GetFinalTextureState(RenderGraphSceneColor);
    Impl->SceneDepthState = Impl->Graph.GetFinalTextureState(RenderGraphSceneDepth);
    if (Impl->ViewportCompositionMode) {
        Impl->ViewportColorState = Impl->Graph.GetFinalTextureState(RenderGraphViewportColor);
        Impl->ViewportDepthState = Impl->Graph.GetFinalTextureState(RenderGraphViewportDepth);
    }
    if (RenderGraphHdrColor.IsValid()) {
        Impl->HdrColorState = Impl->Graph.GetFinalTextureState(RenderGraphHdrColor);
    }
    if (RenderGraphVelocity.IsValid()) {
        Impl->VelocityState = Impl->Graph.GetFinalTextureState(RenderGraphVelocity);
    }
    if (RenderGraphShadowArray.IsValid()) {
        Impl->ShadowArrayState = Impl->Graph.GetFinalTextureState(RenderGraphShadowArray);
    }
    if (RenderGraphLocalShadowAtlas.IsValid()) {
        Impl->LocalShadowAtlasState = Impl->Graph.GetFinalTextureState(RenderGraphLocalShadowAtlas);
    }
    if (RenderGraphLdrTemporary.IsValid() && RenderGraphLdrTemporary != RenderGraphViewportColor) {
        Impl->LdrTemporaryState = Impl->Graph.GetFinalTextureState(RenderGraphLdrTemporary);
    }
    if (RenderGraphSelectionMask.IsValid()) {
        Impl->SelectionMaskState = Impl->Graph.GetFinalTextureState(RenderGraphSelectionMask);
    }
    if (F.RenderGraphParticleReactive.IsValid()) {
        Impl->ParticleReactiveState = Impl->Graph.GetFinalTextureState(F.RenderGraphParticleReactive);
    }
    if (RenderGraphPrepassDepth.IsValid()) {
        Impl->PrepassDepthState = Impl->Graph.GetFinalTextureState(RenderGraphPrepassDepth);
    }
    for (u32 Index = 0; Index < 2u; ++Index) {
        if (RenderGraphScreenOcclusion[Index].IsValid()) {
            Impl->ScreenOcclusionStates[Index] = Impl->Graph.GetFinalTextureState(RenderGraphScreenOcclusion[Index]);
        }
    }
    if (RenderGraphDofColor.IsValid()) {
        Impl->DofColorState = Impl->Graph.GetFinalTextureState(RenderGraphDofColor);
    }
    if (RenderGraphMotionBlurColor.IsValid()) {
        Impl->MotionBlurColorState = Impl->Graph.GetFinalTextureState(RenderGraphMotionBlurColor);
    }
    Impl->StoreBloomChainStates(Impl->BloomChain, F.BloomFrame);
    Impl->StoreBloomChainStates(Impl->DiffusionChain, F.DiffusionFrame);
    Impl->StoreReflectionProbeStates(F);

    if (!Impl->RhiDevice.EndFrame(Command)) {
        return false;
    }

    if (DoCapture) {
        Impl->RhiDevice.WaitIdle();
        Impl->LastFrameCaptured = true;
    } else {
        Impl->LastFrameCaptured = false;
    }

    Impl->LastStats.GpuFrameTimeMs = Impl->RhiDevice.GetLastGpuFrameTimeMs();
    ++Impl->RenderedFrames;
    return true;
}

bool Renderer::CaptureOffscreenImage(ImageRgba8& OutImage) {
    OutImage = ImageRgba8{};
    if (!IsInitialized()) {
        return false;
    }

    if (!Impl->LastFrameCaptured) {
        if (!RenderFrame(true)) {
            return false;
        }
    }

    const usize ByteCount = static_cast<usize>(Impl->TargetWidth) * static_cast<usize>(Impl->TargetHeight) * 4ULL;
    OutImage.Width = Impl->TargetWidth;
    OutImage.Height = Impl->TargetHeight;
    OutImage.Pixels.resize(ByteCount);

    if (!Impl->RhiDevice.ReadbackBufferData(Impl->ReadbackBuffer, OutImage.Pixels.data(), ByteCount)) {
        OutImage = ImageRgba8{};
        return false;
    }
    return OutImage.IsValid();
}

u32 Renderer::GetTargetWidth() const noexcept {
    return Impl ? Impl->TargetWidth : 0u;
}

u32 Renderer::GetTargetHeight() const noexcept {
    return Impl ? Impl->TargetHeight : 0u;
}

const RenderFrameStats& Renderer::GetLastFrameStats() const noexcept {
    return Impl->LastStats;
}

rhi::Device& Renderer::GetDevice() noexcept {
    return Impl->RhiDevice;
}

const rhi::Device& Renderer::GetDevice() const noexcept {
    return Impl->RhiDevice;
}

const RenderGraph& Renderer::GetLastRenderGraph() const noexcept {
    return Impl->Graph;
}

std::string Renderer::GetShaderDirectory() const {
    return Impl->ShaderEnvironment.ShaderDirectory.string();
}

ShaderReloadResult Renderer::ReloadShaders() {
    ShaderReloadResult Result{};
    if (!Impl->Initialized) {
        Result.Diagnostics = "renderer is not initialized";
        return Result;
    }
    ++Impl->ShaderReloadAttempts;

    RendererShaders FreshShaders;
    RendererPipelines FreshPipelines;
    bool Ok = Impl->PipelineRecipes.CompileShaders(
        Impl->RhiDevice,
        Impl->Compiler,
        Impl->ShaderEnvironment,
        FreshShaders,
        &Result.Diagnostics
    );
    if (Ok) {
        Ok = Impl->PipelineRecipes
                 .CreatePipelines(Impl->RhiDevice, FreshShaders, FreshPipelines, &Impl->Pipelines, &Result.Diagnostics);
    }
    if (!Ok) {
        Impl->PipelineRecipes.DestroyPipelines(Impl->RhiDevice, FreshPipelines);
        Impl->PipelineRecipes.DestroyShaders(Impl->RhiDevice, FreshShaders);
        Impl->LastShaderReloadOk = false;
        Impl->LastShaderReloadDiagnostics = Result.Diagnostics;
        PLANA_LOG_WARN("Renderer", "Shader Hot Reload failed; keeping the previous shaders");
        return Result;
    }

    Impl->PipelineRecipes.DestroyPipelines(Impl->RhiDevice, Impl->Pipelines);
    Impl->PipelineRecipes.DestroyShaders(Impl->RhiDevice, Impl->Shaders);
    Impl->Shaders = FreshShaders;
    Impl->Pipelines = FreshPipelines;
    ++Impl->ShaderReloadsApplied;
    Impl->LastShaderReloadOk = true;
    Impl->LastShaderReloadDiagnostics.clear();
    PLANA_LOG_INFO(
        "Renderer",
        "Shader Hot Reload applied ({} shaders)",
        Impl->PipelineRecipes.GetShaderRecipes().size()
    );
    Result.Success = true;
    return Result;
}

nlohmann::json Renderer::Inspect() const {
    return nlohmann::json{
        {"subsystem", "plana::render::Renderer"},
        {"initialized", Impl->Initialized},
        {"target_width", Impl->TargetWidth},
        {"target_height", Impl->TargetHeight},
        {"viewport_width", GetViewportWidth()},
        {"viewport_height", GetViewportHeight()},
        {"viewport_composition_mode", Impl->ViewportCompositionMode},
        {"use_pbr_pipeline", Impl->ActiveScene.UsePbrPipeline},
        {"rendered_frames", Impl->RenderedFrames},
        {"camera_cuts", Impl->CameraCuts},
        {"demo_scene",
         Impl->Config.DemoScene == DemoSceneKind::Triangle
             ? "Triangle"
             : (Impl->Config.DemoScene == DemoSceneKind::RotatingCube ? "RotatingCube" : "WorldScene")},
        {"csm_splits_view_z", Impl->LastCascadeSplits},
        {"shadow_map_resolution", Impl->ShadowMapResolution},
        {"ibl_baked", !Impl->IblDirty && Impl->BrdfLutBaked},
        // Physical light units (ARCHITECTURE 3.3): lights arrive pre-exposed by camera_ev100; auto-exposure then
        // adjusts within [min, max] compensation stops on top of it (+ = brighter).
        {"exposure",
         {
             {"camera_ev100", Impl->ActiveScene.PostProcess.CameraExposureEv100},
             {"compensation_ev", Impl->ActiveScene.PostProcess.ExposureCompensationEv},
             {"auto_exposure_enabled", Impl->ActiveScene.PostProcess.AutoExposureEnabled},
             {"auto_min_compensation_ev", Impl->ActiveScene.PostProcess.AutoExposureMinCompensationEv},
             {"auto_max_compensation_ev", Impl->ActiveScene.PostProcess.AutoExposureMaxCompensationEv},
             {"sun_pre_exposed", Impl->ActiveScene.Environment.SunIntensity},
             {"sky_pre_exposed", Impl->ActiveScene.Environment.IblIntensity},
             {"tone_mapper", static_cast<u32>(Impl->ActiveScene.PostProcess.ToneMapper)},
             {"tony_lut_loaded", Impl->TonyLutBindless != rhi::Device::InvalidBindlessIndex},
         }},
        {"local_lights",
         {
             {"light_count", Impl->LastStats.LocalLights},
             {"toon_key_light_index",
              Impl->LastToonKeyLightIndex == 0xFFFFFFFFu ? -1 : static_cast<i64>(Impl->LastToonKeyLightIndex)},
             {"cluster_grid", {Impl->ClusterGrid.TilesX, Impl->ClusterGrid.TilesY, Impl->ClusterGrid.Slices}},
             {"non_empty_clusters", Impl->LastStats.LightClustersNonEmpty},
             {"max_lights_per_cluster", Impl->LastStats.MaxLightsPerCluster},
             {"avg_lights_per_non_empty_cluster", Impl->LastStats.AverageLightsPerCluster},
             {"dropped_cluster_entries", Impl->LastClusterStats.DroppedIndices},
             {"shadow_atlas_tiles", Impl->LastStats.LocalShadowTiles},
             {"shadow_atlas_resolution", Impl->LocalShadowAtlasResolution},
             {"shadow_tile_sizes",
              [this]() {
                  nlohmann::json Sizes = nlohmann::json::array();
                  for (const ImplState::LocalShadowView& View : Impl->LocalShadowViews) {
                      Sizes.push_back(View.Size);
                  }
                  return Sizes;
              }()},
         }},
        {"volumetrics",
         {
             {"enabled", Impl->FogActive},
             {"froxel_grid", {Impl->CpuFogParams.GridX, Impl->CpuFogParams.GridY, Impl->CpuFogParams.GridZ}},
             {"froxels", Impl->LastStats.VolumetricFroxels},
             {"beams", Impl->LastStats.VolumetricBeams},
             {"spot_beams_enabled", Impl->ActiveScene.Volumetrics.SpotBeamsEnabled},
             {"beam_method", SpotBeamMethodName(Impl->ActiveScene.Volumetrics.BeamMethod)},
             {"temporal_history", Impl->CpuFogParams.LightScales.w > 0.5f},
             {"stable_froxels", (Impl->CpuFogParams.Flags & FogFlagStableFroxels) != 0u},
             {"max_distance_m", Impl->CpuFogParams.DepthParams.y},
         }},
        {"shader_hot_reload",
         {
             {"shader_dir", Impl->ShaderEnvironment.ShaderDirectory.generic_string()},
             {"attempts", Impl->ShaderReloadAttempts},
             {"applied", Impl->ShaderReloadsApplied},
             {"last_result", Impl->ShaderReloadAttempts == 0 ? "none" : (Impl->LastShaderReloadOk ? "ok" : "failed")},
             {"last_diagnostics", Impl->LastShaderReloadDiagnostics},
             {"shader_recipes", Impl->PipelineRecipes.GetShaderRecipes().size()},
             {"pipeline_recipes", Impl->PipelineRecipes.GetPipelineRecipes().size()},
         }},
        {"last_frame_stats",
         {
             {"draw_calls", Impl->LastStats.DrawCalls},
             {"instances_submitted", Impl->LastStats.InstancesSubmitted},
             {"indirect_draw_max_count", Impl->LastStats.IndirectDrawMaxCount},
             {"shadow_cascades_rendered", Impl->LastStats.ShadowCascadesRendered},
             {"triangles_submitted", Impl->LastStats.TrianglesSubmitted},
             {"debug_lines_submitted", Impl->LastStats.DebugLinesSubmitted},
             {"overlay_draw_calls", Impl->LastStats.OverlayDrawCalls},
             {"uploaded_asset_bytes", Impl->LastStats.UploadedAssetBytes},
             {"gpu_frame_time_ms", Impl->RhiDevice.GetLastGpuFrameTimeMs()},
             {"toon_instances", Impl->LastStats.ToonInstances},
             {"outline_instances", Impl->LastStats.OutlineInstances},
             {"hair_stencil_instances", Impl->LastStats.HairStencilInstances},
             {"see_through_draws", Impl->LastStats.SeeThroughDraws},
             {"bloom_mips_rendered", Impl->LastStats.BloomMipsRendered},
             {"bloom_diffusion_mips_rendered", Impl->LastStats.BloomDiffusionMipsRendered},
             {"depth_prepass_rendered", Impl->LastStats.DepthPrepassRendered},
             {"screen_occlusion_rendered", Impl->LastStats.ScreenOcclusionRendered},
             {"depth_of_field_rendered", Impl->LastStats.DepthOfFieldRendered},
             {"motion_blur_rendered", Impl->LastStats.MotionBlurRendered},
             {"color_grading_applied", Impl->LastStats.ColorGradingApplied},
             {"local_lights", Impl->LastStats.LocalLights},
             {"local_shadow_tiles", Impl->LastStats.LocalShadowTiles},
             {"volumetric_froxels", Impl->LastStats.VolumetricFroxels},
             {"volumetric_beams", Impl->LastStats.VolumetricBeams},
             {"particles", Impl->LastStats.Particles},
             {"particle_emitters", Impl->LastStats.ParticleEmitters},
             {"reflection_probes", Impl->LastStats.ReflectionProbes},
             {"reflection_probe_captured", Impl->LastStats.ReflectionProbeCaptured},
             {"reflection_probe_captures", Impl->LastStats.ReflectionProbeCaptures},
             {"occlusion_culling_ran", Impl->LastStats.OcclusionCullingRan},
             {"occlusion_culled_instances", Impl->LastStats.OcclusionCulledInstances},
             {"occlusion_late_instances", Impl->LastStats.OcclusionLateInstances},
         }},
        {"toon",
         {
             {"ramp_atlas_revision", Impl->UploadedToonRampRevision},
             {"ramp_atlas_bindless", Impl->ToonRampAtlasBindless},
             {"matcap_bindless", Impl->ToonMatCapBindless},
             {"prepass_target_valid", Impl->PrepassDepth.IsValid()},
             {"color_lut_size", Impl->UploadedLutSize},
             {"bloom_mip_capacity", Impl->BloomChain.MipCount},
         }},
        {"gpu_asset_cache", Impl->AssetCache.Inspect()},
        {"shader_compiler", Impl->Compiler.Inspect()},
        {"lit_cube_vs_reflection", Impl->Shaders.CubeVsReflection.ToJson()},
        {"lit_cube_fs_reflection", Impl->Shaders.CubeFsReflection.ToJson()},
        {"render_graph", Impl->Graph.Inspect()},
        {"rhi_device", Impl->RhiDevice.Inspect()},
    };
}

}  // namespace plana::render
