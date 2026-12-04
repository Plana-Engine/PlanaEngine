#include "plana/render/Renderer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <nlohmann/json.hpp>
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
#include "plana/render/ProceduralGeometry.h"
#include "plana/render/ShaderInterop.h"
#include "plana/render/ToneMapLut.h"
#include "plana/rhi/ShaderCompiler.h"

namespace plana::render {

namespace {

// GpuInstanceData::Flags carries an override shading model in InstanceOverrideModelMask bits. A new shading model
// past the mask needs more bits there (and in PbrCommon.slang) before it can be overridden per instance.
static_assert(static_cast<u32>(asset::ShadingModelId::Toon) <= interop::InstanceOverrideModelMask);
static_assert(static_cast<u32>(RenderShadingModelOverride::Toon) - 1u <= interop::InstanceOverrideModelMask);

// Debug views that show data rather than the lit image (every view except Lit and the tinted CsmCascades).
bool IsRawDebugView(u32 DebugViewMode) noexcept {
    return DebugViewMode != interop::DebugViewLit && DebugViewMode != interop::DebugViewCsmCascades;
}

// GpuFogParams.Flags bits above the beam method (keep in sync with Volumetrics.slang).
constexpr u32 FogFlagStableFroxels = 1u << 2u;
constexpr u32 FogFlagXyJitter = 1u << 3u;
// StableFroxels: a frame whose lights' fog in-scatter changed by more than this fraction drops the froxel history.
// Smooth fades and sweeps stay well below it per frame and keep the temporal accumulation.
constexpr f32 FogLightResetThreshold = 0.1f;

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
    core::Mat4 CamRelModel{1.0f};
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
    f32 CameraDepthSq = 0.0f;
    u64 TieKey = 0;
};

[[nodiscard]] bool IsSphereInCpuFrustum(const std::array<core::Vec4, 6>& Planes, const core::Vec4& Sphere) noexcept {
    for (const core::Vec4& Plane : Planes) {
        const f32 SignedDist = Plane.x * Sphere.x + Plane.y * Sphere.y + Plane.z * Sphere.z + Plane.w;
        if (SignedDist < -Sphere.w) {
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

u32 PackDrawFlags(bool UseBindlessChecker, const core::Vec2& UvScale) noexcept {
    u32 Result = UseBindlessChecker ? 3u : 0u;
    const bool DefaultUv = (std::abs(UvScale.x - 1.0f) < 1e-4f) && (std::abs(UvScale.y - 1.0f) < 1e-4f);
    if (!DefaultUv) {
        const auto Quantize = [](f32 Val) -> u32 {
            const f32 Scaled = std::clamp(Val * 16.0f, 1.0f, 4095.0f);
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
    const CameraData& Cam,
    const core::Vec3& SafeSunDirection,
    const RenderEnvironmentSettings& Env,
    u32 ShadowResolution,
    u32& OutCascadeCount,
    core::Vec4& OutSplits,
    std::array<core::Mat4, 4>& OutMatrices
) noexcept {
    OutCascadeCount = std::clamp(Env.ShadowCascadeCount, 1u, 4u);
    const f32 NearDist = std::max(0.05f, Cam.NearPlane);
    const f32 MaxDist = std::min(Cam.FarPlane, std::max(Env.ShadowMaxDistance, NearDist + 4.0f));
    constexpr f32 Lambda = 0.65f;

    std::array<f32, 4> Splits{MaxDist, MaxDist, MaxDist, MaxDist};
    for (u32 Idx = 0; Idx < OutCascadeCount; ++Idx) {
        const f32 Ratio = static_cast<f32>(Idx + 1u) / static_cast<f32>(OutCascadeCount);
        const f32 LogSplit = NearDist * std::pow(MaxDist / NearDist, Ratio);
        const f32 UniSplit = NearDist + (MaxDist - NearDist) * Ratio;
        Splits[Idx] = UniSplit + (LogSplit - UniSplit) * Lambda;
    }
    OutSplits = core::Vec4{Splits[0], Splits[1], Splits[2], Splits[3]};

    const core::Vec3 Fwd = glm::normalize(Cam.Forward);
    const f32 TanHalfY = std::tan(Cam.FovYRadians * 0.5f);
    const f32 TanHalfX = TanHalfY * std::max(0.1f, Cam.AspectRatio);
    const f32 CornerDiagonalRatio = std::sqrt(1.0f + TanHalfX * TanHalfX + TanHalfY * TanHalfY);
    const f32 TanSqSum = TanHalfX * TanHalfX + TanHalfY * TanHalfY;

    const core::Vec3 LightUp =
        (std::abs(SafeSunDirection.y) < 0.98f) ? core::Vec3{0.0f, 1.0f, 0.0f} : core::Vec3{0.0f, 0.0f, 1.0f};
    const core::Mat4 LightBasis = glm::lookAtRH(SafeSunDirection, core::Vec3{0.0f, 0.0f, 0.0f}, LightUp);
    const glm::dmat3 LightRotD(LightBasis);
    const glm::dvec3 CamOriginD(Cam.WorldOrigin.X, Cam.WorldOrigin.Y, Cam.WorldOrigin.Z);
    const glm::dvec3 LightCamOriginD = LightRotD * CamOriginD;
    const f64 AnchoredLightZ = std::floor(LightCamOriginD.z / 64.0 + 0.5) * 64.0;
    const f32 HalfDepth = MaxDist + 160.0f;

    f32 PrevSplit = NearDist;
    for (u32 CascadeIdx = 0; CascadeIdx < OutCascadeCount; ++CascadeIdx) {
        const f32 CurrSplit = Splits[CascadeIdx];
        // PbrLit selects cascades by radial ViewDist = length(CamRelPos), so pull SliceNear back
        // by CornerDiagonalRatio to cover off-axis frustum corners cleanly.
        const f32 SliceNear = std::min(PrevSplit / CornerDiagonalRatio, CurrSplit * 0.95f);
        const f32 SliceFar = CurrSplit;
        const f32 NearR2 = SliceNear * SliceNear * TanSqSum;
        const f32 FarR2 = SliceFar * SliceFar * TanSqSum;

        // Rotation- and translation-invariant frustum slice circumsphere in view space.
        const f32 SpanZ = std::max(SliceFar - SliceNear, 1e-3f);
        const f32 ZCenter =
            std::clamp(0.5f * (SliceNear + SliceFar) + (FarR2 - NearR2) / (2.0f * SpanZ), SliceNear, SliceFar);
        const f32 DistNearSq = (ZCenter - SliceNear) * (ZCenter - SliceNear) + NearR2;
        const f32 DistFarSq = (SliceFar - ZCenter) * (SliceFar - ZCenter) + FarR2;
        f32 Radius = std::max(0.5f, std::sqrt(std::max(DistNearSq, DistFarSq)));
        Radius = std::ceil(Radius * 16.0f) / 16.0f;

        // Snap cascade center in 64-bit world light space to exact shadow texel increments while
        // keeping light-space Z locked to CamOriginD so camera rotation causes zero shadow swim.
        const glm::dvec3 SliceWorldCenterD = CamOriginD + glm::dvec3(Fwd) * static_cast<f64>(ZCenter);
        const glm::dvec3 LightSliceCenterD = LightRotD * SliceWorldCenterD;
        const f64 WorldUnitsPerTexel =
            (2.0 * static_cast<f64>(Radius)) / static_cast<f64>(std::max(1u, ShadowResolution));

        const glm::dvec3 SnappedLightCenterD{
            std::floor(LightSliceCenterD.x / WorldUnitsPerTexel + 0.5) * WorldUnitsPerTexel,
            std::floor(LightSliceCenterD.y / WorldUnitsPerTexel + 0.5) * WorldUnitsPerTexel,
            AnchoredLightZ,
        };
        const core::Vec3 CamRelLightCenter{SnappedLightCenterD - LightCamOriginD};

        core::Mat4 LightView = LightBasis;
        LightView[3] = core::Vec4{-CamRelLightCenter.x, -CamRelLightCenter.y, -CamRelLightCenter.z, 1.0f};
        const core::Mat4 LightProj = glm::orthoRH_ZO(-Radius, Radius, -Radius, Radius, -HalfDepth, HalfDepth);

        OutMatrices[CascadeIdx] = LightProj * LightView;
        PrevSplit = CurrSplit;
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
                rhi::BufferDesc{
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

struct Renderer::ImplState {
    static constexpr u32 FrameRingSlots = 2;
    static constexpr u32 MaxShadowCascades = 4;
    static constexpr u32 MaxBloomMips = 6;
    static constexpr u32 ToonRampAtlasWidth = 256;
    static constexpr u32 ToonMatCapDim = 128;
    static constexpr usize InitialMaxDebugLineVertices = 16384;
    static constexpr usize InitialMaxInstances = 4096;
    static constexpr usize InitialOverlayVertices = 16384;
    static constexpr usize InitialOverlayIndices = 32768;
    static constexpr u32 SkyCubeDim = 128;
    static constexpr u32 SkyCubeMips = 4;
    static constexpr u32 IrradianceCubeDim = 32;
    static constexpr u32 PrefilterCubeDim = 64;
    static constexpr u32 PrefilterCubeMips = 5;
    static constexpr u32 BrdfLutDim = 128;

    RendererConfig Config{};
    asset::AssetManager* Assets = nullptr;
    rhi::Device RhiDevice;
    rhi::ShaderCompiler Compiler;
    // Shader + pipeline recipes (RendererPipelines.h) and what they produced.
    PipelineRegistry PipelineRecipes;
    ShaderCompileEnv ShaderEnv;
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
    rhi::TextureHandle LdrPostTemp{};
    rhi::TextureHandle SelectionMaskTex{};
    std::array<rhi::TextureHandle, 2> TaaHistory{};
    std::array<rhi::ResourceState, 2> TaaHistoryStates{
        rhi::ResourceState::Undefined,
        rhi::ResourceState::Undefined,
    };
    rhi::ResourceState ViewportColorState = rhi::ResourceState::Undefined;
    rhi::ResourceState ViewportDepthState = rhi::ResourceState::Undefined;
    rhi::ResourceState HdrColorState = rhi::ResourceState::Undefined;
    rhi::ResourceState VelocityState = rhi::ResourceState::Undefined;
    rhi::ResourceState LdrTempState = rhi::ResourceState::Undefined;
    rhi::ResourceState SelectionMaskState = rhi::ResourceState::Undefined;
    rhi::ResourceState ShadowArrayState = rhi::ResourceState::Undefined;
    u32 ViewportColorBindless = rhi::Device::InvalidBindlessIndex;
    u32 HdrSceneBindless = rhi::Device::InvalidBindlessIndex;
    u32 VelocityBindless = rhi::Device::InvalidBindlessIndex;
    u32 LdrPostTempBindless = rhi::Device::InvalidBindlessIndex;
    u32 SelectionMaskBindless = rhi::Device::InvalidBindlessIndex;
    std::array<u32, 2> TaaHistoryBindless{
        rhi::Device::InvalidBindlessIndex,
        rhi::Device::InvalidBindlessIndex,
    };
    bool TaaHistoryValid = false;

    // Depth/stencil prepass (Toon rim / bangs shadow / eye see-through), Bokeh DoF, bloom chain
    rhi::TextureHandle PrepassDepth{};
    rhi::TextureHandle DofColor{};
    std::array<rhi::TextureHandle, MaxBloomMips> BloomDown{};
    std::array<rhi::TextureHandle, MaxBloomMips> BloomUp{};
    rhi::ResourceState PrepassDepthState = rhi::ResourceState::Undefined;
    rhi::ResourceState DofColorState = rhi::ResourceState::Undefined;
    // Screen-space AO + sun contact shadows (ScreenOcclusion.slang): raw noisy result and the denoised one the
    // forward pass samples.
    std::array<rhi::TextureHandle, 2> ScreenOcclusion{};
    std::array<rhi::ResourceState, 2> ScreenOcclusionStates{};
    std::array<u32, 2> ScreenOcclusionBindless{
        rhi::Device::InvalidBindlessIndex,
        rhi::Device::InvalidBindlessIndex,
    };
    std::array<rhi::ResourceState, MaxBloomMips> BloomDownStates{};
    std::array<rhi::ResourceState, MaxBloomMips> BloomUpStates{};
    u32 PrepassDepthBindless = rhi::Device::InvalidBindlessIndex;
    u32 DofColorBindless = rhi::Device::InvalidBindlessIndex;
    u32 SceneDepthBindless = rhi::Device::InvalidBindlessIndex;
    u32 ViewportDepthBindless = rhi::Device::InvalidBindlessIndex;
    std::array<u32, MaxBloomMips> BloomDownBindless{
        rhi::Device::InvalidBindlessIndex,
        rhi::Device::InvalidBindlessIndex,
        rhi::Device::InvalidBindlessIndex,
        rhi::Device::InvalidBindlessIndex,
        rhi::Device::InvalidBindlessIndex,
        rhi::Device::InvalidBindlessIndex,
    };
    std::array<u32, MaxBloomMips> BloomUpBindless{
        rhi::Device::InvalidBindlessIndex,
        rhi::Device::InvalidBindlessIndex,
        rhi::Device::InvalidBindlessIndex,
        rhi::Device::InvalidBindlessIndex,
        rhi::Device::InvalidBindlessIndex,
        rhi::Device::InvalidBindlessIndex,
    };
    std::array<core::Vec2, MaxBloomMips> BloomMipSize{};
    u32 BloomMipCount = 0;

    // Scene-wide Toon look textures (ramp LUT atlas, procedural MatCap) and color-grading LUT
    rhi::TextureHandle ToonRampAtlasTex{};
    rhi::TextureHandle ToonMatCapTex{};
    rhi::TextureHandle ColorLutTex{};
    u32 ToonRampAtlasBindless = rhi::Device::InvalidBindlessIndex;
    u32 ToonMatCapBindless = rhi::Device::InvalidBindlessIndex;
    u32 ColorLutBindless = rhi::Device::InvalidBindlessIndex;
    u64 UploadedToonRampRevision = 0;
    u64 UploadedLutRevision = 0;
    u32 UploadedLutSize = 0;
    // Tony McMapface display-transform LUT (RGBA16F strip), loaded once from the shader directory.
    rhi::TextureHandle TonyLutTex{};
    u32 TonyLutBindless = rhi::Device::InvalidBindlessIndex;
    bool TonyLutAttempted = false;

    // CSM Shadow Array
    u32 ShadowMapResolution = 1024;
    rhi::TextureHandle ShadowArrayTex{};
    u32 ShadowArrayBindless = rhi::Device::InvalidBindlessIndex;

    // Split-Sum IBL Environment Textures
    rhi::TextureHandle SkyCubeTex{};
    rhi::TextureHandle IrradianceCubeTex{};
    rhi::TextureHandle PrefilteredCubeTex{};
    rhi::TextureHandle BrdfLutTex{};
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

    // Samplers
    rhi::SamplerHandle NearestRepeatSampler{};
    rhi::SamplerHandle MaterialAnisoSampler{};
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

    // Spot light shadow atlas (LocalShadowAtlas.h): one depth tile per shadowed spot, rendered every frame.
    struct LocalShadowView {
        core::Mat4 ViewProj{1.0f};
        u32 X = 0;
        u32 Y = 0;
        u32 Size = 0;
    };
    rhi::TextureHandle LocalShadowAtlasTex{};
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
    std::vector<LocalShadowCandidate> BeamCandidates;
    u32 FogCurrIdx = 0;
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
    core::WorldPos64 PrevCameraOrigin{0.0, 1.6, 3.6};
    core::Mat4 PrevUnjitteredViewProj{1.0f};
    bool HasPrevCamera = false;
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
        HasPrevCamera = false;
        TaaHistoryValid = false;
        FogHistoryValid = false;
        ExposureInitialized = false;
        TemporalSequenceStart = RenderedFrames;
    }

    OverlayDrawList PendingOverlay{};
    std::vector<OverlayDrawCmd> ActiveOverlayCommands;
    u32 ActiveOverlayDisplayW = 0;
    u32 ActiveOverlayDisplayH = 0;
    RenderScene ActiveScene{};
    RenderFrameStats LastStats{};
    std::array<f32, 4> LastCascadeSplits{12.0f, 28.0f, 55.0f, 85.0f};
    u64 RenderedFrames = 0;
    bool LastFrameCaptured = false;
    bool Initialized = false;

    void UnregisterAndDestroyTex(rhi::TextureHandle& Tex, u32& BindlessSlot) {
        if (BindlessSlot != rhi::Device::InvalidBindlessIndex) {
            RhiDevice.UnregisterBindlessTexture(BindlessSlot);
            BindlessSlot = rhi::Device::InvalidBindlessIndex;
        }
        if (Tex.IsValid()) {
            RhiDevice.DestroyTexture(Tex);
            Tex = {};
        }
    }

    // Replaces a small immutable RGBA8 LUT-style texture, keeping its Bindless slot stable.
    bool ReplaceLutTexture(
        rhi::TextureHandle& Tex,
        u32& BindlessSlot,
        u32 Width,
        u32 Height,
        const std::vector<u8>& PixelsRgba8,
        const char* DebugName
    ) {
        if (PixelsRgba8.size() != static_cast<usize>(Width) * Height * 4ULL || Width == 0u || Height == 0u) {
            return false;
        }
        const rhi::TextureHandle NewTex = RhiDevice.CreateTexture(
            rhi::TextureDesc{
                .Width = Width,
                .Height = Height,
                .PixelFormat = rhi::Format::RGBA8Unorm,
                .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst,
                .DebugName = DebugName,
            }
        );
        if (!NewTex.IsValid() ||
            !RhiDevice
                 .UploadTextureData(NewTex, PixelsRgba8.data(), PixelsRgba8.size(), rhi::ResourceState::ShaderRead)) {
            if (NewTex.IsValid()) {
                RhiDevice.DestroyTexture(NewTex);
            }
            return false;
        }
        if (BindlessSlot == rhi::Device::InvalidBindlessIndex) {
            BindlessSlot = RhiDevice.RegisterBindlessTexture(NewTex, LinearClampSampler);
        } else {
            RhiDevice.UpdateBindlessTexture(BindlessSlot, NewTex, LinearClampSampler);
        }
        if (Tex.IsValid()) {
            RhiDevice.DestroyTexture(Tex);
        }
        Tex = NewTex;
        return BindlessSlot != rhi::Device::InvalidBindlessIndex;
    }

    // Bakes the multi-layer Toon ramp LUT atlas (one row per asset::MaterialPartRole): RGB = tint
    // multiplier (deep shadow -> shadow -> lit), A = lit weight.
    void UpdateToonRampAtlas(const RenderToonSettings& Toon) {
        if (ToonRampAtlasTex.IsValid() && UploadedToonRampRevision == Toon.RampRevision) {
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
            const RenderToonRampRow& Cfg = Toon.RampRows[Row];
            const f32 Soft = std::max(Cfg.ShadowSoftness, 1e-3f);
            const f32 DeepSoft = std::max(Cfg.DeepShadowSoftness, 1e-3f);
            for (u32 Px = 0; Px < ToonRampAtlasWidth; ++Px) {
                const f32 U = (static_cast<f32>(Px) + 0.5f) / static_cast<f32>(ToonRampAtlasWidth);
                const f32 Lit = SmoothStep(Cfg.ShadowThreshold - Soft, Cfg.ShadowThreshold + Soft, U);
                const f32 Deep = SmoothStep(Cfg.DeepShadowThreshold - DeepSoft, Cfg.DeepShadowThreshold + DeepSoft, U);
                const core::Vec3 ShadowMix = glm::mix(Cfg.DeepShadowTint, Cfg.ShadowTint, Deep);
                const core::Vec3 Tint = glm::mix(ShadowMix, core::Vec3{1.0f, 1.0f, 1.0f}, Lit);
                const usize Base = (static_cast<usize>(Row) * ToonRampAtlasWidth + Px) * 4ULL;
                Pixels[Base + 0] = ToByte(Tint.x);
                Pixels[Base + 1] = ToByte(Tint.y);
                Pixels[Base + 2] = ToByte(Tint.z);
                Pixels[Base + 3] = ToByte(Lit);
            }
        }
        if (ReplaceLutTexture(
                ToonRampAtlasTex,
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
        if (ToonMatCapTex.IsValid()) {
            return;
        }
        const core::Vec3 KeyLight = glm::normalize(core::Vec3{-0.45f, 0.55f, 0.70f});
        std::vector<u8> Pixels(static_cast<usize>(ToonMatCapDim) * ToonMatCapDim * 4ULL, 255u);
        for (u32 Py = 0; Py < ToonMatCapDim; ++Py) {
            for (u32 Px = 0; Px < ToonMatCapDim; ++Px) {
                const f32 Nx = ((static_cast<f32>(Px) + 0.5f) / static_cast<f32>(ToonMatCapDim)) * 2.0f - 1.0f;
                const f32 Ny = 1.0f - ((static_cast<f32>(Py) + 0.5f) / static_cast<f32>(ToonMatCapDim)) * 2.0f;
                const f32 RadiusSq = std::min(Nx * Nx + Ny * Ny, 1.0f);
                const core::Vec3 Normal{Nx, Ny, std::sqrt(1.0f - RadiusSq)};
                const f32 Diffuse = std::max(glm::dot(Normal, KeyLight), 0.0f);
                const core::Vec3 Reflected = glm::reflect(core::Vec3{0.0f, 0.0f, -1.0f}, Normal);
                const f32 Highlight = std::pow(std::max(glm::dot(Reflected, KeyLight), 0.0f), 24.0f);
                const f32 Fresnel = std::pow(1.0f - Normal.z, 3.0f);
                const f32 Value = std::clamp(0.16f + 0.34f * Diffuse + 0.55f * Highlight + 0.22f * Fresnel, 0.0f, 1.0f);
                const auto Byte = static_cast<u8>(std::lround(Value * 255.0f));
                const usize Base = (static_cast<usize>(Py) * ToonMatCapDim + Px) * 4ULL;
                Pixels[Base + 0] = Byte;
                Pixels[Base + 1] = Byte;
                Pixels[Base + 2] = Byte;
            }
        }
        (void)ReplaceLutTexture(
            ToonMatCapTex,
            ToonMatCapBindless,
            ToonMatCapDim,
            ToonMatCapDim,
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
        const std::filesystem::path LutPath = ShaderEnv.ShaderDirectory / TonyMcMapfaceLutFileName;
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
            const rhi::TextureHandle NewTex = RhiDevice.CreateTexture(
                rhi::TextureDesc{
                    .Width = Lut.Size * Lut.Size,
                    .Height = Lut.Size,
                    .PixelFormat = rhi::Format::RGBA16Float,
                    .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst,
                    .DebugName = "TonyMcMapfaceLutStrip",
                }
            );
            if (NewTex.IsValid() &&
                RhiDevice.UploadTextureData(
                    NewTex,
                    Strip.data(),
                    Strip.size() * sizeof(u16),
                    rhi::ResourceState::ShaderRead
                )) {
                TonyLutTex = NewTex;
                TonyLutBindless = RhiDevice.RegisterBindlessTexture(NewTex, LinearClampSampler);
                return;
            }
            if (NewTex.IsValid()) {
                RhiDevice.DestroyTexture(NewTex);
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
        if (ColorLutTex.IsValid() && UploadedLutRevision == Grading.LutRevision && UploadedLutSize == Grading.LutSize) {
            return;
        }
        if (ReplaceLutTexture(
                ColorLutTex,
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
        for (rhi::BufferHandle& Buf : DebugLineBuffers) {
            if (Buf.IsValid()) {
                RhiDevice.DestroyBuffer(Buf);
                Buf = {};
            }
            Buf = RhiDevice.CreateBuffer(
                rhi::BufferDesc{
                    .SizeBytes = NewCap * sizeof(DebugLineGpuVertex),
                    .Usage = rhi::BufferUsage::Vertex,
                    .Memory = rhi::MemoryUsage::CpuToGpu,
                    .DebugName = "DebugLineDynamicVB",
                }
            );
            if (!Buf.IsValid()) {
                return false;
            }
        }
        DebugLineVertexCapacity = NewCap;
        return true;
    }

    bool EnsureOverlayBufferCapacity(usize NeededVerts, usize NeededIndices) {
        if (NeededVerts <= OverlayVertexCapacity && NeededIndices <= OverlayIndexCapacity &&
            OverlayVertexBuffers[0].IsValid() && OverlayIndexBuffers[0].IsValid()) {
            return true;
        }
        PLANA_PROFILE_SCOPE("Renderer::EnsureOverlayBufferCapacity::Grow");

        if (OverlayVertexBuffers[0].IsValid() || OverlayIndexBuffers[0].IsValid()) {
            RhiDevice.WaitIdle();
        }
        const usize NewVertCap = std::max<usize>(NeededVerts * 2ULL, InitialOverlayVertices);
        const usize NewIdxCap = std::max<usize>(NeededIndices * 2ULL, InitialOverlayIndices);
        for (u32 Slot = 0; Slot < FrameRingSlots; ++Slot) {
            if (OverlayVertexBuffers[Slot].IsValid()) {
                RhiDevice.DestroyBuffer(OverlayVertexBuffers[Slot]);
            }
            if (OverlayIndexBuffers[Slot].IsValid()) {
                RhiDevice.DestroyBuffer(OverlayIndexBuffers[Slot]);
            }
            OverlayVertexBuffers[Slot] = RhiDevice.CreateBuffer(
                rhi::BufferDesc{
                    .SizeBytes = NewVertCap * sizeof(OverlayVertex),
                    .Usage = rhi::BufferUsage::Vertex,
                    .Memory = rhi::MemoryUsage::CpuToGpu,
                    .DebugName = "OverlayDynamicVB",
                }
            );
            OverlayIndexBuffers[Slot] = RhiDevice.CreateBuffer(
                rhi::BufferDesc{
                    .SizeBytes = NewIdxCap * sizeof(u32),
                    .Usage = rhi::BufferUsage::Index,
                    .Memory = rhi::MemoryUsage::CpuToGpu,
                    .DebugName = "OverlayDynamicIB",
                }
            );
            if (!OverlayVertexBuffers[Slot].IsValid() || !OverlayIndexBuffers[Slot].IsValid()) {
                return false;
            }
        }
        OverlayVertexCapacity = NewVertCap;
        OverlayIndexCapacity = NewIdxCap;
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
                rhi::BufferDesc{
                    .SizeBytes = NewCap * sizeof(GpuInstanceData),
                    .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
                    .Memory = rhi::MemoryUsage::CpuToGpu,
                    .DebugName = "PbrInstanceBuffer",
                }
            );
            IndirectBuffers[Slot] = RhiDevice.CreateBuffer(
                rhi::BufferDesc{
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
                rhi::BufferDesc{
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
                rhi::BufferDesc{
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
        if (LocalShadowAtlasTex.IsValid() && LocalShadowAtlasResolution == Resolution) {
            return true;
        }
        PLANA_PROFILE_SCOPE("Renderer::EnsureLocalShadowAtlas");
        if (LocalShadowAtlasTex.IsValid()) {
            RhiDevice.WaitIdle();
        }
        if (LocalShadowAtlasBindless != rhi::Device::InvalidBindlessIndex) {
            RhiDevice.UnregisterBindlessShadowArray(LocalShadowAtlasBindless);
            LocalShadowAtlasBindless = rhi::Device::InvalidBindlessIndex;
        }
        if (LocalShadowAtlasTex.IsValid()) {
            RhiDevice.DestroyTexture(LocalShadowAtlasTex);
            LocalShadowAtlasTex = {};
        }
        LocalShadowAtlasTex = RhiDevice.CreateTexture(
            rhi::TextureDesc{
                .Width = Resolution,
                .Height = Resolution,
                .MipLevels = 1,
                .ArrayLayers = 1,
                .Dimension = rhi::TextureDimension::Tex2DArray,
                .PixelFormat = rhi::Format::D32Float,
                .Usage = rhi::TextureUsage::DepthStencilAttachment | rhi::TextureUsage::Sampled,
                .DebugName = "LocalShadowAtlas",
            }
        );
        if (!LocalShadowAtlasTex.IsValid()) {
            LocalShadowAtlasResolution = 0;
            return false;
        }
        LocalShadowAtlasBindless = RhiDevice.RegisterBindlessShadowArray(LocalShadowAtlasTex, ShadowCompareSampler);
        LocalShadowAtlasResolution = Resolution;
        LocalShadowAtlasState = rhi::ResourceState::Undefined;
        return LocalShadowAtlasBindless != rhi::Device::InvalidBindlessIndex;
    }

    // True when light Index's bounding sphere (CpuLightSpheres, view space) can reach the view frustum.
    [[nodiscard]] bool IsLightSphereInFrustum(u32 Index, const CameraData& Cam) const {
        const f32 TanY = std::tan(Cam.FovYRadians * 0.5f);
        const f32 TanX = TanY * ((Cam.AspectRatio > 1.0e-4f) ? Cam.AspectRatio : 1.0f);
        const f32 SecX = std::sqrt(1.0f + (TanX * TanX));
        const f32 SecY = std::sqrt(1.0f + (TanY * TanY));
        const LightClusterSphere& Sphere = CpuLightSpheres[Index];
        const f32 Depth = -Sphere.ViewCenter.z;
        return !(
            Depth + Sphere.Radius < Cam.NearPlane || Depth - Sphere.Radius > Cam.FarPlane ||
            std::abs(Sphere.ViewCenter.x) - (TanX * Depth) > Sphere.Radius * SecX ||
            std::abs(Sphere.ViewCenter.y) - (TanY * Depth) > Sphere.Radius * SecY
        );
    }

    // Beam mode: picks the visible spot lights with VolumetricScale > 0 that get a ray-marched beam this frame
    // (by range / distance, up to BeamMaxLights), marks them as type 2 so the froxels skip them, and lists them in
    // CpuFogParams.
    void MarkBeamLights(const CameraData& Cam) {
        CpuFogParams.BeamCount = 0;
        const RenderVolumetricSettings& Fog = ActiveScene.Volumetrics;
        if (!Fog.Enabled || !Fog.SpotBeamRaymarch || Fog.BeamMaxLights == 0u) {
            return;
        }
        const std::vector<RenderLocalLight>& Lights = ActiveScene.LocalLights;
        BeamCandidates.clear();
        for (u32 Index = 0; Index < static_cast<u32>(Lights.size()); ++Index) {
            const RenderLocalLight& Light = Lights[Index];
            if (Light.Type != RenderLocalLightType::Spot || Light.VolumetricScale <= 0.0f ||
                !IsLightSphereInFrustum(Index, Cam)) {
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
                rhi::BufferDesc{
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
        for (u32 Idx = 0; Idx < 2u; ++Idx) {
            ReleaseBuffer(FogScatter[Idx], FogScatterBindless[Idx]);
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
    bool PrepareVolumetrics(const CameraData& Cam, u32 RingSlot, u32 ViewW, u32 ViewH) {
        FogActive = false;
        const RenderVolumetricSettings& Fog = ActiveScene.Volumetrics;
        if (!Fog.Enabled || IsRawDebugView(ActiveScene.PostProcess.DebugViewMode)) {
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
        const f32 Near = std::max(Cam.NearPlane, 0.05f);
        const f32 Far = std::max(std::min(Fog.MaxDistanceM, Cam.FarPlane), Near * 2.0f);
        const f32 LogRatio = std::log(Far / Near);
        const core::Vec4 DepthParams{Near, Far, LogRatio, 1.0f / LogRatio};
        const bool SameLayout =
            FogHistoryGrid == std::array<u32, 3>{GridX, GridY, GridZ} && FogHistoryDepthParams == DepthParams;
        bool HistoryValid = FogHistoryValid && SameLayout && HasPrevCamera && Fog.TemporalBlend > 0.0f;
        // StableFroxels: a light switched, flashed or dimmed this frame (a stage cue) drops the history outright.
        // The neighborhood clamp alone leaves a tail where the beam's spatial gradient widens the clamp box.
        const f32 LightChange = FogLightChange(Fog);
        if (Fog.StableFroxels && LightChange > FogLightResetThreshold) {
            HistoryValid = false;
        }

        const glm::dvec3 OriginDelta(
            Cam.WorldOrigin.X - PrevCameraOrigin.X,
            Cam.WorldOrigin.Y - PrevCameraOrigin.Y,
            Cam.WorldOrigin.Z - PrevCameraOrigin.Z
        );
        const u32 JitterIdx = static_cast<u32>((TemporalFrame() % 16ULL) + 1ULL);
        CpuFogParams.ViewToCameraRelative = glm::inverse(Cam.ComputeCameraRelativeView());
        CpuFogParams.PrevViewProjFromCurrent =
            PrevUnjitteredViewProj * glm::translate(core::Mat4{1.0f}, core::Vec3(OriginDelta));
        CpuFogParams.GridX = GridX;
        CpuFogParams.GridY = GridY;
        CpuFogParams.GridZ = GridZ;
        CpuFogParams.TilePixels = Tile;
        CpuFogParams.DepthParams = DepthParams;
        CpuFogParams.AlbedoAndDensity = core::Vec4{Fog.Albedo, Fog.Density};
        CpuFogParams.HeightFog = core::Vec4{
            Fog.HeightDensity,
            static_cast<f32>(Fog.HeightBaseY - Cam.WorldOrigin.Y),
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
            core::Vec4{Fog.AmbientRadiance, (Fog.TemporalBlend > 0.0f) ? HaltonSequence(JitterIdx, 2u) : 0.5f};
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

        FogCurrIdx = static_cast<u32>(RenderedFrames % 2ULL);
        FogHistoryGrid = {GridX, GridY, GridZ};
        FogHistoryDepthParams = DepthParams;
        FogActive = true;
        return true;
    }

    // Picks the CastShadows spot lights that get an atlas tile this frame and builds their view-projections.
    // Fills LocalShadowViews / CpuLocalShadows and writes each light's tile index into SpotParams.w.
    bool PrepareLocalShadows(const CameraData& Cam) {
        LocalShadowViews.clear();
        CpuLocalShadows.clear();
        ShadowCandidates.clear();
        const RenderLocalLightSettings& Settings = ActiveScene.LocalLightSettings;
        const u32 MaxTiles = std::min(Settings.MaxShadowedLights, interop::LocalShadowViewCount);
        if (MaxTiles == 0u) {
            return true;
        }
        const std::vector<RenderLocalLight>& Lights = ActiveScene.LocalLights;
        for (u32 Index = 0; Index < static_cast<u32>(Lights.size()); ++Index) {
            const RenderLocalLight& Light = Lights[Index];
            // Skip lights whose cone cannot reach the view frustum.
            if (Light.Type != RenderLocalLightType::Spot || !Light.CastShadows || !IsLightSphereInFrustum(Index, Cam)) {
                continue;
            }
            const core::Vec3 Pos = core::Vec3(CpuLocalLights[Index].PositionAndRange);
            const f32 Distance = std::max(glm::length(Pos), 0.5f);
            ShadowCandidates.push_back(
                LocalShadowCandidate{.LightIndex = Index, .Priority = std::max(Light.RangeM, 0.01f) / Distance}
            );
        }
        AllocateLocalShadowTiles(ShadowCandidates, MaxTiles, Settings.ShadowAtlasResolution, ShadowTiles);
        if (ShadowTiles.empty()) {
            return true;
        }
        if (!EnsureLocalShadowAtlas(Settings.ShadowAtlasResolution)) {
            return false;
        }

        const f32 AtlasF = static_cast<f32>(LocalShadowAtlasResolution);
        for (const LocalShadowTile& Tile : ShadowTiles) {
            GpuLocalLight& Gpu = CpuLocalLights[Tile.LightIndex];
            const RenderLocalLight& Light = Lights[Tile.LightIndex];
            const core::Vec3 Pos = core::Vec3(Gpu.PositionAndRange);
            const core::Vec3 Direction = core::Vec3(Gpu.DirectionAndCosOuter);
            const core::Vec3 Up =
                (std::abs(Direction.y) > 0.99f) ? core::Vec3{0.0f, 0.0f, 1.0f} : core::Vec3{0.0f, 1.0f, 0.0f};
            const f32 Range = Gpu.PositionAndRange.w;
            const f32 FovY = std::min((Light.OuterConeRadians * 2.0f) + glm::radians(2.0f), glm::radians(176.0f));
            const core::Mat4 ViewProj = glm::perspectiveRH_ZO(FovY, 1.0f, std::max(0.05f, Range * 0.002f), Range) *
                glm::lookAtRH(Pos, Pos + Direction, Up);
            Gpu.SpotParams.w = static_cast<f32>(LocalShadowViews.size());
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

    // Builds the camera-relative light list and its clusters for this frame and fills the Globals light block.
    // No local lights: LocalLightCount stays 0 and nothing is uploaded.
    bool PrepareLocalLights(const CameraData& Cam, u32 RingSlot, GpuSceneGlobals& Globals) {
        const std::vector<RenderLocalLight>& Lights = ActiveScene.LocalLights;
        LastToonKeyLightIndex = 0xFFFFFFFFu;
        CpuFogParams.BeamCount = 0;
        CpuLocalLights.clear();
        CpuLightSpheres.clear();
        const core::Mat4 View = Cam.ComputeCameraRelativeView();
        for (const RenderLocalLight& Light : Lights) {
            const core::Vec3 Pos = Light.WorldPosition.ToCameraRelative(Cam.WorldOrigin);
            const f32 Range = std::max(Light.RangeM, 0.01f);
            const f32 LenSq = glm::dot(Light.Direction, Light.Direction);
            const core::Vec3 Direction =
                (LenSq > 1e-8f) ? (Light.Direction / std::sqrt(LenSq)) : core::Vec3{0.0f, 0.0f, 1.0f};
            const bool IsSpot = Light.Type == RenderLocalLightType::Spot;
            const f32 CosOuter = IsSpot ? std::cos(Light.OuterConeRadians) : -1.0f;
            const f32 CosInner = IsSpot ? std::cos(Light.InnerConeRadians) : 1.0f;
            if (IsSpot && Light.ToonKeyLight && LastToonKeyLightIndex == 0xFFFFFFFFu) {
                LastToonKeyLightIndex = static_cast<u32>(CpuLocalLights.size());
            }
            CpuLocalLights.push_back(
                GpuLocalLight{
                    .PositionAndRange = core::Vec4{Pos, Range},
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
            LightClusterSphere Sphere{.ViewCenter = Pos, .Radius = Range};
            if (IsSpot) {
                Sphere = ComputeSpotBoundingSphere(Pos, Direction, Range, Light.OuterConeRadians);
            }
            Sphere.ViewCenter = core::Vec3(View * core::Vec4{Sphere.ViewCenter, 1.0f});
            CpuLightSpheres.push_back(Sphere);
        }

        const LightClusterView ClusterView{
            .TanHalfFovY = std::tan(Cam.FovYRadians * 0.5f),
            .AspectRatio = Cam.AspectRatio,
            .NearPlane = Cam.NearPlane,
            .FarPlane = Cam.FarPlane,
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
        if (!PrepareLocalShadows(Cam)) {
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

        MarkBeamLights(Cam);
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

    bool EnsureShadowMapArray(u32 DesiredResolution) {
        const u32 ClampedResolution = std::clamp(DesiredResolution, 256u, 4096u);
        if (ShadowArrayTex.IsValid() && ShadowMapResolution == ClampedResolution) {
            return true;
        }
        PLANA_PROFILE_SCOPE("Renderer::EnsureShadowMapArray::Recreate");

        if (ShadowArrayBindless != rhi::Device::InvalidBindlessIndex) {
            RhiDevice.UnregisterBindlessShadowArray(ShadowArrayBindless);
            ShadowArrayBindless = rhi::Device::InvalidBindlessIndex;
        }
        if (ShadowArrayTex.IsValid()) {
            RhiDevice.DestroyTexture(ShadowArrayTex);
            ShadowArrayTex = {};
        }

        ShadowArrayTex = RhiDevice.CreateTexture(
            rhi::TextureDesc{
                .Width = ClampedResolution,
                .Height = ClampedResolution,
                .MipLevels = 1,
                .ArrayLayers = 4,
                .Dimension = rhi::TextureDimension::Tex2DArray,
                .PixelFormat = rhi::Format::D32Float,
                .Usage = rhi::TextureUsage::DepthStencilAttachment | rhi::TextureUsage::Sampled,
                .DebugName = "CsmShadowDepthArray",
            }
        );
        if (!ShadowArrayTex.IsValid()) {
            return false;
        }

        ShadowArrayBindless = RhiDevice.RegisterBindlessShadowArray(ShadowArrayTex, ShadowCompareSampler);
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
        UnregisterAndDestroyTex(HdrSceneColor, HdrSceneBindless);
        UnregisterAndDestroyTex(VelocityTexture, VelocityBindless);
        UnregisterAndDestroyTex(LdrPostTemp, LdrPostTempBindless);
        UnregisterAndDestroyTex(SelectionMaskTex, SelectionMaskBindless);
        for (u32 Idx = 0; Idx < 2u; ++Idx) {
            UnregisterAndDestroyTex(TaaHistory[Idx], TaaHistoryBindless[Idx]);
            TaaHistoryStates[Idx] = rhi::ResourceState::Undefined;
        }
        UnregisterAndDestroyTex(PrepassDepth, PrepassDepthBindless);
        for (u32 Idx = 0; Idx < 2u; ++Idx) {
            UnregisterAndDestroyTex(ScreenOcclusion[Idx], ScreenOcclusionBindless[Idx]);
            ScreenOcclusionStates[Idx] = rhi::ResourceState::Undefined;
        }
        UnregisterAndDestroyTex(DofColor, DofColorBindless);
        for (u32 Idx = 0; Idx < MaxBloomMips; ++Idx) {
            UnregisterAndDestroyTex(BloomDown[Idx], BloomDownBindless[Idx]);
            UnregisterAndDestroyTex(BloomUp[Idx], BloomUpBindless[Idx]);
            BloomDownStates[Idx] = rhi::ResourceState::Undefined;
            BloomUpStates[Idx] = rhi::ResourceState::Undefined;
        }
        BloomMipCount = 0;
        PrepassDepthState = rhi::ResourceState::Undefined;
        DofColorState = rhi::ResourceState::Undefined;
        ViewportColorState = rhi::ResourceState::Undefined;
        ViewportDepthState = rhi::ResourceState::Undefined;
        HdrColorState = rhi::ResourceState::Undefined;
        VelocityState = rhi::ResourceState::Undefined;
        LdrTempState = rhi::ResourceState::Undefined;
        SelectionMaskState = rhi::ResourceState::Undefined;
        TaaHistoryValid = false;
        HasPrevCamera = false;

        ViewportColor = RhiDevice.CreateTexture(
            rhi::TextureDesc{
                .Width = NewViewW,
                .Height = NewViewH,
                .PixelFormat = rhi::Format::RGBA8Unorm,
                .Usage =
                    rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferSrc,
                .DebugName = "ViewportColorTarget",
            }
        );
        ViewportDepth = RhiDevice.CreateTexture(
            rhi::TextureDesc{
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
            rhi::TextureDesc{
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
        for (u32 Idx = 0; Idx < 2u; ++Idx) {
            ScreenOcclusion[Idx] = RhiDevice.CreateTexture(
                rhi::TextureDesc{
                    .Width = NewViewW,
                    .Height = NewViewH,
                    .PixelFormat = rhi::Format::RG16Float,
                    .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                    .DebugName = (Idx == 0u) ? "ScreenOcclusionRawTarget" : "ScreenOcclusionTarget",
                }
            );
            if (ScreenOcclusion[Idx].IsValid()) {
                ScreenOcclusionBindless[Idx] =
                    RhiDevice.RegisterBindlessTexture(ScreenOcclusion[Idx], NearestClampSampler);
            }
        }
        DofColor = RhiDevice.CreateTexture(
            rhi::TextureDesc{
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
        for (u32 Idx = 0; Idx < MaxBloomMips; ++Idx) {
            const u32 MipW = std::max(1u, NewViewW >> (Idx + 1u));
            const u32 MipH = std::max(1u, NewViewH >> (Idx + 1u));
            if (Idx > 0u && std::min(MipW, MipH) < 4u) {
                break;
            }
            const std::string Suffix = std::to_string(Idx);
            BloomDown[Idx] = RhiDevice.CreateTexture(
                rhi::TextureDesc{
                    .Width = MipW,
                    .Height = MipH,
                    .PixelFormat = rhi::Format::RGBA16Float,
                    .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                    .DebugName = "BloomDownMip" + Suffix,
                }
            );
            BloomUp[Idx] = RhiDevice.CreateTexture(
                rhi::TextureDesc{
                    .Width = MipW,
                    .Height = MipH,
                    .PixelFormat = rhi::Format::RGBA16Float,
                    .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                    .DebugName = "BloomUpMip" + Suffix,
                }
            );
            if (!BloomDown[Idx].IsValid() || !BloomUp[Idx].IsValid()) {
                break;
            }
            BloomDownBindless[Idx] = RhiDevice.RegisterBindlessTexture(BloomDown[Idx], LinearClampSampler);
            BloomUpBindless[Idx] = RhiDevice.RegisterBindlessTexture(BloomUp[Idx], LinearClampSampler);
            BloomMipSize[Idx] = core::Vec2{static_cast<f32>(MipW), static_cast<f32>(MipH)};
            BloomMipCount = Idx + 1u;
        }
        HdrSceneColor = RhiDevice.CreateTexture(
            rhi::TextureDesc{
                .Width = NewViewW,
                .Height = NewViewH,
                .PixelFormat = rhi::Format::RGBA16Float,
                .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                .DebugName = "HdrSceneColorTarget",
            }
        );
        VelocityTexture = RhiDevice.CreateTexture(
            rhi::TextureDesc{
                .Width = NewViewW,
                .Height = NewViewH,
                .PixelFormat = rhi::Format::RG16Float,
                .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                .DebugName = "VelocityBufferTarget",
            }
        );
        LdrPostTemp = RhiDevice.CreateTexture(
            rhi::TextureDesc{
                .Width = NewViewW,
                .Height = NewViewH,
                .PixelFormat = rhi::Format::RGBA8Unorm,
                .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                .DebugName = "LdrToneMappedTemp",
            }
        );
        SelectionMaskTex = RhiDevice.CreateTexture(
            rhi::TextureDesc{
                .Width = NewViewW,
                .Height = NewViewH,
                .PixelFormat = rhi::Format::R8Unorm,
                .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                .DebugName = "SelectionMaskTarget",
            }
        );

        for (u32 Idx = 0; Idx < 2u; ++Idx) {
            TaaHistory[Idx] = RhiDevice.CreateTexture(
                rhi::TextureDesc{
                    .Width = NewViewW,
                    .Height = NewViewH,
                    .PixelFormat = rhi::Format::RGBA16Float,
                    .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
                    .DebugName = Idx == 0u ? "TaaHistoryA" : "TaaHistoryB",
                }
            );
            TaaHistoryBindless[Idx] = RhiDevice.RegisterBindlessTexture(TaaHistory[Idx], LinearClampSampler);
        }

        if (ViewportColorBindless == rhi::Device::InvalidBindlessIndex) {
            ViewportColorBindless = RhiDevice.RegisterBindlessTexture(ViewportColor, LinearClampSampler);
        } else {
            RhiDevice.UpdateBindlessTexture(ViewportColorBindless, ViewportColor, LinearClampSampler);
        }
        HdrSceneBindless = RhiDevice.RegisterBindlessTexture(HdrSceneColor, LinearClampSampler);
        VelocityBindless = RhiDevice.RegisterBindlessTexture(VelocityTexture, LinearClampSampler);
        LdrPostTempBindless = RhiDevice.RegisterBindlessTexture(LdrPostTemp, LinearClampSampler);
        SelectionMaskBindless = RhiDevice.RegisterBindlessTexture(SelectionMaskTex, LinearClampSampler);

        ViewportWidth = NewViewW;
        ViewportHeight = NewViewH;

        return ViewportColor.IsValid() && ViewportDepth.IsValid() && HdrSceneColor.IsValid() &&
            VelocityTexture.IsValid() && LdrPostTemp.IsValid() && SelectionMaskTex.IsValid() &&
            TaaHistory[0].IsValid() && TaaHistory[1].IsValid();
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
            rhi::TextureDesc{
                .Width = NewWidth,
                .Height = NewHeight,
                .PixelFormat = rhi::Format::RGBA8Unorm,
                .Usage =
                    rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::TransferSrc | rhi::TextureUsage::Sampled,
                .DebugName = "SceneColorTarget",
            }
        );
        SceneDepth = RhiDevice.CreateTexture(
            rhi::TextureDesc{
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
            rhi::BufferDesc{
                .SizeBytes = ReadbackBytes,
                .Usage = rhi::BufferUsage::StagingDst,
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

    void BakeIblEnvironmentIfNeeded(const core::Vec3& SafeSunDirection, const RenderEnvironmentSettings& Env) {
        const auto VecDiff = [](const core::Vec3& A, const core::Vec3& B) {
            return glm::length(A - B) > 0.005f;
        };
        if (!IblDirty && BrdfLutBaked && !VecDiff(SafeSunDirection, BakedSunDirection) &&
            !VecDiff(Env.SkyZenithColor, BakedZenith) && !VecDiff(Env.SkyHorizonColor, BakedHorizon) &&
            !VecDiff(Env.GroundColor, BakedGround)) {
            return;
        }

        PLANA_PROFILE_SCOPE("Renderer::BakeIblEnvironment");
        (void)RhiDevice.ImmediateSubmit([&](rhi::CommandList& BakeCmd) {
            // 1. Render SkyCube (4 mip levels x 6 faces)
            BakeCmd.TextureTransition(SkyCubeTex, rhi::ResourceState::Undefined, rhi::ResourceState::ColorAttachment);
            BakeCmd.BindGraphicsPipeline(Pipelines.IblCubeBakePipeline);
            for (u32 Mip = 0; Mip < SkyCubeMips; ++Mip) {
                const u32 MipDim = std::max(1u, SkyCubeDim >> Mip);
                for (u32 Face = 0; Face < 6u; ++Face) {
                    rhi::RenderingInfo Info{};
                    Info.RenderAreaWidth = MipDim;
                    Info.RenderAreaHeight = MipDim;
                    Info.ColorAttachments.push_back(
                        rhi::RenderAttachment{
                            .Texture = SkyCubeTex,
                            .LoadClear = false,
                            .Store = true,
                            .UseSubresource = true,
                            .MipLevel = Mip,
                            .ArrayLayer = Face,
                        }
                    );
                    BakeCmd.BeginRendering(Info);
                    BakeCmd.SetViewportAndScissor(MipDim, MipDim, false);

                    IblBakePushConstants Push{};
                    Push.SunDirectionAndRoughness = core::Vec4{SafeSunDirection, 0.0f};
                    Push.ZenithColor = core::Vec4{Env.SkyZenithColor, 1.0f};
                    Push.HorizonColor = core::Vec4{Env.SkyHorizonColor, 1.0f};
                    Push.GroundColor = core::Vec4{Env.GroundColor, 1.0f};
                    Push.Mode = 0;
                    Push.FaceIndex = Face;
                    Push.SourceCubeBindless = SkyCubeBindless;
                    Push.SampleCount = 1;
                    BakeCmd.PushConstants(Pipelines.IblCubeBakePipeline, &Push, sizeof(Push), 0);
                    BakeCmd.Draw(3, 1, 0, 0);
                    BakeCmd.EndRendering();
                }
            }
            BakeCmd.TextureTransition(SkyCubeTex, rhi::ResourceState::ColorAttachment, rhi::ResourceState::ShaderRead);

            // 2. Convolve Diffuse Irradiance Cubemap (32x32 x 6 faces)
            BakeCmd.TextureTransition(
                IrradianceCubeTex,
                rhi::ResourceState::Undefined,
                rhi::ResourceState::ColorAttachment
            );
            BakeCmd.BindGraphicsPipeline(Pipelines.IblCubeBakePipeline);
            for (u32 Face = 0; Face < 6u; ++Face) {
                rhi::RenderingInfo Info{};
                Info.RenderAreaWidth = IrradianceCubeDim;
                Info.RenderAreaHeight = IrradianceCubeDim;
                Info.ColorAttachments.push_back(
                    rhi::RenderAttachment{
                        .Texture = IrradianceCubeTex,
                        .LoadClear = false,
                        .Store = true,
                        .UseSubresource = true,
                        .MipLevel = 0,
                        .ArrayLayer = Face,
                    }
                );
                BakeCmd.BeginRendering(Info);
                BakeCmd.SetViewportAndScissor(IrradianceCubeDim, IrradianceCubeDim, false);

                IblBakePushConstants Push{};
                Push.Mode = 1;
                Push.FaceIndex = Face;
                Push.SourceCubeBindless = SkyCubeBindless;
                Push.SampleCount = 64;
                BakeCmd.PushConstants(Pipelines.IblCubeBakePipeline, &Push, sizeof(Push), 0);
                BakeCmd.Draw(3, 1, 0, 0);
                BakeCmd.EndRendering();
            }
            BakeCmd.TextureTransition(
                IrradianceCubeTex,
                rhi::ResourceState::ColorAttachment,
                rhi::ResourceState::ShaderRead
            );

            // 3. Prefilter GGX Specular Cubemap (5 mip levels x 6 faces)
            BakeCmd.TextureTransition(
                PrefilteredCubeTex,
                rhi::ResourceState::Undefined,
                rhi::ResourceState::ColorAttachment
            );
            BakeCmd.BindGraphicsPipeline(Pipelines.IblCubeBakePipeline);
            for (u32 Mip = 0; Mip < PrefilterCubeMips; ++Mip) {
                const u32 MipDim = std::max(1u, PrefilterCubeDim >> Mip);
                const f32 Roughness = static_cast<f32>(Mip) / static_cast<f32>(PrefilterCubeMips - 1u);
                for (u32 Face = 0; Face < 6u; ++Face) {
                    rhi::RenderingInfo Info{};
                    Info.RenderAreaWidth = MipDim;
                    Info.RenderAreaHeight = MipDim;
                    Info.ColorAttachments.push_back(
                        rhi::RenderAttachment{
                            .Texture = PrefilteredCubeTex,
                            .LoadClear = false,
                            .Store = true,
                            .UseSubresource = true,
                            .MipLevel = Mip,
                            .ArrayLayer = Face,
                        }
                    );
                    BakeCmd.BeginRendering(Info);
                    BakeCmd.SetViewportAndScissor(MipDim, MipDim, false);

                    IblBakePushConstants Push{};
                    Push.SunDirectionAndRoughness = core::Vec4{SafeSunDirection, Roughness};
                    Push.Mode = 2;
                    Push.FaceIndex = Face;
                    Push.SourceCubeBindless = SkyCubeBindless;
                    Push.SampleCount = 64;
                    BakeCmd.PushConstants(Pipelines.IblCubeBakePipeline, &Push, sizeof(Push), 0);
                    BakeCmd.Draw(3, 1, 0, 0);
                    BakeCmd.EndRendering();
                }
            }
            BakeCmd.TextureTransition(
                PrefilteredCubeTex,
                rhi::ResourceState::ColorAttachment,
                rhi::ResourceState::ShaderRead
            );

            // 4. Integrate 2D Split-Sum BRDF LUT once
            if (!BrdfLutBaked) {
                BakeCmd
                    .TextureTransition(BrdfLutTex, rhi::ResourceState::Undefined, rhi::ResourceState::ColorAttachment);
                rhi::RenderingInfo LutInfo{};
                LutInfo.RenderAreaWidth = BrdfLutDim;
                LutInfo.RenderAreaHeight = BrdfLutDim;
                LutInfo.ColorAttachments.push_back(
                    rhi::RenderAttachment{
                        .Texture = BrdfLutTex,
                        .LoadClear = false,
                        .Store = true,
                    }
                );
                BakeCmd.BeginRendering(LutInfo);
                BakeCmd.SetViewportAndScissor(BrdfLutDim, BrdfLutDim, false);
                BakeCmd.BindGraphicsPipeline(Pipelines.IblBrdfLutPipeline);

                IblBakePushConstants Push{};
                Push.Mode = 3;
                Push.SampleCount = 128;
                BakeCmd.PushConstants(Pipelines.IblBrdfLutPipeline, &Push, sizeof(Push), 0);
                BakeCmd.Draw(3, 1, 0, 0);
                BakeCmd.EndRendering();
                BakeCmd
                    .TextureTransition(BrdfLutTex, rhi::ResourceState::ColorAttachment, rhi::ResourceState::ShaderRead);
                BrdfLutBaked = true;
            }
        });

        BakedSunDirection = SafeSunDirection;
        BakedZenith = Env.SkyZenithColor;
        BakedHorizon = Env.SkyHorizonColor;
        BakedGround = Env.GroundColor;
        IblDirty = false;
    }
    // Per-frame values RenderFrame's stages share (one instance per RenderFrame call).
    struct FrameState {
        bool DoCapture{false};
        DemoSceneKind Mode{};
        bool UsePbr{false};
        u32 DepthLineVertexCount{0};
        u32 OverlayLineVertexCount{0};
        std::vector<DebugLineGpuVertex> DepthVerts{};
        std::vector<DebugLineGpuVertex> OverlayVerts{};
        bool HasDebugLines{false};
        bool HasOverlay{false};
        core::Vec3 SafeSun{0.0f, 1.0f, 0.0f};
        u32 PbrInstanceCount{0};
        u32 TotalPbrTriangles{0};
        bool HasDoubleSidedInstances{false};
        std::vector<GpuInstanceData> CpuInstances{};
        std::vector<GpuActiveMorphChannel> CpuActiveMorphs{};
        std::vector<TransparentDrawItem> TransparentDraws{};
        std::vector<TransparentDrawItem> SeeThroughDraws{};
        std::vector<SelectedOutlineDrawItem> SelectedDraws{};
        u32 ToonInstanceCount{0};
        u32 OutlineInstanceCount{0};
        u32 HairStencilInstanceCount{0};
        bool RunDepthPrepass{false};
        bool RunSeeThrough{false};
        bool RunScreenOcclusion{false};
        core::Vec2 ScreenJitterNdc{0.0f, 0.0f};
        RenderToonSettings ToonCfg{};
        u32 RingSlot{0};
        u32 ViewW{0};
        u32 ViewH{0};
        CameraData Cam{};
        rhi::BufferHandle ActiveLineBuffer{};
        rhi::BufferHandle ActiveOverlayVb{};
        rhi::BufferHandle ActiveOverlayIb{};
        u32 ActiveCascadeCount{0};
        std::array<core::Mat4, 4> CascadeMatrices{};
        core::Mat4 UnjitteredViewProj{1.0f};
        RgTextureHandle RgSceneColor{};
        RgTextureHandle RgSceneDepth{};
        RgBufferHandle RgReadback{};
        RgTextureHandle RgViewportColor{};
        RgTextureHandle RgViewportDepth{};
        bool HasSelectionOutline{false};
        RgBufferHandle RgGlobals{};
        RgBufferHandle RgInstances{};
        RgBufferHandle RgMaterials{};
        RgBufferHandle RgSkinVtx{};
        RgBufferHandle RgBones{};
        RgBufferHandle RgMorphDeltas{};
        RgBufferHandle RgActiveMorphs{};
        RgTextureHandle RgHdrColor{};
        RgTextureHandle RgVelocity{};
        RgTextureHandle RgShadowArray{};
        RgTextureHandle RgLocalShadowAtlas{};
        RgTextureHandle RgLdrTemp{};
        RgTextureHandle RgSelectionMask{};
        RgTextureHandle RgPrepassDepth{};
        std::array<RgTextureHandle, 2> RgScreenOcclusion{};
        RgTextureHandle RgDofColor{};
        std::array<RgTextureHandle, MaxBloomMips> RgBloomDown{};
        std::array<RgTextureHandle, MaxBloomMips> RgBloomUp{};
        u32 BloomLevelsUsed{0};
        RgBufferHandle RgIndirect{};
        RgBufferHandle RgCounts{};
        RgBufferHandle RgExtraVtx{};
        RgBufferHandle RgHistogram{};
        RgBufferHandle RgExposure{};
        u32 IndirectSliceCapacity{0};
        std::vector<LocalShadowView> FrameLocalShadowViews{};
        bool GpuCullOn{false};
        RgTextureHandle RgResolvedHdr{};
        u32 ResolvedHdrBindless{0};
        AntiAliasingMode AaMode{};
        RenderPostProcessSettings PostCfg{};
        bool RawDebugView{false};
        RgTextureHandle RgBloomResult{};
        u32 BloomResultBindless{rhi::Device::InvalidBindlessIndex};
    };

    // Resolves one RenderObject's submeshes and appends its GPU instances, active morph slice, transparent /
    // // see-through / selection draws and Toon counters; objects whose cooked mesh is still loading are skipped.
    void AppendObjectInstances(
        FrameState& F,
        usize ObjIdx,
        const core::WorldPos64& PrevCamOrigin,
        const std::array<core::Vec4, 6>& PrepFrustumPlanes,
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
    bool UploadPbrFrameData(FrameState& F);
    // Triangle / LitCube scene without the PBR pipeline (bit-exact with the Triangle and LitCube goldens).
    void AddLegacyScenePasses(FrameState& F);
    // Imports the PBR frame resources into the render graph and records the frame stats.
    void ImportPbrResources(FrameState& F);
    // Pass 1-2: reset the indirect draw counts, then GPU frustum culling (CSM cascades, main view, spot shadow tiles).
    void AddCullPasses(FrameState& F);
    // Pass 3-6a: directional cascaded shadow maps, then the spot light shadow atlas (one tile per shadowed spot).
    void AddShadowPasses(FrameState& F);
    // Pass 6b-6c (optional): Toon depth / stencil prepass, then screen-space AO + sun contact shadows.
    void AddPrepassAndOcclusionPasses(FrameState& F);
    // Pass 7: HDR opaque PBR + skybox (MRT: HdrSceneColor + VelocityBuffer + depth).
    void AddOpaquePass(FrameState& F);
    // Pass 7a-7c (optional): Toon outline, sorted transparent PBR, eye / eyebrow see-through over bangs.
    void AddOutlineTransparentAndSeeThroughPasses(FrameState& F);
    // Pass 7d (optional): volumetric fog and ray-marched spot beams, before TAA.
    void AddVolumetricFogPasses(FrameState& F);
    // Pass 8-8b: TAA resolve, debug-view post settings, then Bokeh depth of field.
    void AddTaaAndDofPasses(FrameState& F);
    // Pass 9-10b: auto-exposure histogram + adaptation, then the Dual-Kawase bloom chain.
    void AddExposureAndBloomPasses(FrameState& F);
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

    rhi::DeviceConfig DevCfg{};
    DevCfg.ApplicationName = "PlanaEngine";
    DevCfg.EnableValidation = Config.EnableValidation;
    DevCfg.EnableSwapchain = Config.EnableSwapchain;
    DevCfg.EnableVSync = Config.EnableVSync;
    DevCfg.TargetPlatform = Config.TargetPlatform;

    if (!Impl->RhiDevice.Initialize(DevCfg)) {
        return false;
    }

    if (!Impl->Compiler.Initialize()) {
        Impl->RhiDevice.Shutdown();
        return false;
    }

    // Create shared samplers BEFORE target creation so Bindless target registrations succeed.
    Impl->NearestRepeatSampler = Impl->RhiDevice.CreateSampler(
        rhi::SamplerDesc{
            .LinearFilter = false,
            .LinearMipFilter = false,
            .AddressClamp = false,
            .DebugName = "NearestRepeatSampler",
        }
    );
    Impl->MaterialAnisoSampler = Impl->RhiDevice.CreateSampler(
        rhi::SamplerDesc{
            .LinearFilter = true,
            .LinearMipFilter = true,
            .AddressClamp = false,
            .MaxAnisotropy = 8.0f,
            .MaxLod = 16.0f,
            .DebugName = "MaterialAnisoSampler",
        }
    );
    Impl->LinearClampSampler = Impl->RhiDevice.CreateSampler(
        rhi::SamplerDesc{
            .LinearFilter = true,
            .LinearMipFilter = true,
            .AddressClamp = true,
            .MaxAnisotropy = 1.0f,
            .MaxLod = 16.0f,
            .DebugName = "LinearClampSampler",
        }
    );
    Impl->NearestClampSampler = Impl->RhiDevice.CreateSampler(
        rhi::SamplerDesc{
            .LinearFilter = false,
            .LinearMipFilter = false,
            .AddressClamp = true,
            .MaxAnisotropy = 1.0f,
            .MaxLod = 1.0f,
            .DebugName = "NearestClampSampler",
        }
    );
    Impl->ShadowCompareSampler = Impl->RhiDevice.CreateSampler(
        rhi::SamplerDesc{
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

    const u32 InitWidth = (Config.EnableSwapchain && Impl->RhiDevice.GetSwapchainWidth() > 0)
        ? Impl->RhiDevice.GetSwapchainWidth()
        : std::max<u32>(1u, Config.Width);
    const u32 InitHeight = (Config.EnableSwapchain && Impl->RhiDevice.GetSwapchainHeight() > 0)
        ? Impl->RhiDevice.GetSwapchainHeight()
        : std::max<u32>(1u, Config.Height);

    if (!Impl->RecreateRenderTargets(InitWidth, InitHeight) || !Impl->EnsureShadowMapArray(Impl->ShadowMapResolution) ||
        !Impl->AssetCache.Initialize(Impl->RhiDevice, Impl->MaterialAnisoSampler)) {
        Shutdown();
        return false;
    }

    // Create IBL textures & Bindless registrations
    Impl->SkyCubeTex = Impl->RhiDevice.CreateTexture(
        rhi::TextureDesc{
            .Width = ImplState::SkyCubeDim,
            .Height = ImplState::SkyCubeDim,
            .MipLevels = ImplState::SkyCubeMips,
            .ArrayLayers = 6,
            .Dimension = rhi::TextureDimension::TexCube,
            .PixelFormat = rhi::Format::RGBA16Float,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "IblSkyCubemap",
        }
    );
    Impl->IrradianceCubeTex = Impl->RhiDevice.CreateTexture(
        rhi::TextureDesc{
            .Width = ImplState::IrradianceCubeDim,
            .Height = ImplState::IrradianceCubeDim,
            .MipLevels = 1,
            .ArrayLayers = 6,
            .Dimension = rhi::TextureDimension::TexCube,
            .PixelFormat = rhi::Format::RGBA16Float,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "IblIrradianceCubemap",
        }
    );
    Impl->PrefilteredCubeTex = Impl->RhiDevice.CreateTexture(
        rhi::TextureDesc{
            .Width = ImplState::PrefilterCubeDim,
            .Height = ImplState::PrefilterCubeDim,
            .MipLevels = ImplState::PrefilterCubeMips,
            .ArrayLayers = 6,
            .Dimension = rhi::TextureDimension::TexCube,
            .PixelFormat = rhi::Format::RGBA16Float,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "IblPrefilteredCubemap",
        }
    );
    Impl->BrdfLutTex = Impl->RhiDevice.CreateTexture(
        rhi::TextureDesc{
            .Width = ImplState::BrdfLutDim,
            .Height = ImplState::BrdfLutDim,
            .MipLevels = 1,
            .Dimension = rhi::TextureDimension::Tex2D,
            .PixelFormat = rhi::Format::RG16Float,
            .Usage = rhi::TextureUsage::ColorAttachment | rhi::TextureUsage::Sampled,
            .DebugName = "IblBrdfLut",
        }
    );
    if (!Impl->SkyCubeTex.IsValid() || !Impl->IrradianceCubeTex.IsValid() || !Impl->PrefilteredCubeTex.IsValid() ||
        !Impl->BrdfLutTex.IsValid()) {
        Shutdown();
        return false;
    }

    Impl->SkyCubeBindless = Impl->RhiDevice.RegisterBindlessCubemap(Impl->SkyCubeTex, Impl->LinearClampSampler);
    Impl->IrradianceCubeBindless =
        Impl->RhiDevice.RegisterBindlessCubemap(Impl->IrradianceCubeTex, Impl->LinearClampSampler);
    Impl->PrefilteredCubeBindless =
        Impl->RhiDevice.RegisterBindlessCubemap(Impl->PrefilteredCubeTex, Impl->LinearClampSampler);
    Impl->BrdfLutBindless = Impl->RhiDevice.RegisterBindlessTexture(Impl->BrdfLutTex, Impl->LinearClampSampler);

    // Create Per-Frame Globals, Indirect Count, Histogram, Exposure, Instance/Indirect buffers
    for (u32 Slot = 0; Slot < ImplState::FrameRingSlots; ++Slot) {
        Impl->GlobalsBuffers[Slot] = Impl->RhiDevice.CreateBuffer(
            rhi::BufferDesc{
                .SizeBytes = sizeof(GpuSceneGlobals),
                .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::ShaderDeviceAddress,
                .Memory = rhi::MemoryUsage::CpuToGpu,
                .DebugName = "PbrSceneGlobalsBuffer",
            }
        );
        Impl->DrawCountBuffers[Slot] = Impl->RhiDevice.CreateBuffer(
            rhi::BufferDesc{
                .SizeBytes = interop::IndirectViewCount * sizeof(u32),
                .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::Indirect | rhi::BufferUsage::StagingDst |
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
        rhi::BufferDesc{
            .SizeBytes = 256 * sizeof(u32),
            .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::StagingDst | rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "LuminanceHistogramBuffer",
        }
    );
    Impl->ExposureStateBuffer = Impl->RhiDevice.CreateBuffer(
        rhi::BufferDesc{
            .SizeBytes = 4 * sizeof(f32),
            .Usage = rhi::BufferUsage::Storage | rhi::BufferUsage::StagingDst | rhi::BufferUsage::ShaderDeviceAddress,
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
    Impl->ShaderEnv = ShaderCompileEnv{.ShaderDirectory = ShaderDirectory, .SearchPaths = {ShaderDirectory.string()}};
    if (!Impl->PipelineRecipes.CompileShaders(Impl->RhiDevice, Impl->Compiler, Impl->ShaderEnv, Impl->Shaders)) {
        Shutdown();
        return false;
    }
    if (!Impl->PipelineRecipes.CreatePipelines(Impl->RhiDevice, Impl->Shaders, Impl->Pipelines)) {
        Shutdown();
        return false;
    }

    // Upload static Triangle + Legacy Procedural Geometry Atlas + Legacy Checker/Palette
    const std::array<TriangleVertex, 3> TriVerts = {{
        {.Position = {-0.62f, -0.55f, 0.0f}, .Color = {0.98f, 0.25f, 0.32f}},
        {.Position = {0.62f, -0.55f, 0.0f}, .Color = {0.22f, 0.92f, 0.48f}},
        {.Position = {0.00f, 0.62f, 0.0f}, .Color = {0.28f, 0.52f, 0.98f}},
    }};
    Impl->TriangleVertexBuffer = Impl->RhiDevice.CreateBuffer(
        rhi::BufferDesc{
            .SizeBytes = sizeof(TriVerts),
            .Usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "TriangleVertexBuffer",
        }
    );
    if (!Impl->RhiDevice.UploadBufferData(Impl->TriangleVertexBuffer, TriVerts.data(), sizeof(TriVerts))) {
        Shutdown();
        return false;
    }

    Impl->GeometryAtlas = BuildProceduralGeometryAtlas();
    Impl->MeshVertexBuffer = Impl->RhiDevice.CreateBuffer(
        rhi::BufferDesc{
            .SizeBytes = Impl->GeometryAtlas.Vertices.size() * sizeof(StaticMeshVertex),
            .Usage = rhi::BufferUsage::Vertex | rhi::BufferUsage::ShaderDeviceAddress,
            .Memory = rhi::MemoryUsage::GpuOnly,
            .DebugName = "ProceduralMeshVertexBuffer",
        }
    );
    Impl->MeshIndexBuffer = Impl->RhiDevice.CreateBuffer(
        rhi::BufferDesc{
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

    constexpr u32 TexDim = 64;
    std::vector<u8> CheckerPixels(static_cast<usize>(TexDim) * TexDim * 4ULL, 255u);
    for (u32 Py = 0; Py < TexDim; ++Py) {
        for (u32 Px = 0; Px < TexDim; ++Px) {
            const bool Bright = (((Px / 8u) + (Py / 8u)) % 2u) == 0u;
            const u8 Val = Bright ? 255u : 196u;
            const usize Base = (static_cast<usize>(Py) * TexDim + Px) * 4ULL;
            CheckerPixels[Base + 0] = Val;
            CheckerPixels[Base + 1] = Val;
            CheckerPixels[Base + 2] = Val;
            CheckerPixels[Base + 3] = 255u;
        }
    }
    Impl->CheckerTexture = Impl->RhiDevice.CreateTexture(
        rhi::TextureDesc{
            .Width = TexDim,
            .Height = TexDim,
            .PixelFormat = rhi::Format::RGBA8Unorm,
            .Usage = rhi::TextureUsage::Sampled | rhi::TextureUsage::TransferDst,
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
        rhi::BufferDesc{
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
    Impl->LdrPostTemp = {};
    Impl->SelectionMaskTex = {};
    Impl->TaaHistory = {};
    Impl->PrepassDepth = {};
    Impl->ScreenOcclusion = {};
    Impl->ScreenOcclusionBindless.fill(rhi::Device::InvalidBindlessIndex);
    Impl->DofColor = {};
    Impl->BloomDown = {};
    Impl->BloomUp = {};
    Impl->BloomMipCount = 0;
    Impl->ToonRampAtlasTex = {};
    Impl->ToonMatCapTex = {};
    Impl->ColorLutTex = {};
    Impl->TonyLutTex = {};
    Impl->TonyLutBindless = rhi::Device::InvalidBindlessIndex;
    Impl->TonyLutAttempted = false;
    Impl->PrepassDepthBindless = rhi::Device::InvalidBindlessIndex;
    Impl->DofColorBindless = rhi::Device::InvalidBindlessIndex;
    Impl->SceneDepthBindless = rhi::Device::InvalidBindlessIndex;
    Impl->ViewportDepthBindless = rhi::Device::InvalidBindlessIndex;
    Impl->BloomDownBindless.fill(rhi::Device::InvalidBindlessIndex);
    Impl->BloomUpBindless.fill(rhi::Device::InvalidBindlessIndex);
    Impl->ToonRampAtlasBindless = rhi::Device::InvalidBindlessIndex;
    Impl->ToonMatCapBindless = rhi::Device::InvalidBindlessIndex;
    Impl->ColorLutBindless = rhi::Device::InvalidBindlessIndex;
    Impl->UploadedToonRampRevision = 0;
    Impl->UploadedLutRevision = 0;
    Impl->UploadedLutSize = 0;
    Impl->ShadowArrayTex = {};
    Impl->SkyCubeTex = {};
    Impl->IrradianceCubeTex = {};
    Impl->PrefilteredCubeTex = {};
    Impl->BrdfLutTex = {};
    Impl->SceneColorBindless = rhi::Device::InvalidBindlessIndex;
    Impl->ViewportColorBindless = rhi::Device::InvalidBindlessIndex;
    Impl->HdrSceneBindless = rhi::Device::InvalidBindlessIndex;
    Impl->VelocityBindless = rhi::Device::InvalidBindlessIndex;
    Impl->LdrPostTempBindless = rhi::Device::InvalidBindlessIndex;
    Impl->SelectionMaskBindless = rhi::Device::InvalidBindlessIndex;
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
    Impl->LocalShadowAtlasTex = {};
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
    Impl->OverlayVertexCapacity = 0;
    Impl->OverlayIndexCapacity = 0;
    Impl->Initialized = false;
}

bool Renderer::IsInitialized() const noexcept {
    return Impl && Impl->Initialized;
}

void Renderer::SetAssetManager(asset::AssetManager* InAssetManager) noexcept {
    if (Impl) {
        Impl->Assets = InAssetManager;
    }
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

DemoSceneKind Renderer::GetDemoScene() const noexcept {
    return Impl->Config.DemoScene;
}

void Renderer::SyncDemoScene(u64 FrameIndex, u64 SimTick, f64 FixedDeltaSeconds) {
    if (Impl->Config.DemoScene == DemoSceneKind::CustomScene) {
        Impl->ActiveScene.FrameIndex = FrameIndex;
        Impl->ActiveScene.SimTick = SimTick;
        return;
    }

    RenderScene Scene{};
    Scene.FrameIndex = FrameIndex;
    Scene.SimTick = SimTick;
    Scene.DeltaSeconds = static_cast<f32>(FixedDeltaSeconds);
    Scene.UsePbrPipeline = false;
    Scene.Camera.WorldOrigin = core::WorldPos64{0.0, 1.55, 3.45};
    Scene.Camera.Forward = glm::normalize(core::Vec3{0.0f, -0.41f, -1.0f});
    Scene.Camera.Up = core::Vec3{0.0f, 1.0f, 0.0f};
    Scene.Camera.FovYRadians = glm::radians(50.0f);
    Scene.Camera.AspectRatio = (Impl->TargetHeight > 0)
        ? (static_cast<f32>(Impl->TargetWidth) / static_cast<f32>(Impl->TargetHeight))
        : (16.0f / 9.0f);

    const f32 TimeSec = static_cast<f32>(static_cast<f64>(SimTick) * FixedDeltaSeconds);
    const f32 YawAngle = 0.62f + TimeSec * 1.15f;
    const f32 PitchAngle = 0.34f + 0.18f * std::sin(TimeSec * 0.9f);

    RenderObject CubeObj{};
    CubeObj.MeshKind = RenderMeshKind::DemoCube;
    CubeObj.WorldPosition = core::WorldPos64{0.0, 0.0, 0.0};
    CubeObj.Rotation = glm::angleAxis(YawAngle, core::Vec3{0.0f, 1.0f, 0.0f}) *
        glm::angleAxis(PitchAngle, core::Vec3{1.0f, 0.0f, 0.0f});
    CubeObj.Scale = core::Vec3{1.0f, 1.0f, 1.0f};
    if (SimTick > 0) {
        const f32 PrevTimeSec = static_cast<f32>(static_cast<f64>(SimTick - 1ULL) * FixedDeltaSeconds);
        const f32 PrevYaw = 0.62f + PrevTimeSec * 1.15f;
        const f32 PrevPitch = 0.34f + 0.18f * std::sin(PrevTimeSec * 0.9f);
        CubeObj.PrevWorldPosition = CubeObj.WorldPosition;
        CubeObj.PrevRotation = glm::angleAxis(PrevYaw, core::Vec3{0.0f, 1.0f, 0.0f}) *
            glm::angleAxis(PrevPitch, core::Vec3{1.0f, 0.0f, 0.0f});
        CubeObj.PrevScale = CubeObj.Scale;
        CubeObj.HasPrevTransform = true;
    }
    CubeObj.TintColor = core::Vec4{1.0f, 1.0f, 1.0f, 1.0f};
    CubeObj.UseBindlessChecker = true;
    Scene.Objects.push_back(CubeObj);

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

const RenderScene& Renderer::GetActiveScene() const noexcept {
    return Impl->ActiveScene;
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

u64 Renderer::GetSelectedEntityId() const noexcept {
    return Impl ? Impl->SelectedEntityId : 0ULL;
}

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
void Renderer::ImplState::AppendObjectInstances(
    FrameState& F,
    usize ObjIdx,
    const core::WorldPos64& PrevCamOrigin,
    const std::array<core::Vec4, 6>& PrepFrustumPlanes,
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
    RenderToonSettings& ToonCfg = F.ToonCfg;

    const RenderObject& Obj = ActiveScene.Objects[ObjIdx];
    SubmeshSlices.clear();
    if (!Obj.CookedMeshPath.empty() && Assets != nullptr) {
        const bool Ready = AssetCache.ResolveCookedMesh(
            *Assets,
            Obj.CookedMeshPath,
            Obj.MaterialOverridePath,
            Obj.WaitForAssetLoad,
            SubmeshSlices
        );
        if (!Ready) {
            return;
        }
    } else {
        GpuSubmeshDrawSlice ProcSlice = AssetCache.GetProceduralSlice(Obj.MeshKind, Obj.UseBindlessChecker);
        if (!Obj.MaterialOverridePath.empty() && Assets != nullptr) {
            ProcSlice.MaterialIndex =
                AssetCache.ResolveMaterial(*Assets, Obj.MaterialOverridePath, Obj.WaitForAssetLoad);
            ProcSlice.DoubleSided = AssetCache.IsMaterialDoubleSided(ProcSlice.MaterialIndex);
            ProcSlice.AlphaBlend = AssetCache.IsMaterialAlphaBlend(ProcSlice.MaterialIndex);
        }
        SubmeshSlices.push_back(ProcSlice);
    }

    const core::Mat4 CamRelModel = Obj.BuildCameraRelativeModelMatrix(ActiveScene.Camera.WorldOrigin);
    const core::Mat4 PrevCamRelModel = Obj.BuildPrevCameraRelativeModelMatrix(PrevCamOrigin);
    const core::Vec3 ObjectRootCamRel{CamRelModel[3]};
    const f32 ScaleX = glm::length(core::Vec3{CamRelModel[0]});
    const f32 ScaleY = glm::length(core::Vec3{CamRelModel[1]});
    const f32 ScaleZ = glm::length(core::Vec3{CamRelModel[2]});
    const f32 MaxScale = std::max({ScaleX, ScaleY, ScaleZ, 0.001f});

    // Resolve sparse active morph channels once per RenderObject (including glTF default
    // morph weights and deduplicating repeated target indices).
    u32 ObjActiveMorphOffset = 0;
    u32 ObjActiveMorphCount = 0;
    bool ResolvedObjMorphs = false;
    const auto ResolveObjMorphSlice = [&](u32 MeshMorphTargetCount) {
        if (ResolvedObjMorphs) {
            return;
        }
        ResolvedObjMorphs = true;
        if (MeshMorphTargetCount == 0u) {
            return;
        }
        const auto DefaultWeights = AssetCache.FindMeshDefaultMorphWeights(Obj.CookedMeshPath);
        const bool HasSceneMorphs = Obj.MorphChannelCount > 0u &&
            (static_cast<usize>(Obj.MorphChannelOffset) + Obj.MorphChannelCount <= ActiveScene.MorphChannels.size());
        if (DefaultWeights.empty() && !HasSceneMorphs) {
            return;
        }

        const auto MorphNames = AssetCache.FindMeshMorphTargetNames(Obj.CookedMeshPath);
        std::vector<GpuActiveMorphChannel> Deduped;
        Deduped.reserve(std::min<usize>(MeshMorphTargetCount, DefaultWeights.size() + Obj.MorphChannelCount));

        const usize DefaultCount = std::min<usize>(DefaultWeights.size(), MeshMorphTargetCount);
        for (usize DefIdx = 0; DefIdx < DefaultCount; ++DefIdx) {
            const f32 DefW = DefaultWeights[DefIdx];
            if (std::isfinite(DefW) && std::abs(DefW) > 1e-4f) {
                Deduped.push_back(
                    GpuActiveMorphChannel{
                        .TargetIndex = static_cast<u32>(DefIdx),
                        .Weight = DefW,
                        .PrevWeight = DefW,
                    }
                );
            }
        }

        if (HasSceneMorphs) {
            for (u32 ChOffset = 0; ChOffset < Obj.MorphChannelCount; ++ChOffset) {
                const RenderMorphWeight& Src = ActiveScene.MorphChannels[Obj.MorphChannelOffset + ChOffset];
                if (!std::isfinite(Src.Weight) || !std::isfinite(Src.PrevWeight)) {
                    continue;
                }
                i32 ResolvedTarget = -1;
                if (!Src.TargetName.empty()) {
                    for (usize NameIdx = 0; NameIdx < MorphNames.size(); ++NameIdx) {
                        if (MorphNames[NameIdx] == Src.TargetName) {
                            ResolvedTarget = static_cast<i32>(NameIdx);
                            break;
                        }
                    }
                }
                if (ResolvedTarget < 0 && Src.TargetIndex >= 0 &&
                    std::cmp_less(Src.TargetIndex, MeshMorphTargetCount)) {
                    ResolvedTarget = Src.TargetIndex;
                }
                if (ResolvedTarget < 0 || std::cmp_greater_equal(ResolvedTarget, MeshMorphTargetCount)) {
                    continue;
                }
                const auto TargetIdxU32 = static_cast<u32>(ResolvedTarget);
                bool MergedExisting = false;
                for (GpuActiveMorphChannel& Existing : Deduped) {
                    if (Existing.TargetIndex == TargetIdxU32) {
                        Existing.Weight = std::clamp(Src.Weight, -2.0f, 2.0f);
                        Existing.PrevWeight = std::clamp(Src.PrevWeight, -2.0f, 2.0f);
                        MergedExisting = true;
                        break;
                    }
                }
                if (!MergedExisting && (std::abs(Src.Weight) > 1e-4f || std::abs(Src.PrevWeight) > 1e-4f)) {
                    Deduped.push_back(
                        GpuActiveMorphChannel{
                            .TargetIndex = TargetIdxU32,
                            .Weight = std::clamp(Src.Weight, -2.0f, 2.0f),
                            .PrevWeight = std::clamp(Src.PrevWeight, -2.0f, 2.0f),
                        }
                    );
                }
            }
        }

        ObjActiveMorphOffset = static_cast<u32>(CpuActiveMorphs.size());
        for (const GpuActiveMorphChannel& Entry : Deduped) {
            if (std::abs(Entry.Weight) > 1e-4f || std::abs(Entry.PrevWeight) > 1e-4f) {
                CpuActiveMorphs.push_back(Entry);
                ++ObjActiveMorphCount;
            }
        }
    };

    for (usize SubIdx = 0; SubIdx < SubmeshSlices.size(); ++SubIdx) {
        const GpuSubmeshDrawSlice& Slice = SubmeshSlices[SubIdx];
        if (Slice.IndexCount == 0u) {
            continue;
        }
        const core::Vec3 RestWorldCenter = core::Vec3{CamRelModel * core::Vec4{Slice.LocalSphereCenter, 1.0f}};
        const f32 RestWorldRadius = Slice.LocalSphereRadius * MaxScale;
        core::Vec3 WorldCenter = RestWorldCenter;
        f32 WorldRadius = RestWorldRadius;
        if (Obj.BoundsRadiusOverride > 0.0f) {
            WorldCenter = ObjectRootCamRel;
            WorldRadius = std::max(
                Obj.BoundsRadiusOverride * MaxScale,
                glm::length(RestWorldCenter - ObjectRootCamRel) + RestWorldRadius
            );
        } else if (Obj.HasSkinning) {
            WorldRadius =
                std::max(RestWorldRadius * 1.25f, glm::length(RestWorldCenter - ObjectRootCamRel) + 0.55f * MaxScale);
        }

        // Select mesh LOD [0..LodCount-1] from camera distance and LodBias (using character
        // root distance on skinned/modular parts so all outfit slots transition in
        // lockstep; other submeshes use the distance to their bounds, see MeshLodDistance).
        u32 ChosenLod = 0u;
        if (Obj.ForcedLodLevel >= 0) {
            ChosenLod = std::min(static_cast<u32>(Obj.ForcedLodLevel), std::max(1u, Slice.LodCount) - 1u);
        } else if (Slice.LodCount > 1u) {
            const f32 LodDistance =
                Obj.HasSkinning ? glm::length(ObjectRootCamRel) : MeshLodDistance(WorldCenter, WorldRadius);
            ChosenLod = SelectMeshLod(LodDistance, Obj.LodBias, Slice.LodCount);
        }
        const u32 LodFirstIndex = Slice.Lods[ChosenLod].FirstIndex;
        const u32 LodIndexCount = Slice.Lods[ChosenLod].IndexCount;
        if (LodIndexCount == 0u) {
            continue;
        }

        u32 InstFlags = (Obj.CastShadows && !Slice.AlphaBlend) ? interop::InstanceFlagCastShadow : 0u;
        InstFlags |= (Slice.VertexFlags & interop::InstanceVertexFlagsMask) << interop::InstanceVertexFlagsShift;
        if (Obj.ShadingOverride != RenderShadingModelOverride::FromMaterial) {
            const u32 OverrideModel = static_cast<u32>(Obj.ShadingOverride) - 1u;
            InstFlags |= interop::InstanceFlagOverrideShading |
                ((OverrideModel & interop::InstanceOverrideModelMask) << interop::InstanceOverrideModelShift);
        }
        if (Slice.DoubleSided) {
            InstFlags |= interop::InstanceFlagDoubleSided;
            if (!Slice.AlphaBlend) {
                HasDoubleSidedInstances = true;
            }
        }
        if (Slice.AlphaBlend) {
            InstFlags |= interop::InstanceFlagAlphaBlend;
        }

        // Toon sub-profile routing (outline hull, hair stencil, eye / brow see-through).
        const GpuMaterialData* MaterialData = AssetCache.FindMaterialData(Slice.MaterialIndex);
        u32 EffectiveShadingModel = (MaterialData != nullptr) ? MaterialData->ShadingModel : 0u;
        if (Obj.ShadingOverride != RenderShadingModelOverride::FromMaterial) {
            EffectiveShadingModel = static_cast<u32>(Obj.ShadingOverride) - 1u;
        }
        const bool IsToon = EffectiveShadingModel == static_cast<u32>(asset::ShadingModelId::Toon);
        const auto PartRole = (MaterialData != nullptr) ? static_cast<asset::MaterialPartRole>(MaterialData->PartRole)
                                                        : asset::MaterialPartRole::None;
        const u32 MaterialToonFlags = (MaterialData != nullptr) ? MaterialData->ToonFlags : 0u;
        const bool IsEyeOrBrow = PartRole == asset::MaterialPartRole::Eye || PartRole == asset::MaterialPartRole::Brow;
        if ((Slice.VertexFlags & asset::MeshVertexFlags::HasOutlineNormal) != 0u) {
            InstFlags |= interop::InstanceFlagOutlineNormal;
        }
        if (IsToon) {
            ++ToonInstanceCount;
            if (ToonCfg.Shading.OutlineEnabled && !Slice.AlphaBlend && !IsEyeOrBrow &&
                (MaterialToonFlags & asset::MaterialToonFlags::DisableOutline) == 0u) {
                InstFlags |= interop::InstanceFlagOutline;
                ++OutlineInstanceCount;
            }
            if (PartRole == asset::MaterialPartRole::Hair && !Slice.AlphaBlend) {
                InstFlags |= interop::InstanceFlagHairStencil;
                ++HairStencilInstanceCount;
            }
        }

        const bool HasValidCurrPalette = Obj.HasSkinning && Obj.BoneCount > 0u &&
            (static_cast<usize>(Obj.BonePaletteOffset) + Obj.BoneCount <= ActiveScene.BoneMatrices.size());
        const bool UseMeshSkinning =
            HasValidCurrPalette && (Slice.VertexFlags & asset::MeshVertexFlags::HasSkinning) != 0u;
        if (UseMeshSkinning) {
            InstFlags |= interop::InstanceFlagHasSkinning;
        }
        const auto PrevPaletteBase = static_cast<u32>(ActiveScene.BoneMatrices.size());
        const bool HasValidPrevPalette = UseMeshSkinning &&
            (static_cast<usize>(Obj.PrevBonePaletteOffset) + Obj.BoneCount <= ActiveScene.PrevBoneMatrices.size());
        const u32 EffectivePrevOffset =
            HasValidPrevPalette ? (PrevPaletteBase + Obj.PrevBonePaletteOffset) : Obj.BonePaletteOffset;

        // Skip morph vertex accumulation on distant LOD2/LOD3 characters (>= 26m).
        u32 SubActiveMorphOffset = 0u;
        u32 SubActiveMorphCount = 0u;
        if (Slice.MorphTargetCount > 0u && ChosenLod < 2u) {
            ResolveObjMorphSlice(Slice.MorphTargetCount);
            SubActiveMorphOffset = ObjActiveMorphOffset;
            SubActiveMorphCount = ObjActiveMorphCount;
            if (SubActiveMorphCount > 0u) {
                InstFlags |= interop::InstanceFlagHasMorph;
            }
        }

        const auto CurrentInstIdx = static_cast<u32>(CpuInstances.size());
        GpuInstanceData Inst{};
        Inst.CameraRelativeModel = CamRelModel;
        Inst.PrevCameraRelativeModel = PrevCamRelModel;
        Inst.BoundingSphere = core::Vec4{WorldCenter, WorldRadius};
        Inst.TintColor = Obj.TintColor;
        Inst.FirstIndex = LodFirstIndex;
        Inst.IndexCount = LodIndexCount;
        Inst.BaseVertex = Slice.BaseVertex;
        Inst.MaterialIndex = Slice.MaterialIndex;
        Inst.UvScale = Obj.UvScale;
        Inst.Flags = InstFlags;
        Inst.ExtraVertexBase = Slice.ExtraVertexBase;
        Inst.SkinVertexBase = Slice.SkinVertexBase;
        Inst.BonePaletteOffset = Obj.BonePaletteOffset;
        Inst.PrevBonePaletteOffset = EffectivePrevOffset;
        Inst.BoneCount = UseMeshSkinning ? Obj.BoneCount : 0u;
        Inst.MorphDeltaBase = Slice.MorphDeltaBase;
        Inst.MorphVertexStride = Slice.MorphVertexStride;
        Inst.ActiveMorphOffset = SubActiveMorphOffset;
        Inst.ActiveMorphCount = SubActiveMorphCount;
        if (IsToon) {
            // Head frame: explicit (humanoid head bone) or derived from the object transform
            // (+Z = face forward, +X = face right, origin = head center).
            core::Vec3 FaceCenter = ObjectRootCamRel;
            core::Vec3 FaceForward = core::Vec3{CamRelModel[2]};
            core::Vec3 FaceRight = core::Vec3{CamRelModel[0]};
            f32 FaceRadius = std::max(RestWorldRadius, 0.05f);
            if (Obj.HasFaceFrame) {
                FaceCenter = Obj.FaceCenterWorld.ToCameraRelative(ActiveScene.Camera.WorldOrigin);
                FaceForward = Obj.FaceForward;
                FaceRight = Obj.FaceRight;
                FaceRadius = std::max(Obj.FaceRadius, 0.01f);
            }
            const auto SafeNormalize = [](const core::Vec3& Direction, const core::Vec3& Fallback) {
                const f32 LenSq = glm::dot(Direction, Direction);
                return (LenSq > 1e-10f && std::isfinite(LenSq)) ? (Direction / std::sqrt(LenSq)) : Fallback;
            };
            Inst.FaceCenterAndRadius = core::Vec4{FaceCenter, FaceRadius};
            Inst.FaceForward = core::Vec4{SafeNormalize(FaceForward, core::Vec3{0.0f, 0.0f, 1.0f}), 0.0f};
            Inst.FaceRight = core::Vec4{SafeNormalize(FaceRight, core::Vec3{1.0f, 0.0f, 0.0f}), 0.0f};
        }
        CpuInstances.push_back(Inst);
        TotalPbrTriangles += LodIndexCount / 3u;

        if (Slice.AlphaBlend) {
            if (!ActiveScene.PostProcess.GpuCullingEnabled ||
                IsSphereInCpuFrustum(PrepFrustumPlanes, Inst.BoundingSphere)) {
                TransparentDraws.push_back(
                    TransparentDrawItem{
                        .InstanceIndex = CurrentInstIdx,
                        .FirstIndex = LodFirstIndex,
                        .IndexCount = LodIndexCount,
                        .BaseVertex = Slice.BaseVertex,
                        .DoubleSided = Slice.DoubleSided,
                        .CameraDepthSq = glm::dot(WorldCenter, WorldCenter),
                        .TieKey = (static_cast<u64>(ObjIdx) << 16u) | (static_cast<u64>(SubIdx) & 0xFFFFULL),
                    }
                );
            }
        }

        if (IsToon && IsEyeOrBrow && ToonCfg.Shading.SeeThroughEnabled &&
            (MaterialToonFlags & asset::MaterialToonFlags::DisableSeeThrough) == 0u &&
            (!ActiveScene.PostProcess.GpuCullingEnabled ||
             IsSphereInCpuFrustum(PrepFrustumPlanes, Inst.BoundingSphere))) {
            SeeThroughDraws.push_back(
                TransparentDrawItem{
                    .InstanceIndex = CurrentInstIdx,
                    .FirstIndex = LodFirstIndex,
                    .IndexCount = LodIndexCount,
                    .BaseVertex = Slice.BaseVertex,
                    .DoubleSided = Slice.DoubleSided,
                    .CameraDepthSq = glm::dot(WorldCenter, WorldCenter),
                    .TieKey = (static_cast<u64>(ObjIdx) << 16u) | (static_cast<u64>(SubIdx) & 0xFFFFULL),
                }
            );
        }

        if (SelectedEntityId != 0ULL && Obj.EntityId == SelectedEntityId) {
            SelectedDraws.push_back(
                SelectedOutlineDrawItem{
                    .CamRelModel = CamRelModel,
                    .FirstIndex = LodFirstIndex,
                    .IndexCount = LodIndexCount,
                    .BaseVertex = Slice.BaseVertex,
                    .MaterialIndex = Slice.MaterialIndex,
                    .UvScale = Obj.UvScale,
                    .TintAlpha = Obj.TintColor.w,
                    .InstanceIndex = CurrentInstIdx,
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
    RenderToonSettings& ToonCfg = F.ToonCfg;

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
    UpdateToonRampAtlas(ToonCfg);
    EnsureToonMatCap();
    UpdateColorLut(ActiveScene.PostProcess.ColorGrading);
    if (ActiveScene.PostProcess.ToneMapper == ToneMapOperator::TonyMcMapface) {
        EnsureTonyLut();
    }

    const core::WorldPos64 PrevCamOrigin = HasPrevCamera ? PrevCameraOrigin : ActiveScene.Camera.WorldOrigin;
    CameraData PrepCam = ActiveScene.Camera;
    const u32 PrepW = ViewportCompositionMode ? ViewportWidth : TargetWidth;
    const u32 PrepH = ViewportCompositionMode ? ViewportHeight : TargetHeight;
    if (PrepH > 0) {
        PrepCam.AspectRatio = static_cast<f32>(PrepW) / static_cast<f32>(PrepH);
    }
    const std::array<core::Vec4, 6> PrepFrustumPlanes = ExtractFrustumPlanesZo(PrepCam.ComputeCameraRelativeViewProj());

    CpuInstances.reserve(ActiveScene.Objects.size() * 2u + 1u);
    std::vector<GpuSubmeshDrawSlice> SubmeshSlices;

    for (usize ObjIdx = 0; ObjIdx < ActiveScene.Objects.size(); ++ObjIdx) {
        AppendObjectInstances(F, ObjIdx, PrevCamOrigin, PrepFrustumPlanes, SubmeshSlices);
    }

    PLANA_PROFILE_SCOPE("Renderer::FinalizePbrInstances");
    const auto BackToFront = [](const TransparentDrawItem& Lhs, const TransparentDrawItem& Rhs) {
        const f32 DepthL = std::isfinite(Lhs.CameraDepthSq) ? Lhs.CameraDepthSq : 0.0f;
        const f32 DepthR = std::isfinite(Rhs.CameraDepthSq) ? Rhs.CameraDepthSq : 0.0f;
        if (DepthL != DepthR) {
            return DepthL > DepthR;
        }
        return Lhs.TieKey < Rhs.TieKey;
    };
    std::ranges::sort(TransparentDraws, BackToFront);
    std::ranges::sort(SeeThroughDraws, BackToFront);

    const bool WantsSeeThrough = ToonCfg.Shading.SeeThroughEnabled && HairStencilInstanceCount > 0u &&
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
          (ToonCfg.Shading.RimEnabled || ToonCfg.Shading.HairShadowEnabled || WantsSeeThrough)) ||
         WantsScreenOcclusion);
    RunScreenOcclusion = RunDepthPrepass && WantsScreenOcclusion;
    RunSeeThrough = RunDepthPrepass && WantsSeeThrough;

    AssetCache.SyncMaterialBuffer();
    PbrInstanceCount = static_cast<u32>(CpuInstances.size());
    const usize TotalBoneMatrices = ActiveScene.BoneMatrices.size() + ActiveScene.PrevBoneMatrices.size();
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
    std::vector<DebugLineGpuVertex>& DepthVerts = F.DepthVerts;
    std::vector<DebugLineGpuVertex>& OverlayVerts = F.OverlayVerts;
    bool& HasDebugLines = F.HasDebugLines;
    bool& HasOverlay = F.HasOverlay;

    DepthLineVertexCount = 0;
    OverlayLineVertexCount = 0;
    HasDebugLines = (Mode != DemoSceneKind::Triangle) && !ActiveScene.DebugLines.empty();

    if (HasDebugLines) {
        const usize TotalVerts = ActiveScene.DebugLines.size() * 2ULL;
        if (!EnsureDebugLineBufferCapacity(TotalVerts)) {
            return false;
        }

        DepthVerts.reserve(TotalVerts);
        for (const DebugLineSegment& Seg : ActiveScene.DebugLines) {
            auto& Dest = Seg.DepthTest ? DepthVerts : OverlayVerts;
            Dest.push_back(DebugLineGpuVertex{.Position = Seg.CameraRelativeStart, .Color = Seg.Color});
            Dest.push_back(DebugLineGpuVertex{.Position = Seg.CameraRelativeEnd, .Color = Seg.Color});
        }

        DepthLineVertexCount = static_cast<u32>(DepthVerts.size());
        OverlayLineVertexCount = static_cast<u32>(OverlayVerts.size());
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
    std::vector<DebugLineGpuVertex>& DepthVerts = F.DepthVerts;
    std::vector<DebugLineGpuVertex>& OverlayVerts = F.OverlayVerts;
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
            if (!DepthVerts.empty()) {
                std::memcpy(OutBytes, DepthVerts.data(), DepthVerts.size() * sizeof(DebugLineGpuVertex));
            }
            if (!OverlayVerts.empty()) {
                std::memcpy(
                    OutBytes + DepthVerts.size() * sizeof(DebugLineGpuVertex),
                    OverlayVerts.data(),
                    OverlayVerts.size() * sizeof(DebugLineGpuVertex)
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

bool Renderer::ImplState::UploadPbrFrameData(FrameState& F) {
    core::Vec3& SafeSun = F.SafeSun;
    std::vector<GpuInstanceData>& CpuInstances = F.CpuInstances;
    std::vector<GpuActiveMorphChannel>& CpuActiveMorphs = F.CpuActiveMorphs;
    bool& RunDepthPrepass = F.RunDepthPrepass;
    bool& RunScreenOcclusion = F.RunScreenOcclusion;
    core::Vec2& ScreenJitterNdc = F.ScreenJitterNdc;
    RenderToonSettings& ToonCfg = F.ToonCfg;
    u32& RingSlot = F.RingSlot;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    CameraData& Cam = F.Cam;
    u32& ActiveCascadeCount = F.ActiveCascadeCount;
    std::array<core::Mat4, 4>& CascadeMatrices = F.CascadeMatrices;
    core::Mat4& UnjitteredViewProj = F.UnjitteredViewProj;

    if (!CpuInstances.empty()) {
        if (void* MappedInst = RhiDevice.MapBuffer(InstanceBuffers[RingSlot]); MappedInst != nullptr) {
            std::memcpy(MappedInst, CpuInstances.data(), CpuInstances.size() * sizeof(GpuInstanceData));
            RhiDevice.UnmapBuffer(InstanceBuffers[RingSlot]);
        }
    }
    const usize CurrBoneCount = ActiveScene.BoneMatrices.size();
    const usize PrevBoneCount = ActiveScene.PrevBoneMatrices.size();
    if (CurrBoneCount + PrevBoneCount > 0u) {
        if (void* MappedBones = RhiDevice.MapBuffer(BonePaletteBuffers[RingSlot]); MappedBones != nullptr) {
            auto* DstMats = static_cast<core::Mat4*>(MappedBones);
            if (CurrBoneCount > 0u) {
                std::memcpy(DstMats, ActiveScene.BoneMatrices.data(), CurrBoneCount * sizeof(core::Mat4));
            }
            if (PrevBoneCount > 0u) {
                std::memcpy(
                    DstMats + CurrBoneCount,
                    ActiveScene.PrevBoneMatrices.data(),
                    PrevBoneCount * sizeof(core::Mat4)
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

    core::Vec4 CascadeSplits{};
    ComputeCascadedShadowMatrices(
        Cam,
        SafeSun,
        ActiveScene.Environment,
        ShadowMapResolution,
        ActiveCascadeCount,
        CascadeSplits,
        CascadeMatrices
    );
    LastCascadeSplits = {CascadeSplits.x, CascadeSplits.y, CascadeSplits.z, CascadeSplits.w};

    core::Mat4 JitteredProj = Cam.ComputeProjection();
    if (ActiveScene.PostProcess.AntiAliasing == AntiAliasingMode::Taa) {
        const u32 SampleIdx = static_cast<u32>((TemporalFrame() % 8ULL) + 1ULL);
        const f32 JitterX = (HaltonSequence(SampleIdx, 2u) - 0.5f) * 2.0f / static_cast<f32>(std::max(1u, ViewW));
        const f32 JitterY = (HaltonSequence(SampleIdx, 3u) - 0.5f) * 2.0f / static_cast<f32>(std::max(1u, ViewH));
        JitteredProj[2][0] += JitterX;
        JitteredProj[2][1] += JitterY;
        // Clip x/y gain Jitter * viewZ while clip w = -viewZ, so NDC moves by -Jitter.
        ScreenJitterNdc = core::Vec2{-JitterX, -JitterY};
    }
    const core::Mat4 JitteredViewProj = JitteredProj * Cam.ComputeCameraRelativeView();

    // PrevCameraRelativeModel in GpuInstanceData already subtracts PrevCameraOrigin, and
    // CameraData::ComputeCameraRelativeView() is pure rotation around (0,0,0), so
    // PrevUnjitteredViewProj requires no extra camera-origin translation!
    const core::Mat4 PrevAdjustedViewProj = HasPrevCamera ? this->PrevUnjitteredViewProj : UnjitteredViewProj;

    GpuSceneGlobals Globals{};
    Globals.CameraRelativeViewProj = JitteredViewProj;
    Globals.UnjitteredViewProj = UnjitteredViewProj;
    Globals.PrevUnjitteredViewProj = PrevAdjustedViewProj;
    Globals.InvViewProj = glm::inverse(UnjitteredViewProj);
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
    Globals.DebugViewMode = ActiveScene.PostProcess.DebugViewMode;
    Globals.SkinVertexBufferBindless = AssetCache.GetSkinVertexBindlessIndex();
    Globals.BonePaletteBufferBindless = BonePaletteBindless[RingSlot];
    Globals.MorphDeltaBufferBindless = AssetCache.GetMorphDeltaBindlessIndex();
    Globals.ActiveMorphBufferBindless = ActiveMorphBindless[RingSlot];

    // Camera + Toon look block. Pixel-authored widths scale with the viewport height.
    const f32 ViewWf = static_cast<f32>(std::max(1u, ViewW));
    const f32 ViewHf = static_cast<f32>(std::max(1u, ViewH));
    const f32 PixelScale = ViewHf / std::max(1.0f, ToonCfg.OutlineReferenceHeightPixels);
    Globals.CameraRelativeView = Cam.ComputeCameraRelativeView();
    Globals.ViewportSizeAndInv = core::Vec4{ViewWf, ViewHf, 1.0f / ViewWf, 1.0f / ViewHf};
    Globals.CameraParams = core::Vec4{
        Cam.NearPlane,
        Cam.FarPlane,
        std::tan(Cam.FovYRadians * 0.5f),
        Cam.AspectRatio,
    };
    Globals.ToonLightParams = core::Vec4{
        ToonCfg.Shading.DirectLightScale,
        ToonCfg.Shading.AmbientScale,
        ToonCfg.Shading.IblFlatten,
        ToonCfg.Shading.MinShadowLight,
    };
    Globals.ToonIndirectParams = core::Vec4{
        ToonCfg.Shading.IndirectCameraPull,
        ToonCfg.Shading.IndirectHeadSpherical,
        ToonCfg.Shading.IndirectMaxSaturation,
        ToonCfg.Shading.IndirectSkinSaturation,
    };
    Globals.ToonIndirectRangeAndSelfShadow = core::Vec4{
        ToonCfg.Shading.IndirectMinValueRatio,
        ToonCfg.Shading.IndirectMaxValueRatio,
        ToonCfg.Shading.SelfShadowSkipM,
        0.0f,
    };
    Globals.ToonLightLimitParams = core::Vec4{ToonCfg.Shading.LightMax, ToonCfg.Shading.RimLightFacing, 0.0f, 0.0f};
    Globals.ToonSssTintAndStrength = core::Vec4{ToonCfg.Shading.SssTint, ToonCfg.Shading.SssStrength};
    Globals.ToonRimColorAndStrength = core::Vec4{ToonCfg.Shading.RimColor, ToonCfg.Shading.RimStrength};
    Globals.ToonRimParams = core::Vec4{
        ToonCfg.Shading.RimWidthPixels * PixelScale,
        ToonCfg.Shading.RimDepthThresholdM,
        ToonCfg.Shading.RimShadowSideScale,
        ToonCfg.Shading.RimEnabled ? 1.0f : 0.0f,
    };
    Globals.ToonFaceParams =
        core::Vec4{ToonCfg.Shading.FaceSdfSoftness, ToonCfg.Shading.FaceSphericalNormalBlend, 0.0f, 0.0f};
    Globals.ToonHairShadowParams = core::Vec4{
        ToonCfg.Shading.HairShadowOffsetPixels * PixelScale,
        ToonCfg.Shading.HairShadowStrength,
        ToonCfg.Shading.HairShadowMaxDepthM,
        ToonCfg.Shading.HairShadowEnabled ? 1.0f : 0.0f,
    };
    Globals.ToonHairSpecularParams = core::Vec4{
        ToonCfg.Shading.HairSpecularStrength,
        ToonCfg.Shading.HairSpecularExponent,
        ToonCfg.Shading.HairSpecularShift,
        0.0f,
    };
    Globals.ToonHairSpecularParams2 = core::Vec4{
        ToonCfg.Shading.HairSecondaryStrength,
        ToonCfg.Shading.HairSecondaryExponent,
        ToonCfg.Shading.HairSecondaryShift,
        0.0f,
    };
    Globals.ToonEyeParams = core::Vec4{
        ToonCfg.Shading.EyeParallaxDepth,
        ToonCfg.Shading.EyeHighlightStrength,
        ToonCfg.Shading.EyeHighlightExponent,
        ToonCfg.Shading.SeeThroughOpacity,
    };
    Globals.ToonSpecularParams =
        core::Vec4{ToonCfg.Shading.SpecularStrength, ToonCfg.Shading.MatCapStrength, 0.0f, 0.0f};
    Globals.ToonOutlineParams = core::Vec4{
        ToonCfg.Shading.OutlineWidthPixels * PixelScale,
        ToonCfg.Shading.OutlineMaxWidthM,
        ToonCfg.Shading.OutlineFadeStartM,
        ToonCfg.Shading.OutlineFadeEndM,
    };
    Globals.ToonOutlineColorAndBias = core::Vec4{ToonCfg.Shading.OutlineDarkTint, ToonCfg.Shading.OutlineDepthBias};
    Globals.ToonRampAtlasBindless = ToonRampAtlasBindless;
    Globals.ToonMatCapBindless = ToonMatCapBindless;
    Globals.PrepassDepthBindless = RunDepthPrepass ? PrepassDepthBindless : rhi::Device::InvalidBindlessIndex;
    Globals.ScreenOcclusionBindless =
        RunScreenOcclusion ? ScreenOcclusionBindless[1] : rhi::Device::InvalidBindlessIndex;
    Globals.ToonScreenAoStrength = ToonCfg.Shading.ScreenAoStrength;
    if (!PrepareLocalLights(Cam, RingSlot, Globals) || !PrepareVolumetrics(Cam, RingSlot, ViewW, ViewH)) {
        return false;
    }

    if (void* MappedGlobals = RhiDevice.MapBuffer(GlobalsBuffers[RingSlot]); MappedGlobals != nullptr) {
        std::memcpy(MappedGlobals, &Globals, sizeof(GpuSceneGlobals));
        RhiDevice.UnmapBuffer(GlobalsBuffers[RingSlot]);
    }
    return true;
}

void Renderer::ImplState::AddLegacyScenePasses(FrameState& F) {
    bool& DoCapture = F.DoCapture;
    DemoSceneKind& Mode = F.Mode;
    bool& HasDebugLines = F.HasDebugLines;
    bool& HasOverlay = F.HasOverlay;
    core::Vec3& SafeSun = F.SafeSun;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    CameraData& Cam = F.Cam;
    RgTextureHandle& RgViewportColor = F.RgViewportColor;
    RgTextureHandle& RgViewportDepth = F.RgViewportDepth;
    bool& HasSelectionOutline = F.HasSelectionOutline;

    const RgTextureHandle RgChecker =
        Graph.ImportTexture("BindlessChecker", CheckerTexture, rhi::ResourceState::ShaderRead);
    const RgBufferHandle RgPalette =
        Graph.ImportBuffer("BindlessPalette", PaletteStorageBuffer, rhi::ResourceState::ShaderRead);

    Graph.AddPass(
        "OpaqueGeometryPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteColor(RgViewportColor, true, core::Vec4{0.05f, 0.07f, 0.11f, 1.0f});
            Builder.WriteDepth(RgViewportDepth, true, 1.0f);
            if (Mode != DemoSceneKind::Triangle) {
                Builder.ReadTexture(RgChecker, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgPalette, rhi::ResourceState::ShaderRead);
            }
            if (!HasSelectionOutline && !HasDebugLines && !HasOverlay && !ViewportCompositionMode && !DoCapture &&
                !RhiDevice.HasSwapchain()) {
                Builder.MarkSideEffect();
            }
        },
        [this, Mode, ViewW, ViewH, Cam, SafeSun](rhi::CommandList& PassCmd) {
            PassCmd.SetViewportAndScissor(ViewW, ViewH, true);

            if (Mode == DemoSceneKind::Triangle) {
                PassCmd.BindGraphicsPipeline(Pipelines.TrianglePipeline);
                PassCmd.BindVertexBuffer(TriangleVertexBuffer);
                PassCmd.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
                LastStats.TrianglesSubmitted += 1;
                return;
            }

            if (ActiveScene.Objects.empty()) {
                return;
            }

            PassCmd.BindGraphicsPipeline(Pipelines.CubePipeline);
            PassCmd.BindVertexBuffer(MeshVertexBuffer);
            PassCmd.BindIndexBufferU32(MeshIndexBuffer);

            const core::Mat4 ViewProj = Cam.ComputeCameraRelativeViewProj();
            for (const RenderObject& Obj : ActiveScene.Objects) {
                const MeshSlice& Slice = GeometryAtlas.GetSlice(Obj.MeshKind);
                const core::Mat4 CameraRelModel = Obj.BuildCameraRelativeModelMatrix(Cam.WorldOrigin);
                const core::Mat3 NormalMatrix = Obj.BuildNormalMatrix();

                GpuDrawPushConstants Push{};
                Push.CameraRelativeMvp = ViewProj * CameraRelModel;
                Push.NormalCol0AndLightX =
                    core::Vec4{NormalMatrix[0].x, NormalMatrix[0].y, NormalMatrix[0].z, SafeSun.x};
                Push.NormalCol1AndLightY =
                    core::Vec4{NormalMatrix[1].x, NormalMatrix[1].y, NormalMatrix[1].z, SafeSun.y};
                Push.NormalCol2AndLightZ =
                    core::Vec4{NormalMatrix[2].x, NormalMatrix[2].y, NormalMatrix[2].z, SafeSun.z};
                Push.BindlessTextureIndex = CheckerBindlessIndex;
                Push.BindlessBufferIndex = PaletteBindlessIndex;
                Push.TintRgba8 = PackColorRgba8(Obj.TintColor);
                Push.Flags = PackDrawFlags(Obj.UseBindlessChecker, Obj.UvScale);

                PassCmd.PushConstants(Pipelines.CubePipeline, &Push, sizeof(Push), 0);
                PassCmd.DrawIndexed(Slice.IndexCount, 1, Slice.FirstIndex, Slice.VertexOffset, 0);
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
    RgBufferHandle& RgGlobals = F.RgGlobals;
    RgBufferHandle& RgInstances = F.RgInstances;
    RgBufferHandle& RgMaterials = F.RgMaterials;
    RgBufferHandle& RgSkinVtx = F.RgSkinVtx;
    RgBufferHandle& RgBones = F.RgBones;
    RgBufferHandle& RgMorphDeltas = F.RgMorphDeltas;
    RgBufferHandle& RgActiveMorphs = F.RgActiveMorphs;
    RgTextureHandle& RgHdrColor = F.RgHdrColor;
    RgTextureHandle& RgVelocity = F.RgVelocity;
    RgTextureHandle& RgShadowArray = F.RgShadowArray;
    RgBufferHandle& RgIndirect = F.RgIndirect;
    RgBufferHandle& RgCounts = F.RgCounts;
    RgBufferHandle& RgExtraVtx = F.RgExtraVtx;
    RgBufferHandle& RgHistogram = F.RgHistogram;
    RgBufferHandle& RgExposure = F.RgExposure;

    RgHdrColor = Graph.ImportTexture("HdrSceneColor", this->HdrSceneColor, HdrColorState);
    RgVelocity = Graph.ImportTexture("VelocityBuffer", VelocityTexture, VelocityState);
    RgShadowArray =
        Graph.ImportTexture("CsmShadowArray", ShadowArrayTex, ShadowArrayState, 1u, ImplState::MaxShadowCascades);
    RgGlobals = Graph.ImportBuffer("PbrGlobals", GlobalsBuffers[RingSlot], rhi::ResourceState::ShaderRead);
    RgInstances = Graph.ImportBuffer("PbrInstances", InstanceBuffers[RingSlot], rhi::ResourceState::ShaderRead);
    RgIndirect = Graph.ImportBuffer("PbrIndirectCmds", IndirectBuffers[RingSlot], rhi::ResourceState::Undefined);
    RgCounts = Graph.ImportBuffer("PbrDrawCounts", DrawCountBuffers[RingSlot], rhi::ResourceState::Undefined);
    RgMaterials =
        Graph.ImportBuffer("GlobalMaterialTable", AssetCache.GetMaterialBuffer(), rhi::ResourceState::ShaderRead);
    RgExtraVtx =
        Graph.ImportBuffer("GlobalExtraVertexArena", AssetCache.GetExtraVertexBuffer(), rhi::ResourceState::ShaderRead);
    RgSkinVtx =
        Graph.ImportBuffer("GlobalSkinVertexArena", AssetCache.GetSkinVertexBuffer(), rhi::ResourceState::ShaderRead);
    RgBones = Graph.ImportBuffer("PbrBonePalettes", BonePaletteBuffers[RingSlot], rhi::ResourceState::ShaderRead);
    RgMorphDeltas =
        Graph.ImportBuffer("GlobalMorphDeltaArena", AssetCache.GetMorphDeltaBuffer(), rhi::ResourceState::ShaderRead);
    RgActiveMorphs =
        Graph.ImportBuffer("PbrActiveMorphs", ActiveMorphBuffers[RingSlot], rhi::ResourceState::ShaderRead);
    RgHistogram =
        Graph.ImportBuffer("LuminanceHistogram", LuminanceHistogramBuffer, rhi::ResourceState::StorageReadWrite);
    RgExposure = Graph.ImportBuffer("ExposureState", ExposureStateBuffer, rhi::ResourceState::ShaderRead);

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
    RgBufferHandle& RgInstances = F.RgInstances;
    RgBufferHandle& RgIndirect = F.RgIndirect;
    RgBufferHandle& RgCounts = F.RgCounts;
    u32& IndirectSliceCapacity = F.IndirectSliceCapacity;
    std::vector<LocalShadowView>& FrameLocalShadowViews = F.FrameLocalShadowViews;
    bool& GpuCullOn = F.GpuCullOn;

    // Pass 1: Clear GPU indirect draw count buffer (and indirect commands if fallback path)
    const bool NeedsZeroIndirect = !RhiDevice.GetProperties().SupportsDrawIndirectCount;
    Graph.AddPass(
        "ResetIndirectCountsPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteBuffer(RgCounts, rhi::ResourceState::TransferDst);
            if (NeedsZeroIndirect) {
                Builder.WriteBuffer(RgIndirect, rhi::ResourceState::TransferDst);
            }
        },
        [this, RingSlot, NeedsZeroIndirect, PbrInstanceCount](rhi::CommandList& PassCmd) {
            PassCmd.FillBufferU32(DrawCountBuffers[RingSlot], 0, interop::IndirectViewCount * sizeof(u32), 0u);
            if (NeedsZeroIndirect && PbrInstanceCount > 0u) {
                const u64 IndBytes = static_cast<u64>(PbrInstanceCount) * interop::IndirectViewCount *
                    sizeof(rhi::DrawIndexedIndirectCommand);
                PassCmd.FillBufferU32(IndirectBuffers[RingSlot], 0, IndBytes, 0u);
            }
        }
    );

    // Pass 2: GPU Frustum Culling Compute Pass (CSM Cascades + Main Camera Views + spot shadow tiles)
    IndirectSliceCapacity = std::max(1u, PbrInstanceCount);
    FrameLocalShadowViews = LocalShadowViews;
    GpuCullOn = ActiveScene.PostProcess.GpuCullingEnabled;

    Graph.AddPass(
        "GpuCullInstancesPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadBuffer(RgInstances, rhi::ResourceState::ShaderRead);
            Builder.WriteBuffer(RgIndirect, rhi::ResourceState::StorageReadWrite);
            Builder.WriteBuffer(RgCounts, rhi::ResourceState::StorageReadWrite);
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
         FrameLocalShadowViews](rhi::CommandList& PassCmd) {
            if (PbrInstanceCount == 0u) {
                return;
            }
            PassCmd.BindComputePipeline(Pipelines.CullPipeline);
            const u32 GroupCountX = (PbrInstanceCount + 63u) / 64u;

            for (u32 CascadeIdx = 0; CascadeIdx < ActiveCascadeCount; ++CascadeIdx) {
                CullPushConstants Push{};
                Push.FrustumPlanes = ExtractFrustumPlanesZo(CascadeMatrices[CascadeIdx]);
                // Disable ortho near plane because ShadowPipeline uses DepthClampEnable=true
                // to clamp tall/distant sunward shadow casters to z=0.0.
                Push.FrustumPlanes[4] = core::Vec4{0.0f, 0.0f, 0.0f, 1.0f};
                Push.InstanceCount = PbrInstanceCount;
                Push.InstanceBufferBindless = InstanceBindless[RingSlot];
                Push.IndirectBufferBindless = IndirectBindless[RingSlot];
                Push.CountBufferBindless = DrawCountBindless[RingSlot];
                Push.CountElementIndex = CascadeIdx;
                Push.IndirectBaseOffset = CascadeIdx * IndirectSliceCapacity;
                Push.FilterFlags = interop::CullFilterShadowCasters;
                Push.CullingEnabled = GpuCullOn ? 1u : 0u;
                PassCmd.PushComputeConstants(Pipelines.CullPipeline, &Push, sizeof(Push), 0);
                PassCmd.Dispatch(GroupCountX, 1, 1);
            }

            // Spot shadow tiles: slots IndirectViewLocalShadow0 + tile index (shadow casters only).
            for (u32 TileIdx = 0; TileIdx < static_cast<u32>(FrameLocalShadowViews.size()); ++TileIdx) {
                const u32 Slot = interop::IndirectViewLocalShadow0 + TileIdx;
                CullPushConstants Push{};
                Push.FrustumPlanes = ExtractFrustumPlanesZo(FrameLocalShadowViews[TileIdx].ViewProj);
                Push.InstanceCount = PbrInstanceCount;
                Push.InstanceBufferBindless = InstanceBindless[RingSlot];
                Push.IndirectBufferBindless = IndirectBindless[RingSlot];
                Push.CountBufferBindless = DrawCountBindless[RingSlot];
                Push.CountElementIndex = Slot;
                Push.IndirectBaseOffset = Slot * IndirectSliceCapacity;
                Push.FilterFlags = interop::CullFilterShadowCasters;
                Push.CullingEnabled = GpuCullOn ? 1u : 0u;
                PassCmd.PushComputeConstants(Pipelines.CullPipeline, &Push, sizeof(Push), 0);
                PassCmd.Dispatch(GroupCountX, 1, 1);
            }

            // Main View Slot 4: Single-Sided (or all if no double-sided instances exist)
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
            PassCmd.PushComputeConstants(Pipelines.CullPipeline, &MainPush, sizeof(MainPush), 0);
            PassCmd.Dispatch(GroupCountX, 1, 1);

            // Main View Slot 5: Double-Sided instances
            if (HasDoubleSidedInstances) {
                MainPush.CountElementIndex = interop::IndirectViewMainDoubleSided;
                MainPush.IndirectBaseOffset = interop::IndirectViewMainDoubleSided * IndirectSliceCapacity;
                MainPush.FilterFlags = interop::CullFilterDoubleSided;
                PassCmd.PushComputeConstants(Pipelines.CullPipeline, &MainPush, sizeof(MainPush), 0);
                PassCmd.Dispatch(GroupCountX, 1, 1);
            }

            // Main View Slot 6: Toon instances drawn again as inverted-hull outlines
            if (OutlineInstanceCount > 0u) {
                MainPush.CountElementIndex = interop::IndirectViewOutline;
                MainPush.IndirectBaseOffset = interop::IndirectViewOutline * IndirectSliceCapacity;
                MainPush.FilterFlags = interop::CullFilterOutline;
                PassCmd.PushComputeConstants(Pipelines.CullPipeline, &MainPush, sizeof(MainPush), 0);
                PassCmd.Dispatch(GroupCountX, 1, 1);
            }

            // Main View Slot 7: Toon hair instances re-drawn to tag the prepass stencil
            if (RunSeeThrough) {
                MainPush.CountElementIndex = interop::IndirectViewHairStencil;
                MainPush.IndirectBaseOffset = interop::IndirectViewHairStencil * IndirectSliceCapacity;
                MainPush.FilterFlags = interop::CullFilterHairStencil;
                PassCmd.PushComputeConstants(Pipelines.CullPipeline, &MainPush, sizeof(MainPush), 0);
                PassCmd.Dispatch(GroupCountX, 1, 1);
            }
        }
    );
}

void Renderer::ImplState::AddShadowPasses(FrameState& F) {
    u32& PbrInstanceCount = F.PbrInstanceCount;
    u32& RingSlot = F.RingSlot;
    u32& ActiveCascadeCount = F.ActiveCascadeCount;
    std::array<core::Mat4, 4>& CascadeMatrices = F.CascadeMatrices;
    RgBufferHandle& RgInstances = F.RgInstances;
    RgBufferHandle& RgMaterials = F.RgMaterials;
    RgBufferHandle& RgSkinVtx = F.RgSkinVtx;
    RgBufferHandle& RgBones = F.RgBones;
    RgBufferHandle& RgMorphDeltas = F.RgMorphDeltas;
    RgBufferHandle& RgActiveMorphs = F.RgActiveMorphs;
    RgTextureHandle& RgShadowArray = F.RgShadowArray;
    RgTextureHandle& RgLocalShadowAtlas = F.RgLocalShadowAtlas;
    RgBufferHandle& RgIndirect = F.RgIndirect;
    RgBufferHandle& RgCounts = F.RgCounts;
    RgBufferHandle& RgExtraVtx = F.RgExtraVtx;
    u32& IndirectSliceCapacity = F.IndirectSliceCapacity;
    std::vector<LocalShadowView>& FrameLocalShadowViews = F.FrameLocalShadowViews;

    // Pass 3..6: Directional Cascaded Shadow Map Depth Passes
    const u32 ShadowResolution = ShadowMapResolution;
    for (u32 CascadeIdx = 0; CascadeIdx < ActiveCascadeCount; ++CascadeIdx) {
        const core::Mat4 CascadeMatrix = CascadeMatrices[CascadeIdx];
        Graph.AddPass(
            "CsmShadowPass_" + std::to_string(CascadeIdx),
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteDepthSubresource(RgShadowArray, 0, CascadeIdx, true, 1.0f);
                Builder.ReadBuffer(RgInstances, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgMaterials, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgExtraVtx, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgSkinVtx, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgBones, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgMorphDeltas, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgActiveMorphs, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgIndirect, rhi::ResourceState::IndirectArgument);
                Builder.ReadBuffer(RgCounts, rhi::ResourceState::IndirectArgument);
            },
            [this, RingSlot, CascadeIdx, CascadeMatrix, ShadowResolution, PbrInstanceCount, IndirectSliceCapacity](
                rhi::CommandList& PassCmd
            ) {
                if (PbrInstanceCount == 0u) {
                    return;
                }
                PassCmd.SetViewportAndScissor(ShadowResolution, ShadowResolution, true);
                PassCmd.BindGraphicsPipeline(Pipelines.ShadowPipeline);
                PassCmd.BindVertexBuffer(AssetCache.GetVertexBuffer());
                PassCmd.BindIndexBufferU32(AssetCache.GetIndexBuffer());

                ShadowPushConstants Push{};
                Push.LightViewProj = CascadeMatrix;
                Push.InstanceBufferBindless = InstanceBindless[RingSlot];
                Push.MaterialBufferBindless = AssetCache.GetMaterialBindlessIndex();
                Push.ExtraVertexBufferBindless = AssetCache.GetExtraVertexBindlessIndex();
                Push.SkinVertexBufferBindless = AssetCache.GetSkinVertexBindlessIndex();
                Push.BonePaletteBufferBindless = BonePaletteBindless[RingSlot];
                Push.MorphDeltaBufferBindless = AssetCache.GetMorphDeltaBindlessIndex();
                Push.ActiveMorphBufferBindless = ActiveMorphBindless[RingSlot];
                PassCmd.PushConstants(Pipelines.ShadowPipeline, &Push, sizeof(Push), 0);

                const u64 CmdOffset =
                    static_cast<u64>(CascadeIdx) * IndirectSliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand);
                PassCmd.DrawIndexedIndirectCount(
                    IndirectBuffers[RingSlot],
                    CmdOffset,
                    DrawCountBuffers[RingSlot],
                    CascadeIdx * sizeof(u32),
                    PbrInstanceCount
                );
                ++LastStats.DrawCalls;
                LastStats.IndirectDrawMaxCount += PbrInstanceCount;
            }
        );
    }

    // Pass 6a: spot light shadow atlas, one viewport tile per shadowed spot.
    if (!FrameLocalShadowViews.empty()) {
        RgLocalShadowAtlas =
            Graph.ImportTexture("LocalShadowAtlas", LocalShadowAtlasTex, LocalShadowAtlasState, 1u, 1u);
        LastStats.LocalShadowTiles = static_cast<u32>(FrameLocalShadowViews.size());
        Graph.AddPass(
            "LocalShadowAtlasPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteDepthSubresource(RgLocalShadowAtlas, 0, 0, true, 1.0f);
                Builder.ReadBuffer(RgInstances, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgMaterials, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgExtraVtx, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgSkinVtx, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgBones, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgMorphDeltas, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgActiveMorphs, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgIndirect, rhi::ResourceState::IndirectArgument);
                Builder.ReadBuffer(RgCounts, rhi::ResourceState::IndirectArgument);
            },
            [this, RingSlot, PbrInstanceCount, IndirectSliceCapacity, FrameLocalShadowViews](
                rhi::CommandList& PassCmd
            ) {
                if (PbrInstanceCount == 0u) {
                    return;
                }
                PassCmd.BindGraphicsPipeline(Pipelines.ShadowPipeline);
                PassCmd.BindVertexBuffer(AssetCache.GetVertexBuffer());
                PassCmd.BindIndexBufferU32(AssetCache.GetIndexBuffer());
                for (u32 TileIdx = 0; TileIdx < static_cast<u32>(FrameLocalShadowViews.size()); ++TileIdx) {
                    const ImplState::LocalShadowView& View = FrameLocalShadowViews[TileIdx];
                    PassCmd.SetViewportRect(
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
                    PassCmd.PushConstants(Pipelines.ShadowPipeline, &Push, sizeof(Push), 0);

                    const u32 Slot = interop::IndirectViewLocalShadow0 + TileIdx;
                    const u64 CmdOffset =
                        static_cast<u64>(Slot) * IndirectSliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand);
                    PassCmd.DrawIndexedIndirectCount(
                        IndirectBuffers[RingSlot],
                        CmdOffset,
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
    CameraData& Cam = F.Cam;
    RgTextureHandle& RgPrepassDepth = F.RgPrepassDepth;
    std::array<RgTextureHandle, 2>& RgScreenOcclusion = F.RgScreenOcclusion;
    RgBufferHandle& RgIndirect = F.RgIndirect;
    RgBufferHandle& RgCounts = F.RgCounts;
    u32& IndirectSliceCapacity = F.IndirectSliceCapacity;

    // Pass 6b (Optional): Depth / Stencil Prepass for Toon screen-space effects. Rendered into
    // a dedicated D32FloatS8Uint target (the forward pass keeps its own depth buffer) with the
    // same jittered view-projection, so rim-light / bangs-shadow lookups align per pixel.
    if (RunDepthPrepass) {
        RgPrepassDepth = Graph.ImportTexture("DepthStencilPrepass", PrepassDepth, PrepassDepthState);
        LastStats.DepthPrepassRendered = true;
        Graph.AddPass(
            "DepthStencilPrepass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteDepth(RgPrepassDepth, true, 1.0f);
                DeclarePbrGeometryReads(F, Builder);
                Builder.ReadBuffer(RgIndirect, rhi::ResourceState::IndirectArgument);
                Builder.ReadBuffer(RgCounts, rhi::ResourceState::IndirectArgument);
            },
            [this,
             RingSlot,
             ViewW,
             ViewH,
             PbrInstanceCount,
             IndirectSliceCapacity,
             HasDoubleSidedInstances,
             RunSeeThrough](rhi::CommandList& PassCmd) {
                if (PbrInstanceCount == 0u) {
                    return;
                }
                PassCmd.SetViewportAndScissor(ViewW, ViewH, true);
                PassCmd.BindVertexBuffer(AssetCache.GetVertexBuffer());
                PassCmd.BindIndexBufferU32(AssetCache.GetIndexBuffer());

                PbrPushConstants Push{};
                Push.GlobalsBufferBindless = GlobalsBindless[RingSlot];
                Push.InstanceBufferBindless = InstanceBindless[RingSlot];
                Push.PassFlags = interop::PassFlagNoSceneDepth;

                const auto DrawView = [&](rhi::GraphicsPipelineHandle Pipeline, u32 ViewSlot) {
                    PassCmd.BindGraphicsPipeline(Pipeline);
                    PassCmd.PushConstants(Pipeline, &Push, sizeof(Push), 0);
                    PassCmd.DrawIndexedIndirectCount(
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
                if (RunSeeThrough) {
                    // Hair re-drawn at equal depth: stencil = StencilRefHair where bangs are front-most.
                    DrawView(Pipelines.PrepassHairStencilPipeline, interop::IndirectViewHairStencil);
                }
            }
        );
    }

    // Pass 6c (Optional): screen-space AO + sun contact shadows from the prepass depth (ScreenOcclusion.slang),
    // then a depth-aware 4x4 denoise. The forward passes read the result at each pixel's own position.
    if (RunScreenOcclusion) {
        const RenderAmbientOcclusionSettings& AoCfg = ActiveScene.PostProcess.AmbientOcclusion;
        const f32 ContactLengthM = ActiveScene.Environment.ContactShadowLengthM;
        for (u32 Idx = 0; Idx < 2u; ++Idx) {
            RgScreenOcclusion[Idx] = Graph.ImportTexture(
                (Idx == 0u) ? "ScreenOcclusionRaw" : "ScreenOcclusion",
                this->ScreenOcclusion[Idx],
                ScreenOcclusionStates[Idx]
            );
        }
        LastStats.ScreenOcclusionRendered = true;

        ScreenOcclusionPushConstants OccPush{};
        OccPush.DepthBindless = PrepassDepthBindless;
        OccPush.SourceBindless = ScreenOcclusionBindless[0];
        OccPush.Flags =
            (AoCfg.Enabled ? ScreenOcclusionFlagAo : 0u) | (ContactLengthM > 0.0f ? ScreenOcclusionFlagContact : 0u);
        // A moving sample pattern only helps when TAA averages frames; otherwise it would flicker.
        OccPush.NoiseFrame = (ActiveScene.PostProcess.AntiAliasing == AntiAliasingMode::Taa)
            ? static_cast<u32>(TemporalFrame() % 64ULL)
            : 0u;
        OccPush.InvResolution =
            core::Vec2{1.0f / static_cast<f32>(std::max(1u, ViewW)), 1.0f / static_cast<f32>(std::max(1u, ViewH))};
        OccPush.NearPlane = Cam.NearPlane;
        OccPush.FarPlane = Cam.FarPlane;
        OccPush.TanHalfFovY = std::tan(Cam.FovYRadians * 0.5f);
        OccPush.TanHalfFovX = OccPush.TanHalfFovY * Cam.AspectRatio;
        OccPush.AoRadiusM = AoCfg.RadiusM;
        OccPush.AoFalloffRange = AoCfg.FalloffRange;
        OccPush.AoPower = AoCfg.Power;
        OccPush.AoSliceCount = std::clamp(AoCfg.SliceCount, 1u, 4u);
        OccPush.AoStepsPerSlice = std::clamp(AoCfg.StepsPerSlice, 1u, 8u);
        OccPush.ContactLengthM = ContactLengthM;
        // The shader's view space looks down +Z (engine view space negated along z).
        const core::Vec3 SunView = core::Vec3{Cam.ComputeCameraRelativeView() * core::Vec4{SafeSun, 0.0f}};
        OccPush.SunDirectionView = core::Vec4{glm::normalize(core::Vec3{SunView.x, SunView.y, -SunView.z}), 0.0f};
        OccPush.JitterNdc = ScreenJitterNdc;

        const RgTextureHandle RgOccRaw = RgScreenOcclusion[0];
        const RgTextureHandle RgOcc = RgScreenOcclusion[1];
        Graph.AddPass(
            "ScreenOcclusionPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(RgPrepassDepth, rhi::ResourceState::ShaderRead);
                Builder.WriteColor(RgOccRaw, false);
            },
            [this, ViewW, ViewH, OccPush](rhi::CommandList& PassCmd) {
                PassCmd.SetViewportAndScissor(ViewW, ViewH, false);
                PassCmd.BindGraphicsPipeline(Pipelines.ScreenOcclusionPipeline);
                PassCmd.PushConstants(Pipelines.ScreenOcclusionPipeline, &OccPush, sizeof(OccPush), 0);
                PassCmd.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );
        Graph.AddPass(
            "ScreenOcclusionDenoisePass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(RgPrepassDepth, rhi::ResourceState::ShaderRead);
                Builder.ReadTexture(RgOccRaw, rhi::ResourceState::ShaderRead);
                Builder.WriteColor(RgOcc, false);
            },
            [this, ViewW, ViewH, OccPush](rhi::CommandList& PassCmd) {
                PassCmd.SetViewportAndScissor(ViewW, ViewH, false);
                PassCmd.BindGraphicsPipeline(Pipelines.ScreenOcclusionDenoisePipeline);
                PassCmd.PushConstants(Pipelines.ScreenOcclusionDenoisePipeline, &OccPush, sizeof(OccPush), 0);
                PassCmd.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );
    }
}

void Renderer::ImplState::AddOpaquePass(FrameState& F) {
    u32& PbrInstanceCount = F.PbrInstanceCount;
    bool& HasDoubleSidedInstances = F.HasDoubleSidedInstances;
    u32& RingSlot = F.RingSlot;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    RgTextureHandle& RgViewportDepth = F.RgViewportDepth;
    RgBufferHandle& RgGlobals = F.RgGlobals;
    RgBufferHandle& RgInstances = F.RgInstances;
    RgBufferHandle& RgMaterials = F.RgMaterials;
    RgBufferHandle& RgSkinVtx = F.RgSkinVtx;
    RgBufferHandle& RgBones = F.RgBones;
    RgBufferHandle& RgMorphDeltas = F.RgMorphDeltas;
    RgBufferHandle& RgActiveMorphs = F.RgActiveMorphs;
    RgTextureHandle& RgHdrColor = F.RgHdrColor;
    RgTextureHandle& RgVelocity = F.RgVelocity;
    RgTextureHandle& RgShadowArray = F.RgShadowArray;
    RgTextureHandle& RgLocalShadowAtlas = F.RgLocalShadowAtlas;
    RgTextureHandle& RgPrepassDepth = F.RgPrepassDepth;
    std::array<RgTextureHandle, 2>& RgScreenOcclusion = F.RgScreenOcclusion;
    RgBufferHandle& RgIndirect = F.RgIndirect;
    RgBufferHandle& RgCounts = F.RgCounts;
    RgBufferHandle& RgExtraVtx = F.RgExtraVtx;
    u32& IndirectSliceCapacity = F.IndirectSliceCapacity;

    // Pass 7: HDR Opaque PBR + Skybox Pass (MRT: HdrSceneColor + VelocityBuffer + Depth)
    Graph.AddPass(
        "HdrPbrAndSkyboxPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteColor(RgHdrColor, true, core::Vec4{0.0f, 0.0f, 0.0f, 1.0f});
            Builder.WriteColor(RgVelocity, true, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
            Builder.WriteDepth(RgViewportDepth, true, 1.0f);
            if (RgPrepassDepth.IsValid()) {
                Builder.ReadTexture(RgPrepassDepth, rhi::ResourceState::ShaderRead);
            }
            if (RgScreenOcclusion[1].IsValid()) {
                Builder.ReadTexture(RgScreenOcclusion[1], rhi::ResourceState::ShaderRead);
            }
            Builder.ReadTexture(RgShadowArray, rhi::ResourceState::ShaderRead);
            if (RgLocalShadowAtlas.IsValid()) {
                Builder.ReadTexture(RgLocalShadowAtlas, rhi::ResourceState::ShaderRead);
            }
            Builder.ReadBuffer(RgGlobals, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(RgInstances, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(RgMaterials, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(RgExtraVtx, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(RgSkinVtx, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(RgBones, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(RgMorphDeltas, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(RgActiveMorphs, rhi::ResourceState::ShaderRead);
            Builder.ReadBuffer(RgIndirect, rhi::ResourceState::IndirectArgument);
            Builder.ReadBuffer(RgCounts, rhi::ResourceState::IndirectArgument);
        },
        [this, RingSlot, ViewW, ViewH, PbrInstanceCount, IndirectSliceCapacity, HasDoubleSidedInstances](
            rhi::CommandList& PassCmd
        ) {
            PassCmd.SetViewportAndScissor(ViewW, ViewH, true);

            if (PbrInstanceCount > 0u) {
                PassCmd.BindVertexBuffer(AssetCache.GetVertexBuffer());
                PassCmd.BindIndexBufferU32(AssetCache.GetIndexBuffer());

                PbrPushConstants PbrPush{};
                PbrPush.GlobalsBufferBindless = GlobalsBindless[RingSlot];
                PbrPush.InstanceBufferBindless = InstanceBindless[RingSlot];
                PbrPush.ExplicitInstanceIndex = 0;
                PbrPush.UseExplicitInstance = 0;

                PassCmd.BindGraphicsPipeline(Pipelines.PbrSingleSidedPipeline);
                PassCmd.PushConstants(Pipelines.PbrSingleSidedPipeline, &PbrPush, sizeof(PbrPush), 0);
                const u64 SingleOffset = static_cast<u64>(interop::IndirectViewMainSingleSided) *
                    IndirectSliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand);
                PassCmd.DrawIndexedIndirectCount(
                    IndirectBuffers[RingSlot],
                    SingleOffset,
                    DrawCountBuffers[RingSlot],
                    interop::IndirectViewMainSingleSided * sizeof(u32),
                    PbrInstanceCount
                );
                ++LastStats.DrawCalls;
                LastStats.IndirectDrawMaxCount += PbrInstanceCount;

                if (HasDoubleSidedInstances) {
                    PassCmd.BindGraphicsPipeline(Pipelines.PbrDoubleSidedPipeline);
                    PassCmd.PushConstants(Pipelines.PbrDoubleSidedPipeline, &PbrPush, sizeof(PbrPush), 0);
                    const u64 DoubleOffset = static_cast<u64>(interop::IndirectViewMainDoubleSided) *
                        IndirectSliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand);
                    PassCmd.DrawIndexedIndirectCount(
                        IndirectBuffers[RingSlot],
                        DoubleOffset,
                        DrawCountBuffers[RingSlot],
                        interop::IndirectViewMainDoubleSided * sizeof(u32),
                        PbrInstanceCount
                    );
                    ++LastStats.DrawCalls;
                    LastStats.IndirectDrawMaxCount += PbrInstanceCount;
                }
            }

            // Skybox background at depth == 1.0 (unflipped fullscreen triangle)
            PassCmd.SetViewportAndScissor(ViewW, ViewH, false);
            PassCmd.BindGraphicsPipeline(Pipelines.SkyboxPipeline);
            SkyboxPushConstants SkyPush{};
            SkyPush.GlobalsBufferBindless = GlobalsBindless[RingSlot];
            PassCmd.PushConstants(Pipelines.SkyboxPipeline, &SkyPush, sizeof(SkyPush), 0);
            PassCmd.Draw(3, 1, 0, 0);
            ++LastStats.DrawCalls;
        }
    );
}

void Renderer::ImplState::AddOutlineTransparentAndSeeThroughPasses(FrameState& F) {
    u32& PbrInstanceCount = F.PbrInstanceCount;
    std::vector<TransparentDrawItem>& TransparentDraws = F.TransparentDraws;
    std::vector<TransparentDrawItem>& SeeThroughDraws = F.SeeThroughDraws;
    u32& OutlineInstanceCount = F.OutlineInstanceCount;
    bool& RunSeeThrough = F.RunSeeThrough;
    RenderToonSettings& ToonCfg = F.ToonCfg;
    u32& RingSlot = F.RingSlot;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    RgTextureHandle& RgViewportDepth = F.RgViewportDepth;
    RgBufferHandle& RgGlobals = F.RgGlobals;
    RgBufferHandle& RgInstances = F.RgInstances;
    RgBufferHandle& RgMaterials = F.RgMaterials;
    RgBufferHandle& RgSkinVtx = F.RgSkinVtx;
    RgBufferHandle& RgBones = F.RgBones;
    RgBufferHandle& RgMorphDeltas = F.RgMorphDeltas;
    RgBufferHandle& RgActiveMorphs = F.RgActiveMorphs;
    RgTextureHandle& RgHdrColor = F.RgHdrColor;
    RgTextureHandle& RgVelocity = F.RgVelocity;
    RgTextureHandle& RgShadowArray = F.RgShadowArray;
    RgTextureHandle& RgLocalShadowAtlas = F.RgLocalShadowAtlas;
    RgTextureHandle& RgPrepassDepth = F.RgPrepassDepth;
    RgBufferHandle& RgIndirect = F.RgIndirect;
    RgBufferHandle& RgCounts = F.RgCounts;
    RgBufferHandle& RgExtraVtx = F.RgExtraVtx;
    u32& IndirectSliceCapacity = F.IndirectSliceCapacity;

    // Pass 7a (Optional): CharacterOutlinePass (inverted hull over the opaque Toon surfaces)
    if (OutlineInstanceCount > 0u) {
        LastStats.OutlineInstances = OutlineInstanceCount;
        Graph.AddPass(
            "CharacterOutlinePass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteColor(RgHdrColor, false);
                Builder.WriteColor(RgVelocity, false);
                Builder.WriteDepth(RgViewportDepth, false);
                DeclarePbrGeometryReads(F, Builder);
                Builder.ReadBuffer(RgIndirect, rhi::ResourceState::IndirectArgument);
                Builder.ReadBuffer(RgCounts, rhi::ResourceState::IndirectArgument);
            },
            [this, RingSlot, ViewW, ViewH, PbrInstanceCount, IndirectSliceCapacity](rhi::CommandList& PassCmd) {
                if (PbrInstanceCount == 0u) {
                    return;
                }
                PassCmd.SetViewportAndScissor(ViewW, ViewH, true);
                PassCmd.BindVertexBuffer(AssetCache.GetVertexBuffer());
                PassCmd.BindIndexBufferU32(AssetCache.GetIndexBuffer());

                PbrPushConstants Push{};
                Push.GlobalsBufferBindless = GlobalsBindless[RingSlot];
                Push.InstanceBufferBindless = InstanceBindless[RingSlot];
                Push.PassFlags = interop::PassFlagNoSceneDepth;
                PassCmd.BindGraphicsPipeline(Pipelines.CharacterOutlinePipeline);
                PassCmd.PushConstants(Pipelines.CharacterOutlinePipeline, &Push, sizeof(Push), 0);
                PassCmd.DrawIndexedIndirectCount(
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

    // Pass 7b (Optional): Sorted Back-to-Front AlphaMode::Blend Transparent PBR Pass
    // Binds single color attachment (HdrSceneColor) + DepthRead (DepthWrite=false) so velocity
    // MRT buffer is untouched and translucent visors/eye-highlights blend cleanly over sky &
    // opaque geometry.
    if (!TransparentDraws.empty()) {
        Graph.AddPass(
            "HdrTransparentPbrPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteColor(RgHdrColor, false);
                Builder.WriteDepth(RgViewportDepth, false);
                if (RgPrepassDepth.IsValid()) {
                    Builder.ReadTexture(RgPrepassDepth, rhi::ResourceState::ShaderRead);
                }
                Builder.ReadTexture(RgShadowArray, rhi::ResourceState::ShaderRead);
                if (RgLocalShadowAtlas.IsValid()) {
                    Builder.ReadTexture(RgLocalShadowAtlas, rhi::ResourceState::ShaderRead);
                }
                Builder.ReadBuffer(RgGlobals, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgInstances, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgMaterials, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgExtraVtx, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgSkinVtx, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgBones, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgMorphDeltas, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgActiveMorphs, rhi::ResourceState::ShaderRead);
            },
            [this, RingSlot, ViewW, ViewH, TransparentDraws](rhi::CommandList& PassCmd) {
                PassCmd.SetViewportAndScissor(ViewW, ViewH, true);
                PassCmd.BindVertexBuffer(AssetCache.GetVertexBuffer());
                PassCmd.BindIndexBufferU32(AssetCache.GetIndexBuffer());

                bool BoundDoubleSided = false;
                bool HasBoundPipeline = false;

                PbrPushConstants PbrPush{};
                PbrPush.GlobalsBufferBindless = GlobalsBindless[RingSlot];
                PbrPush.InstanceBufferBindless = InstanceBindless[RingSlot];
                PbrPush.UseExplicitInstance = 1u;
                PbrPush.PassFlags = interop::PassFlagNoScreenOcclusion;

                for (const TransparentDrawItem& Item : TransparentDraws) {
                    const rhi::GraphicsPipelineHandle DesiredPipe = Item.DoubleSided
                        ? Pipelines.PbrTransparentDoubleSidedPipeline
                        : Pipelines.PbrTransparentSingleSidedPipeline;
                    if (!HasBoundPipeline || BoundDoubleSided != Item.DoubleSided) {
                        PassCmd.BindGraphicsPipeline(DesiredPipe);
                        HasBoundPipeline = true;
                        BoundDoubleSided = Item.DoubleSided;
                    }
                    PbrPush.ExplicitInstanceIndex = Item.InstanceIndex;
                    PassCmd.PushConstants(DesiredPipe, &PbrPush, sizeof(PbrPush), 0);
                    PassCmd.DrawIndexed(Item.IndexCount, 1, Item.FirstIndex, Item.BaseVertex, 0);
                    ++LastStats.DrawCalls;
                }
            }
        );
    }

    // Pass 7c (Optional): Toon eye / eyebrow see-through over bangs. The prepass target is bound
    // as the (read-only in practice) depth/stencil attachment: depth test off, stencil ==
    // StencilRefHair, so only pixels whose front-most opaque surface is hair receive the blend.
    if (RunSeeThrough) {
        LastStats.SeeThroughDraws = static_cast<u32>(SeeThroughDraws.size());
        const f32 SeeThroughOpacity = std::clamp(ToonCfg.Shading.SeeThroughOpacity, 0.0f, 1.0f);
        Graph.AddPass(
            "ToonSeeThroughPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteColor(RgHdrColor, false);
                Builder.WriteDepth(RgPrepassDepth, false);
                Builder.ReadTexture(RgShadowArray, rhi::ResourceState::ShaderRead);
                if (RgLocalShadowAtlas.IsValid()) {
                    Builder.ReadTexture(RgLocalShadowAtlas, rhi::ResourceState::ShaderRead);
                }
                DeclarePbrGeometryReads(F, Builder);
            },
            [this, RingSlot, ViewW, ViewH, SeeThroughDraws, SeeThroughOpacity](rhi::CommandList& PassCmd) {
                PassCmd.SetViewportAndScissor(ViewW, ViewH, true);
                PassCmd.BindVertexBuffer(AssetCache.GetVertexBuffer());
                PassCmd.BindIndexBufferU32(AssetCache.GetIndexBuffer());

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
                        PassCmd.BindGraphicsPipeline(DesiredPipe);
                        HasBoundPipeline = true;
                        BoundDoubleSided = Item.DoubleSided;
                    }
                    Push.ExplicitInstanceIndex = Item.InstanceIndex;
                    PassCmd.PushConstants(DesiredPipe, &Push, sizeof(Push), 0);
                    PassCmd.DrawIndexed(Item.IndexCount, 1, Item.FirstIndex, Item.BaseVertex, 0);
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
    RgTextureHandle& RgViewportDepth = F.RgViewportDepth;
    RgBufferHandle& RgGlobals = F.RgGlobals;
    RgTextureHandle& RgHdrColor = F.RgHdrColor;
    RgTextureHandle& RgShadowArray = F.RgShadowArray;
    RgTextureHandle& RgLocalShadowAtlas = F.RgLocalShadowAtlas;

    // Pass 7d (Optional): volumetric fog. Froxel in-scatter -> front-to-back integration -> blended over the
    // HDR color with ray-marched spot beams. Runs before TAA so the temporal resolve also smooths the march noise.
    const u32 FogDepthBindless = ViewportCompositionMode ? ViewportDepthBindless : SceneDepthBindless;
    if (FogActive && FogDepthBindless != rhi::Device::InvalidBindlessIndex) {
        const u32 CurrIdx = FogCurrIdx;
        const u32 PrevIdx = 1u - CurrIdx;
        const RgBufferHandle RgFogCurr =
            Graph.ImportBuffer("FogScatterCurr", FogScatter[CurrIdx], FogScatterStates[CurrIdx]);
        const RgBufferHandle RgFogPrev =
            Graph.ImportBuffer("FogScatterPrev", FogScatter[PrevIdx], FogScatterStates[PrevIdx]);
        const RgBufferHandle RgFogIntegrated =
            Graph.ImportBuffer("FogIntegrated", this->FogIntegrated, FogIntegratedState);
        const RgBufferHandle RgFogParams =
            Graph.ImportBuffer("FogParams", FogParamsRing.Buffers[RingSlot], rhi::ResourceState::ShaderRead);
        const GpuFogParams& FogParams = CpuFogParams;
        VolumetricPushConstants FogPush{};
        FogPush.GlobalsBufferBindless = GlobalsBindless[RingSlot];
        FogPush.FogParamsBindless = FogParamsRing.Bindless[RingSlot];
        FogPush.ScatterCurrBindless = FogScatterBindless[CurrIdx];
        FogPush.ScatterPrevBindless = FogScatterBindless[PrevIdx];
        FogPush.IntegratedBindless = FogIntegratedBindless;
        FogPush.DepthTextureBindless = FogDepthBindless;
        const bool StableFroxels = (FogParams.Flags & FogFlagStableFroxels) != 0u;
        FogPush.RawBindless = StableFroxels ? FogRawBindless : rhi::Device::InvalidBindlessIndex;
        const RgBufferHandle RgFogRaw =
            StableFroxels ? Graph.ImportBuffer("FogRaw", this->FogRaw, FogRawState) : RgBufferHandle{};
        const u32 GridX = FogParams.GridX;
        const u32 GridY = FogParams.GridY;
        const u32 GridZ = FogParams.GridZ;

        Graph.AddPass(
            "FogInjectPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadBuffer(RgGlobals, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgFogParams, rhi::ResourceState::ShaderRead);
                Builder.ReadTexture(RgShadowArray, rhi::ResourceState::ShaderRead);
                if (RgLocalShadowAtlas.IsValid()) {
                    Builder.ReadTexture(RgLocalShadowAtlas, rhi::ResourceState::ShaderRead);
                }
                if (StableFroxels) {
                    Builder.WriteBuffer(RgFogRaw, rhi::ResourceState::StorageReadWrite);
                } else {
                    Builder.ReadBuffer(RgFogPrev, rhi::ResourceState::ShaderRead);
                    Builder.WriteBuffer(RgFogCurr, rhi::ResourceState::StorageReadWrite);
                }
            },
            [this, FogPush, GridX, GridY, GridZ](rhi::CommandList& PassCmd) {
                PassCmd.BindComputePipeline(Pipelines.FogInjectPipeline);
                PassCmd.PushComputeConstants(Pipelines.FogInjectPipeline, &FogPush, sizeof(FogPush), 0);
                PassCmd.Dispatch((GridX + 7u) / 8u, (GridY + 7u) / 8u, GridZ);
            }
        );
        // StableFroxels: blend the reprojected history, clamped to the raw neighborhood, into the current froxels.
        if (StableFroxels) {
            Graph.AddPass(
                "FogTemporalPass",
                [&](RenderGraph::PassBuilder& Builder) {
                    Builder.ReadBuffer(RgGlobals, rhi::ResourceState::ShaderRead);
                    Builder.ReadBuffer(RgFogParams, rhi::ResourceState::ShaderRead);
                    Builder.ReadBuffer(RgFogRaw, rhi::ResourceState::ShaderRead);
                    Builder.ReadBuffer(RgFogPrev, rhi::ResourceState::ShaderRead);
                    Builder.WriteBuffer(RgFogCurr, rhi::ResourceState::StorageReadWrite);
                },
                [this, FogPush, GridX, GridY, GridZ](rhi::CommandList& PassCmd) {
                    PassCmd.BindComputePipeline(Pipelines.FogTemporalPipeline);
                    PassCmd.PushComputeConstants(Pipelines.FogTemporalPipeline, &FogPush, sizeof(FogPush), 0);
                    PassCmd.Dispatch((GridX + 7u) / 8u, (GridY + 7u) / 8u, GridZ);
                }
            );
            FogRawState = rhi::ResourceState::ShaderRead;
        }
        Graph.AddPass(
            "FogIntegratePass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadBuffer(RgFogParams, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgFogCurr, rhi::ResourceState::ShaderRead);
                Builder.WriteBuffer(RgFogIntegrated, rhi::ResourceState::StorageReadWrite);
            },
            [this, FogPush, GridX, GridY](rhi::CommandList& PassCmd) {
                PassCmd.BindComputePipeline(Pipelines.FogIntegratePipeline);
                PassCmd.PushComputeConstants(Pipelines.FogIntegratePipeline, &FogPush, sizeof(FogPush), 0);
                PassCmd.Dispatch((GridX + 7u) / 8u, (GridY + 7u) / 8u, 1u);
            }
        );
        Graph.AddPass(
            "FogApplyPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteColor(RgHdrColor, false);
                Builder.ReadTexture(RgViewportDepth, rhi::ResourceState::ShaderRead);
                Builder.ReadTexture(RgShadowArray, rhi::ResourceState::ShaderRead);
                if (RgLocalShadowAtlas.IsValid()) {
                    Builder.ReadTexture(RgLocalShadowAtlas, rhi::ResourceState::ShaderRead);
                }
                Builder.ReadBuffer(RgGlobals, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgFogParams, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgFogIntegrated, rhi::ResourceState::ShaderRead);
            },
            [this, FogPush, ViewW, ViewH](rhi::CommandList& PassCmd) {
                PassCmd.SetViewportAndScissor(ViewW, ViewH, false);
                PassCmd.BindGraphicsPipeline(Pipelines.FogApplyPipeline);
                PassCmd.PushConstants(Pipelines.FogApplyPipeline, &FogPush, sizeof(FogPush), 0);
                PassCmd.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );
        FogScatterStates[CurrIdx] = rhi::ResourceState::ShaderRead;
        FogScatterStates[PrevIdx] = rhi::ResourceState::ShaderRead;
        FogIntegratedState = rhi::ResourceState::ShaderRead;
        FogHistoryValid = true;
        LastStats.VolumetricFroxels = GridX * GridY * GridZ;
        LastStats.VolumetricBeams = FogParams.BeamCount;
    } else {
        FogHistoryValid = false;
    }
}

void Renderer::ImplState::AddTaaAndDofPasses(FrameState& F) {
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    CameraData& Cam = F.Cam;
    RgTextureHandle& RgViewportDepth = F.RgViewportDepth;
    RgTextureHandle& RgHdrColor = F.RgHdrColor;
    RgTextureHandle& RgVelocity = F.RgVelocity;
    RgTextureHandle& RgDofColor = F.RgDofColor;
    RgTextureHandle& RgResolvedHdr = F.RgResolvedHdr;
    u32& ResolvedHdrBindless = F.ResolvedHdrBindless;
    AntiAliasingMode& AaMode = F.AaMode;
    RenderPostProcessSettings& PostCfg = F.PostCfg;
    bool& RawDebugView = F.RawDebugView;

    // Pass 8 (Optional): Temporal Anti-Aliasing (TAA) Resolve Pass
    RgResolvedHdr = RgHdrColor;
    ResolvedHdrBindless = HdrSceneBindless;
    AaMode = ActiveScene.PostProcess.AntiAliasing;

    if (AaMode == AntiAliasingMode::Taa) {
        const u32 CurrIdx = static_cast<u32>(RenderedFrames % 2ULL);
        const u32 PrevIdx = 1u - CurrIdx;
        const RgTextureHandle RgTaaCurr =
            Graph.ImportTexture("TaaHistoryCurr", this->TaaHistory[CurrIdx], TaaHistoryStates[CurrIdx]);
        const RgTextureHandle RgTaaPrev =
            Graph.ImportTexture("TaaHistoryPrev", this->TaaHistory[PrevIdx], TaaHistoryStates[PrevIdx]);
        const bool ResetHistory = !TaaHistoryValid;

        Graph.AddPass(
            "TaaResolvePass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(RgHdrColor, rhi::ResourceState::ShaderRead);
                Builder.ReadTexture(RgVelocity, rhi::ResourceState::ShaderRead);
                Builder.ReadTexture(RgTaaPrev, rhi::ResourceState::ShaderRead);
                Builder.WriteColor(RgTaaCurr, false);
            },
            [this, ViewW, ViewH, PrevIdx, ResetHistory](rhi::CommandList& PassCmd) {
                PassCmd.SetViewportAndScissor(ViewW, ViewH, false);
                PassCmd.BindGraphicsPipeline(Pipelines.TaaPipeline);

                TaaPushConstants Push{};
                Push.CurrHdrBindless = HdrSceneBindless;
                Push.PrevHistoryBindless = TaaHistoryBindless[PrevIdx];
                Push.VelocityBindless = VelocityBindless;
                Push.ResetHistory = ResetHistory ? 1u : 0u;
                Push.InvResolution = core::Vec2{
                    1.0f / static_cast<f32>(std::max(1u, ViewW)),
                    1.0f / static_cast<f32>(std::max(1u, ViewH)),
                };
                Push.BlendFactor = 0.10f;
                PassCmd.PushConstants(Pipelines.TaaPipeline, &Push, sizeof(Push), 0);
                PassCmd.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );

        TaaHistoryStates[PrevIdx] = rhi::ResourceState::ShaderRead;
        // TaaHistory[CurrIdx] will be transitioned to ShaderRead by Histogram & ToneMap passes!
        TaaHistoryStates[CurrIdx] = rhi::ResourceState::ShaderRead;
        TaaHistoryValid = true;
        RgResolvedHdr = RgTaaCurr;
        ResolvedHdrBindless = TaaHistoryBindless[CurrIdx];
    } else {
        TaaHistoryValid = false;
    }

    // Data debug views (normals, material, occlusion, Toon terms) show raw shader values: no exposure, bloom,
    // depth of field or color grading, and a near-identity tone curve. Lit and CsmCascades keep the full look.
    PostCfg = ActiveScene.PostProcess;
    RawDebugView = IsRawDebugView(PostCfg.DebugViewMode);
    if (RawDebugView) {
        PostCfg.DepthOfField.Enabled = false;
        PostCfg.Bloom.Enabled = false;
        PostCfg.ColorGrading.Enabled = false;
        PostCfg.ToneMapper = ToneMapOperator::Neutral;
    }

    // Pass 8b (Optional): Physically based Bokeh Depth of Field (thin-lens CoC from scene depth)
    const RenderDepthOfFieldSettings& DofCfg = PostCfg.DepthOfField;
    const u32 DofDepthBindless = ViewportCompositionMode ? ViewportDepthBindless : SceneDepthBindless;
    if (DofCfg.Enabled && DofColor.IsValid() && DofDepthBindless != rhi::Device::InvalidBindlessIndex) {
        RgDofColor = Graph.ImportTexture("BokehDofColor", DofColor, DofColorState);
        LastStats.DepthOfFieldRendered = true;

        const f32 ViewHf = static_cast<f32>(std::max(1u, ViewH));
        const f32 SensorHeightM = std::max(DofCfg.SensorHeightMm, 1.0f) * 0.001f;
        const f32 FocalLengthM = (SensorHeightM * 0.5f) / std::max(std::tan(Cam.FovYRadians * 0.5f), 1e-3f);
        const f32 FocusDistanceM = std::max(DofCfg.FocusDistanceM, FocalLengthM + 0.01f);
        const f32 ApertureDiameterM = FocalLengthM / std::max(DofCfg.ApertureFStop, 0.1f);
        DofPushConstants DofPush{};
        DofPush.HdrTextureBindless = ResolvedHdrBindless;
        DofPush.DepthTextureBindless = DofDepthBindless;
        DofPush.InvResolution = core::Vec2{1.0f / static_cast<f32>(std::max(1u, ViewW)), 1.0f / ViewHf};
        DofPush.NearPlane = Cam.NearPlane;
        DofPush.FarPlane = Cam.FarPlane;
        DofPush.FocusDistance = FocusDistanceM;
        DofPush.CocPixelScale =
            (ApertureDiameterM * FocalLengthM / (FocusDistanceM - FocalLengthM)) / SensorHeightM * ViewHf;
        DofPush.MaxCocRadiusPixels =
            std::clamp(DofCfg.MaxCocRadiusPixels * ViewHf / std::max(1.0f, DofCfg.ReferenceHeightPixels), 1.0f, 32.0f);
        DofPush.RadiusStepScale = std::max(1.0f, DofPush.MaxCocRadiusPixels / 12.0f);

        const RgTextureHandle RgDofSource = RgResolvedHdr;
        Graph.AddPass(
            "BokehDepthOfFieldPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(RgDofSource, rhi::ResourceState::ShaderRead);
                Builder.ReadTexture(RgViewportDepth, rhi::ResourceState::ShaderRead);
                Builder.WriteColor(RgDofColor, false);
            },
            [this, ViewW, ViewH, DofPush](rhi::CommandList& PassCmd) {
                PassCmd.SetViewportAndScissor(ViewW, ViewH, false);
                PassCmd.BindGraphicsPipeline(Pipelines.DofPipeline);
                PassCmd.PushConstants(Pipelines.DofPipeline, &DofPush, sizeof(DofPush), 0);
                PassCmd.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );
        RgResolvedHdr = RgDofColor;
        ResolvedHdrBindless = DofColorBindless;
    }
}

void Renderer::ImplState::AddExposureAndBloomPasses(FrameState& F) {
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    std::array<RgTextureHandle, MaxBloomMips>& RgBloomDown = F.RgBloomDown;
    std::array<RgTextureHandle, MaxBloomMips>& RgBloomUp = F.RgBloomUp;
    u32& BloomLevelsUsed = F.BloomLevelsUsed;
    RgBufferHandle& RgHistogram = F.RgHistogram;
    RgBufferHandle& RgExposure = F.RgExposure;
    RgTextureHandle& RgResolvedHdr = F.RgResolvedHdr;
    u32& ResolvedHdrBindless = F.ResolvedHdrBindless;
    RenderPostProcessSettings& PostCfg = F.PostCfg;
    RgTextureHandle& RgBloomResult = F.RgBloomResult;
    u32& BloomResultBindless = F.BloomResultBindless;

    // Pass 9 & 10: Auto-Exposure Luminance Histogram + Temporal Adaptation Compute Passes
    const bool ForceInstant = !ExposureInitialized || PostCfg.ForceInstantExposure;
    const f32 FrameDt = std::clamp(ActiveScene.DeltaSeconds, 1.0f / 240.0f, 0.25f);

    Graph.AddPass(
        "LuminanceHistogramPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadTexture(RgResolvedHdr, rhi::ResourceState::ShaderRead);
            Builder.WriteBuffer(RgHistogram, rhi::ResourceState::StorageReadWrite);
        },
        [this, ViewW, ViewH, ResolvedHdrBindless](rhi::CommandList& PassCmd) {
            PassCmd.BindComputePipeline(Pipelines.HistogramBuildPipeline);
            ExposurePushConstants Push{};
            Push.HdrTextureBindless = ResolvedHdrBindless;
            Push.HistogramBufferBindless = HistogramBindless;
            Push.ExposureBufferBindless = ExposureBindless;
            Push.Width = ViewW;
            Push.Height = ViewH;
            PassCmd.PushComputeConstants(Pipelines.HistogramBuildPipeline, &Push, sizeof(Push), 0);
            PassCmd.Dispatch((ViewW + 15u) / 16u, (ViewH + 15u) / 16u, 1u);
        }
    );

    Graph.AddPass(
        "ExposureAdaptationPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteBuffer(RgHistogram, rhi::ResourceState::StorageReadWrite);
            Builder.WriteBuffer(RgExposure, rhi::ResourceState::StorageReadWrite);
        },
        [this, ViewW, ViewH, PostCfg, FrameDt, ForceInstant](rhi::CommandList& PassCmd) {
            PassCmd.BindComputePipeline(Pipelines.ExposureAdaptPipeline);
            ExposurePushConstants Push{};
            Push.HistogramBufferBindless = HistogramBindless;
            Push.ExposureBufferBindless = ExposureBindless;
            Push.Width = ViewW;
            Push.Height = ViewH;
            Push.DeltaSeconds = FrameDt;
            Push.AdaptationSpeed = std::max(0.1f, PostCfg.AdaptationSpeed);
            Push.TargetExposureScale = std::exp2(PostCfg.ExposureCompensationEv);
            Push.AutoExposureEnabled = PostCfg.AutoExposureEnabled ? 1u : 0u;
            Push.ManualExposureLinear = std::exp2(PostCfg.ExposureCompensationEv);
            Push.MinExposureScale =
                std::exp2(std::min(PostCfg.AutoExposureMinCompensationEv, PostCfg.AutoExposureMaxCompensationEv));
            Push.MaxExposureScale = std::exp2(PostCfg.AutoExposureMaxCompensationEv);
            Push.ForceInstantAdapt = ForceInstant ? 1u : 0u;
            PassCmd.PushComputeConstants(Pipelines.ExposureAdaptPipeline, &Push, sizeof(Push), 0);
            PassCmd.Dispatch(1u, 1u, 1u);
        }
    );
    ExposureInitialized = true;

    // Pass 10b (Optional): Mip-chain Dual-Kawase Bloom (prefilter -> downsample -> upsample)
    const RenderBloomSettings& BloomCfg = PostCfg.Bloom;
    BloomResultBindless = rhi::Device::InvalidBindlessIndex;
    if (BloomCfg.Enabled && BloomCfg.Intensity > 0.0f && BloomMipCount > 0u) {
        BloomLevelsUsed = std::clamp(BloomCfg.MipCount, 1u, BloomMipCount);
        LastStats.BloomMipsRendered = BloomLevelsUsed;
        for (u32 Level = 0; Level < BloomLevelsUsed; ++Level) {
            RgBloomDown[Level] = Graph.ImportTexture(
                "BloomDown" + std::to_string(Level),
                this->BloomDown[Level],
                BloomDownStates[Level]
            );
            RgBloomUp[Level] =
                Graph.ImportTexture("BloomUp" + std::to_string(Level), this->BloomUp[Level], BloomUpStates[Level]);
        }

        const auto AddBloomPass = [&](const std::string& PassName,
                                      RgTextureHandle Source,
                                      RgTextureHandle AddSource,
                                      RgTextureHandle Target,
                                      u32 TargetLevel,
                                      const BloomPushConstants& BloomPush) {
            const u32 TargetW = static_cast<u32>(BloomMipSize[TargetLevel].x);
            const u32 TargetH = static_cast<u32>(BloomMipSize[TargetLevel].y);
            Graph.AddPass(
                PassName,
                [&, Source, AddSource, Target](RenderGraph::PassBuilder& Builder) {
                    Builder.ReadTexture(Source, rhi::ResourceState::ShaderRead);
                    if (AddSource.IsValid()) {
                        Builder.ReadTexture(AddSource, rhi::ResourceState::ShaderRead);
                    }
                    if (BloomPush.Mode == 0u) {
                        Builder.ReadBuffer(RgExposure, rhi::ResourceState::ShaderRead);
                    }
                    Builder.WriteColor(Target, false);
                },
                [this, TargetW, TargetH, BloomPush](rhi::CommandList& PassCmd) {
                    PassCmd.SetViewportAndScissor(TargetW, TargetH, false);
                    PassCmd.BindGraphicsPipeline(Pipelines.BloomPipeline);
                    PassCmd.PushConstants(Pipelines.BloomPipeline, &BloomPush, sizeof(BloomPush), 0);
                    PassCmd.Draw(3, 1, 0, 0);
                    ++LastStats.DrawCalls;
                }
            );
        };

        BloomPushConstants Prefilter{};
        Prefilter.SourceTextureBindless = ResolvedHdrBindless;
        Prefilter.ExposureBufferBindless = ExposureBindless;
        Prefilter.Mode = 0u;
        Prefilter.SourceTexelSize = core::Vec2{
            1.0f / static_cast<f32>(std::max(1u, ViewW)),
            1.0f / static_cast<f32>(std::max(1u, ViewH)),
        };
        Prefilter.Threshold = std::max(BloomCfg.Threshold, 0.0f);
        Prefilter.SoftKnee = std::clamp(BloomCfg.SoftKnee, 0.0f, 1.0f);
        AddBloomPass("BloomPrefilterPass", RgResolvedHdr, RgTextureHandle{}, RgBloomDown[0], 0u, Prefilter);

        for (u32 Level = 1; Level < BloomLevelsUsed; ++Level) {
            BloomPushConstants Down{};
            Down.SourceTextureBindless = BloomDownBindless[Level - 1u];
            Down.Mode = 1u;
            Down.SourceTexelSize = core::Vec2{1.0f, 1.0f} / BloomMipSize[Level - 1u];
            AddBloomPass(
                "BloomDownsamplePass_" + std::to_string(Level),
                RgBloomDown[Level - 1u],
                RgTextureHandle{},
                RgBloomDown[Level],
                Level,
                Down
            );
        }

        RgBloomResult = RgBloomDown[0];
        BloomResultBindless = BloomDownBindless[0];
        for (u32 Step = 1; Step < BloomLevelsUsed; ++Step) {
            const u32 Level = BloomLevelsUsed - 1u - Step;
            const bool SourceIsDeepestDown = (Step == 1u);
            BloomPushConstants Up{};
            Up.SourceTextureBindless =
                SourceIsDeepestDown ? BloomDownBindless[Level + 1u] : BloomUpBindless[Level + 1u];
            Up.AddTextureBindless = BloomDownBindless[Level];
            Up.Mode = 2u;
            Up.SourceTexelSize = core::Vec2{1.0f, 1.0f} / BloomMipSize[Level + 1u];
            Up.Scatter = std::clamp(BloomCfg.Scatter, 0.0f, 1.0f);
            AddBloomPass(
                "BloomUpsamplePass_" + std::to_string(Level),
                SourceIsDeepestDown ? RgBloomDown[Level + 1u] : RgBloomUp[Level + 1u],
                RgBloomDown[Level],
                RgBloomUp[Level],
                Level,
                Up
            );
            RgBloomResult = RgBloomUp[Level];
            BloomResultBindless = BloomUpBindless[Level];
        }
    }
}

void Renderer::ImplState::AddToneMapPasses(FrameState& F) {
    bool& DoCapture = F.DoCapture;
    bool& HasDebugLines = F.HasDebugLines;
    bool& HasOverlay = F.HasOverlay;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    CameraData& Cam = F.Cam;
    core::Mat4& UnjitteredViewProj = F.UnjitteredViewProj;
    RgTextureHandle& RgViewportColor = F.RgViewportColor;
    bool& HasSelectionOutline = F.HasSelectionOutline;
    RgTextureHandle& RgLdrTemp = F.RgLdrTemp;
    RgBufferHandle& RgExposure = F.RgExposure;
    RgTextureHandle& RgResolvedHdr = F.RgResolvedHdr;
    u32& ResolvedHdrBindless = F.ResolvedHdrBindless;
    AntiAliasingMode& AaMode = F.AaMode;
    RenderPostProcessSettings& PostCfg = F.PostCfg;
    bool& RawDebugView = F.RawDebugView;
    RgTextureHandle& RgBloomResult = F.RgBloomResult;
    u32& BloomResultBindless = F.BloomResultBindless;

    // Pass 11: Tone Mapping (ACES / AgX / Khronos Neutral / GT) + Bloom composite + Color Grading
    const bool RunFxaa = (AaMode == AntiAliasingMode::Fxaa);
    RgLdrTemp = RunFxaa ? Graph.ImportTexture("LdrToneMappedTemp", LdrPostTemp, LdrTempState) : RgViewportColor;
    const bool FinalPassNeedsSideEffect = !RunFxaa && !HasSelectionOutline && !HasDebugLines && !HasOverlay &&
        !ViewportCompositionMode && !DoCapture && !RhiDevice.HasSwapchain();

    Graph.AddPass(
        "ToneMapPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadTexture(RgResolvedHdr, rhi::ResourceState::ShaderRead);
            if (RgBloomResult.IsValid()) {
                Builder.ReadTexture(RgBloomResult, rhi::ResourceState::ShaderRead);
            }
            Builder.ReadBuffer(RgExposure, rhi::ResourceState::ShaderRead);
            Builder.WriteColor(RgLdrTemp, false);
            if (FinalPassNeedsSideEffect) {
                Builder.MarkSideEffect();
            }
        },
        [this, ViewW, ViewH, ResolvedHdrBindless, BloomResultBindless, PostCfg, RawDebugView](
            rhi::CommandList& PassCmd
        ) {
            PassCmd.SetViewportAndScissor(ViewW, ViewH, false);
            PassCmd.BindGraphicsPipeline(Pipelines.ToneMapPipeline);

            ToneMapPushConstants Push{};
            Push.HdrTextureBindless = ResolvedHdrBindless;
            Push.ExposureBufferBindless = ExposureBindless;
            Push.ToneMapOperator = static_cast<u32>(PostCfg.ToneMapper);
            Push.TonyLutBindless = TonyLutBindless;
            Push.UseExposureBuffer = RawDebugView ? 0u : 1u;
            Push.ManualExposureScale = RawDebugView ? 1.0f : std::exp2(PostCfg.ExposureCompensationEv);
            Push.BloomTextureBindless = BloomResultBindless;
            Push.BloomIntensity = std::max(PostCfg.Bloom.Intensity, 0.0f);
            const RenderColorGradingSettings& Grading = PostCfg.ColorGrading;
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
            PassCmd.PushConstants(Pipelines.ToneMapPipeline, &Push, sizeof(Push), 0);
            PassCmd.Draw(3, 1, 0, 0);
            ++LastStats.DrawCalls;
        }
    );

    // Pass 12 (Optional): FXAA Anti-Aliasing Pass
    if (RunFxaa) {
        Graph.AddPass(
            "FxaaPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(RgLdrTemp, rhi::ResourceState::ShaderRead);
                Builder.WriteColor(RgViewportColor, false);
                if (!HasSelectionOutline && !HasDebugLines && !HasOverlay && !ViewportCompositionMode && !DoCapture &&
                    !RhiDevice.HasSwapchain()) {
                    Builder.MarkSideEffect();
                }
            },
            [this, ViewW, ViewH](rhi::CommandList& PassCmd) {
                PassCmd.SetViewportAndScissor(ViewW, ViewH, false);
                PassCmd.BindGraphicsPipeline(Pipelines.FxaaPipeline);

                FxaaPushConstants Push{};
                Push.SourceTextureBindless = LdrPostTempBindless;
                Push.Enabled = 1u;
                Push.InvResolution = core::Vec2{
                    1.0f / static_cast<f32>(std::max(1u, ViewW)),
                    1.0f / static_cast<f32>(std::max(1u, ViewH)),
                };
                PassCmd.PushConstants(Pipelines.FxaaPipeline, &Push, sizeof(Push), 0);
                PassCmd.Draw(3, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
        );
    }

    PrevCameraOrigin = Cam.WorldOrigin;
    PrevUnjitteredViewProj = UnjitteredViewProj;
    HasPrevCamera = true;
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
    RgTextureHandle& RgViewportColor = F.RgViewportColor;
    RgBufferHandle& RgGlobals = F.RgGlobals;
    RgBufferHandle& RgInstances = F.RgInstances;
    RgBufferHandle& RgMaterials = F.RgMaterials;
    RgBufferHandle& RgSkinVtx = F.RgSkinVtx;
    RgBufferHandle& RgBones = F.RgBones;
    RgBufferHandle& RgMorphDeltas = F.RgMorphDeltas;
    RgBufferHandle& RgActiveMorphs = F.RgActiveMorphs;
    RgTextureHandle& RgSelectionMask = F.RgSelectionMask;

    RgSelectionMask = Graph.ImportTexture("SelectionMask", SelectionMaskTex, SelectionMaskState);

    Graph.AddPass(
        "SelectionMaskPass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteColor(RgSelectionMask, true, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
            if (RgGlobals.IsValid()) {
                Builder.ReadBuffer(RgGlobals, rhi::ResourceState::ShaderRead);
            }
            if (RgInstances.IsValid()) {
                Builder.ReadBuffer(RgInstances, rhi::ResourceState::ShaderRead);
            }
            if (RgMaterials.IsValid()) {
                Builder.ReadBuffer(RgMaterials, rhi::ResourceState::ShaderRead);
            }
            if (RgSkinVtx.IsValid()) {
                Builder.ReadBuffer(RgSkinVtx, rhi::ResourceState::ShaderRead);
            }
            if (RgBones.IsValid()) {
                Builder.ReadBuffer(RgBones, rhi::ResourceState::ShaderRead);
            }
            if (RgMorphDeltas.IsValid()) {
                Builder.ReadBuffer(RgMorphDeltas, rhi::ResourceState::ShaderRead);
            }
            if (RgActiveMorphs.IsValid()) {
                Builder.ReadBuffer(RgActiveMorphs, rhi::ResourceState::ShaderRead);
            }
        },
        [this, RingSlot, ViewW, ViewH, UnjitteredViewProj, SelectedDraws](rhi::CommandList& PassCmd) {
            PassCmd.SetViewportAndScissor(ViewW, ViewH, true);
            PassCmd.BindGraphicsPipeline(Pipelines.SelectionMaskPipeline);
            PassCmd.BindVertexBuffer(AssetCache.GetVertexBuffer());
            PassCmd.BindIndexBufferU32(AssetCache.GetIndexBuffer());

            const u32 MaterialBufBindless = AssetCache.GetMaterialBindlessIndex();
            const u32 GlobalsBufBindless = GlobalsBindless[RingSlot];
            const u32 InstBufBindless = InstanceBindless[RingSlot];
            for (const SelectedOutlineDrawItem& Item : SelectedDraws) {
                SelectionOutlinePushConstants Push{};
                Push.Mvp = UnjitteredViewProj * Item.CamRelModel;
                Push.OutlineColor = core::Vec4{1.0f, 1.0f, 1.0f, Item.TintAlpha};
                Push.UvScale = Item.UvScale;
                Push.MaterialBufferBindless =
                    Item.UseMaterialAlphaMask ? MaterialBufBindless : rhi::Device::InvalidBindlessIndex;
                Push.MaterialIndex = Item.MaterialIndex;
                if (Item.UsePbrInstance) {
                    Push.GlobalsBufferBindless = GlobalsBufBindless;
                    Push.InstanceBufferBindless = InstBufBindless;
                    Push.InstanceIndex = Item.InstanceIndex;
                }
                PassCmd.PushConstants(Pipelines.SelectionMaskPipeline, &Push, sizeof(Push), 0);
                PassCmd.DrawIndexed(Item.IndexCount, 1, Item.FirstIndex, Item.BaseVertex, 0);
                ++LastStats.DrawCalls;
            }
        }
    );

    Graph.AddPass(
        "SelectionOutlinePass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.ReadTexture(RgSelectionMask, rhi::ResourceState::ShaderRead);
            Builder.WriteColor(RgViewportColor, false);
            if (!HasDebugLines && !HasOverlay && !ViewportCompositionMode && !DoCapture && !RhiDevice.HasSwapchain()) {
                Builder.MarkSideEffect();
            }
        },
        [this, ViewW, ViewH](rhi::CommandList& PassCmd) {
            PassCmd.SetViewportAndScissor(ViewW, ViewH, false);
            PassCmd.BindGraphicsPipeline(Pipelines.SelectionOutlinePipeline);

            SelectionOutlinePushConstants Push{};
            Push.OutlineColor = core::Vec4{1.0f, 0.58f, 0.10f, 0.95f};
            Push.InvResolution = core::Vec2{
                1.0f / static_cast<f32>(std::max(1u, ViewW)),
                1.0f / static_cast<f32>(std::max(1u, ViewH)),
            };
            Push.MaskTextureBindless = SelectionMaskBindless;
            Push.ThicknessPixels = 2.25f;
            PassCmd.PushConstants(Pipelines.SelectionOutlinePipeline, &Push, sizeof(Push), 0);
            PassCmd.Draw(3, 1, 0, 0);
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
    CameraData& Cam = F.Cam;
    rhi::BufferHandle& ActiveLineBuffer = F.ActiveLineBuffer;
    RgTextureHandle& RgViewportColor = F.RgViewportColor;
    RgTextureHandle& RgViewportDepth = F.RgViewportDepth;

    const RgBufferHandle RgDebugVb =
        Graph.ImportBuffer("DebugLineVB", ActiveLineBuffer, rhi::ResourceState::VertexAndIndexBuffer);

    Graph.AddPass(
        "DebugLinePass",
        [&](RenderGraph::PassBuilder& Builder) {
            Builder.WriteColor(RgViewportColor, false);
            Builder.WriteDepth(RgViewportDepth, false);
            Builder.ReadBuffer(RgDebugVb, rhi::ResourceState::VertexAndIndexBuffer);
            if (!HasOverlay && !ViewportCompositionMode && !DoCapture && !RhiDevice.HasSwapchain()) {
                Builder.MarkSideEffect();
            }
        },
        [this, ViewW, ViewH, Cam, ActiveLineBuffer, DepthLineVertexCount, OverlayLineVertexCount](
            rhi::CommandList& PassCmd
        ) {
            PassCmd.SetViewportAndScissor(ViewW, ViewH, true);

            GpuLinePushConstants LinePush{};
            LinePush.CameraRelativeViewProj = Cam.ComputeCameraRelativeViewProj();

            PassCmd.BindVertexBuffer(ActiveLineBuffer);
            if (DepthLineVertexCount > 0) {
                PassCmd.BindGraphicsPipeline(Pipelines.DebugLineDepthPipeline);
                PassCmd.PushConstants(Pipelines.DebugLineDepthPipeline, &LinePush, sizeof(LinePush), 0);
                PassCmd.Draw(DepthLineVertexCount, 1, 0, 0);
                ++LastStats.DrawCalls;
            }
            if (OverlayLineVertexCount > 0) {
                PassCmd.BindGraphicsPipeline(Pipelines.DebugLineOverlayPipeline);
                PassCmd.PushConstants(Pipelines.DebugLineOverlayPipeline, &LinePush, sizeof(LinePush), 0);
                PassCmd.Draw(OverlayLineVertexCount, 1, DepthLineVertexCount, 0);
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
    RgTextureHandle& RgSceneColor = F.RgSceneColor;
    RgTextureHandle& RgViewportColor = F.RgViewportColor;

    const u32 OutW = TargetWidth;
    const u32 OutH = TargetHeight;
    const bool ClearBg = ViewportCompositionMode;
    const u64 UploadedOverlayIndexCount = PendingOverlay.Indices.size();
    ActiveOverlayDisplayW = PendingOverlay.DisplayWidth;
    ActiveOverlayDisplayH = PendingOverlay.DisplayHeight;
    ActiveOverlayCommands = std::move(PendingOverlay.Commands);
    PendingOverlay.Clear();

    RgBufferHandle RgOverlayVb{};
    RgBufferHandle RgOverlayIb{};
    if (HasOverlay) {
        RgOverlayVb = Graph.ImportBuffer("OverlayVB", ActiveOverlayVb, rhi::ResourceState::VertexAndIndexBuffer);
        RgOverlayIb = Graph.ImportBuffer("OverlayIB", ActiveOverlayIb, rhi::ResourceState::VertexAndIndexBuffer);
    }

    Graph.AddPass(
        "Overlay2DPass",
        [&](RenderGraph::PassBuilder& Builder) {
            if (ViewportCompositionMode) {
                Builder.ReadTexture(RgViewportColor, rhi::ResourceState::ShaderRead);
            }
            if (HasOverlay) {
                Builder.ReadBuffer(RgOverlayVb, rhi::ResourceState::VertexAndIndexBuffer);
                Builder.ReadBuffer(RgOverlayIb, rhi::ResourceState::VertexAndIndexBuffer);
            }
            Builder.WriteColor(RgSceneColor, ClearBg, core::Vec4{0.09f, 0.10f, 0.12f, 1.0f});
            if (!DoCapture && !RhiDevice.HasSwapchain()) {
                Builder.MarkSideEffect();
            }
        },
        [this, OutW, OutH, HasOverlay, ActiveOverlayVb, ActiveOverlayIb, UploadedOverlayIndexCount](
            rhi::CommandList& PassCmd
        ) {
            PassCmd.SetViewportAndScissor(OutW, OutH, false);
            if (!HasOverlay) {
                return;
            }

            PassCmd.BindGraphicsPipeline(Pipelines.OverlayPipeline);
            PassCmd.BindVertexBuffer(ActiveOverlayVb);
            PassCmd.BindIndexBufferU32(ActiveOverlayIb);

            const f32 DispW = static_cast<f32>(std::max(1u, ActiveOverlayDisplayW > 0 ? ActiveOverlayDisplayW : OutW));
            const f32 DispH = static_cast<f32>(std::max(1u, ActiveOverlayDisplayH > 0 ? ActiveOverlayDisplayH : OutH));

            OverlayPushConstants Push{};
            Push.Scale = core::Vec2{2.0f / DispW, 2.0f / DispH};
            Push.Translate = core::Vec2{-1.0f, -1.0f};

            for (const OverlayDrawCmd& CmdItem : ActiveOverlayCommands) {
                if (CmdItem.IndexCount == 0 || CmdItem.ScissorWidth == 0 || CmdItem.ScissorHeight == 0) {
                    continue;
                }
                if (static_cast<u64>(CmdItem.FirstIndex) + CmdItem.IndexCount > UploadedOverlayIndexCount) {
                    continue;
                }
                const i64 X0 = std::clamp<i64>(CmdItem.ScissorX, 0, static_cast<i64>(OutW));
                const i64 Y0 = std::clamp<i64>(CmdItem.ScissorY, 0, static_cast<i64>(OutH));
                const i64 X1 = std::clamp<i64>(
                    static_cast<i64>(CmdItem.ScissorX) + CmdItem.ScissorWidth,
                    0,
                    static_cast<i64>(OutW)
                );
                const i64 Y1 = std::clamp<i64>(
                    static_cast<i64>(CmdItem.ScissorY) + CmdItem.ScissorHeight,
                    0,
                    static_cast<i64>(OutH)
                );
                if (X1 <= X0 || Y1 <= Y0) {
                    continue;
                }

                PassCmd.SetScissorRect(
                    static_cast<i32>(X0),
                    static_cast<i32>(Y0),
                    static_cast<u32>(X1 - X0),
                    static_cast<u32>(Y1 - Y0)
                );
                Push.BindlessTextureIndex = (CmdItem.BindlessTextureIndex == rhi::Device::InvalidBindlessIndex)
                    ? AssetCache.GetDefaultWhiteBindlessIndex()
                    : CmdItem.BindlessTextureIndex;
                PassCmd.PushConstants(Pipelines.OverlayPipeline, &Push, sizeof(Push), 0);
                PassCmd.DrawIndexed(CmdItem.IndexCount, 1, CmdItem.FirstIndex, CmdItem.VertexOffset, 0);
                ++LastStats.DrawCalls;
                ++LastStats.OverlayDrawCalls;
            }
        }
    );
}

void Renderer::ImplState::DeclarePbrGeometryReads(const FrameState& F, RenderGraph::PassBuilder& Builder) const {
    Builder.ReadBuffer(F.RgGlobals, rhi::ResourceState::ShaderRead);
    Builder.ReadBuffer(F.RgInstances, rhi::ResourceState::ShaderRead);
    Builder.ReadBuffer(F.RgMaterials, rhi::ResourceState::ShaderRead);
    Builder.ReadBuffer(F.RgExtraVtx, rhi::ResourceState::ShaderRead);
    Builder.ReadBuffer(F.RgSkinVtx, rhi::ResourceState::ShaderRead);
    Builder.ReadBuffer(F.RgBones, rhi::ResourceState::ShaderRead);
    Builder.ReadBuffer(F.RgMorphDeltas, rhi::ResourceState::ShaderRead);
    Builder.ReadBuffer(F.RgActiveMorphs, rhi::ResourceState::ShaderRead);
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
    RenderToonSettings& ToonCfg = F.ToonCfg;
    u32& RingSlot = F.RingSlot;
    u32& ViewW = F.ViewW;
    u32& ViewH = F.ViewH;
    CameraData& Cam = F.Cam;
    u32& ActiveCascadeCount = F.ActiveCascadeCount;
    core::Mat4& UnjitteredViewProj = F.UnjitteredViewProj;
    RgTextureHandle& RgSceneColor = F.RgSceneColor;
    RgTextureHandle& RgSceneDepth = F.RgSceneDepth;
    RgBufferHandle& RgReadback = F.RgReadback;
    RgTextureHandle& RgViewportColor = F.RgViewportColor;
    RgTextureHandle& RgViewportDepth = F.RgViewportDepth;
    bool& HasSelectionOutline = F.HasSelectionOutline;
    RgTextureHandle& RgHdrColor = F.RgHdrColor;
    RgTextureHandle& RgVelocity = F.RgVelocity;
    RgTextureHandle& RgShadowArray = F.RgShadowArray;
    RgTextureHandle& RgLocalShadowAtlas = F.RgLocalShadowAtlas;
    RgTextureHandle& RgLdrTemp = F.RgLdrTemp;
    RgTextureHandle& RgSelectionMask = F.RgSelectionMask;
    RgTextureHandle& RgPrepassDepth = F.RgPrepassDepth;
    std::array<RgTextureHandle, 2>& RgScreenOcclusion = F.RgScreenOcclusion;
    RgTextureHandle& RgDofColor = F.RgDofColor;
    std::array<RgTextureHandle, ImplState::MaxBloomMips>& RgBloomDown = F.RgBloomDown;
    std::array<RgTextureHandle, ImplState::MaxBloomMips>& RgBloomUp = F.RgBloomUp;
    u32& BloomLevelsUsed = F.BloomLevelsUsed;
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
    ToonCfg = Impl->ActiveScene.Toon;

    if (UsePbr) {
        if (!Impl->PreparePbrFrame(F)) {
            return false;
        }
    } else if (Mode != DemoSceneKind::Triangle && Impl->SelectedEntityId != 0ULL) {
        for (const RenderObject& Obj : Impl->ActiveScene.Objects) {
            if (Obj.EntityId != Impl->SelectedEntityId) {
                continue;
            }
            const GpuSubmeshDrawSlice ProcSlice =
                Impl->AssetCache.GetProceduralSlice(Obj.MeshKind, Obj.UseBindlessChecker);
            if (ProcSlice.IndexCount == 0u) {
                continue;
            }
            SelectedDraws.push_back(
                SelectedOutlineDrawItem{
                    .CamRelModel = Obj.BuildCameraRelativeModelMatrix(Impl->ActiveScene.Camera.WorldOrigin),
                    .FirstIndex = ProcSlice.FirstIndex,
                    .IndexCount = ProcSlice.IndexCount,
                    .BaseVertex = ProcSlice.BaseVertex,
                    .MaterialIndex = ProcSlice.MaterialIndex,
                    .UvScale = Obj.UvScale,
                    .TintAlpha = Obj.TintColor.w,
                    .UseMaterialAlphaMask = false,
                }
            );
        }
    }

    // 5. Begin RHI Command Recording (waits on InFlightFence for CurrentFrameSlot!)
    rhi::CommandList Cmd;
    if (!Impl->RhiDevice.BeginFrame(Cmd)) {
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

    Cam = Impl->ActiveScene.Camera;
    if (ViewH > 0) {
        Cam.AspectRatio = static_cast<f32>(ViewW) / static_cast<f32>(ViewH);
    }

    Impl->UploadDebugLinesAndOverlay(F);

    ActiveCascadeCount = 0;
    UnjitteredViewProj = Cam.ComputeCameraRelativeViewProj();

    if (UsePbr && !Impl->UploadPbrFrameData(F)) {
        return false;
    }

    Impl->LastStats = RenderFrameStats{};
    if (UsePbr) {
        Impl->LastStats.LocalLights = Impl->LastClusterStats.LightCount;
        Impl->LastStats.LightClustersNonEmpty = Impl->LastClusterStats.NonEmptyClusters;
        Impl->LastStats.MaxLightsPerCluster = Impl->LastClusterStats.MaxLightsPerCluster;
        Impl->LastStats.AvgLightsPerCluster = Impl->LastClusterStats.AvgLightsPerNonEmptyCluster;
    }
    Impl->Graph.Reset();

    RgSceneColor = Impl->Graph.ImportTexture("SceneColor", Impl->SceneColor, Impl->SceneColorState);
    RgSceneDepth = Impl->Graph.ImportTexture("SceneDepth", Impl->SceneDepth, Impl->SceneDepthState);
    RgReadback = Impl->Graph.ImportBuffer("ReadbackStaging", Impl->ReadbackBuffer, rhi::ResourceState::Undefined);

    RgViewportColor = Impl->ViewportCompositionMode
        ? Impl->Graph.ImportTexture("ViewportColor", Impl->ViewportColor, Impl->ViewportColorState)
        : RgSceneColor;
    RgViewportDepth = Impl->ViewportCompositionMode
        ? Impl->Graph.ImportTexture("ViewportDepth", Impl->ViewportDepth, Impl->ViewportDepthState)
        : RgSceneDepth;
    HasSelectionOutline = !SelectedDraws.empty();
    BloomLevelsUsed = 0;

    if (!UsePbr) {
        Impl->AddLegacyScenePasses(F);
    } else {
        Impl->ImportPbrResources(F);
        Impl->AddCullPasses(F);
        Impl->AddShadowPasses(F);
        Impl->AddPrepassAndOcclusionPasses(F);
        Impl->AddOpaquePass(F);
        Impl->AddOutlineTransparentAndSeeThroughPasses(F);
        Impl->AddVolumetricFogPasses(F);
        Impl->AddTaaAndDofPasses(F);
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
                Builder.ReadTexture(RgSceneColor, rhi::ResourceState::TransferSrc);
                Builder.WriteBuffer(RgReadback, rhi::ResourceState::TransferDst);
                Builder.MarkSideEffect();
            },
            [this](rhi::CommandList& PassCmd) {
                PassCmd.CopyTextureToBuffer(Impl->SceneColor, Impl->ReadbackBuffer);
            }
        );
    }

    if (Impl->RhiDevice.HasSwapchain()) {
        Impl->Graph.AddPass(
            "SwapchainPresentBlitPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(RgSceneColor, rhi::ResourceState::TransferSrc);
                Builder.MarkSideEffect();
            },
            [this](rhi::CommandList& PassCmd) {
                PassCmd.BlitToSwapchain(Impl->SceneColor);
            }
        );
    }

    if (!Impl->Graph.Compile()) {
        Impl->RhiDevice.CancelFrame();
        return false;
    }

    Impl->Graph.Execute(Cmd, Impl->RhiDevice);

    Impl->SceneColorState = Impl->Graph.GetFinalTextureState(RgSceneColor);
    Impl->SceneDepthState = Impl->Graph.GetFinalTextureState(RgSceneDepth);
    if (Impl->ViewportCompositionMode) {
        Impl->ViewportColorState = Impl->Graph.GetFinalTextureState(RgViewportColor);
        Impl->ViewportDepthState = Impl->Graph.GetFinalTextureState(RgViewportDepth);
    }
    if (RgHdrColor.IsValid()) {
        Impl->HdrColorState = Impl->Graph.GetFinalTextureState(RgHdrColor);
    }
    if (RgVelocity.IsValid()) {
        Impl->VelocityState = Impl->Graph.GetFinalTextureState(RgVelocity);
    }
    if (RgShadowArray.IsValid()) {
        Impl->ShadowArrayState = Impl->Graph.GetFinalTextureState(RgShadowArray);
    }
    if (RgLocalShadowAtlas.IsValid()) {
        Impl->LocalShadowAtlasState = Impl->Graph.GetFinalTextureState(RgLocalShadowAtlas);
    }
    if (RgLdrTemp.IsValid() && RgLdrTemp != RgViewportColor) {
        Impl->LdrTempState = Impl->Graph.GetFinalTextureState(RgLdrTemp);
    }
    if (RgSelectionMask.IsValid()) {
        Impl->SelectionMaskState = Impl->Graph.GetFinalTextureState(RgSelectionMask);
    }
    if (RgPrepassDepth.IsValid()) {
        Impl->PrepassDepthState = Impl->Graph.GetFinalTextureState(RgPrepassDepth);
    }
    for (u32 Idx = 0; Idx < 2u; ++Idx) {
        if (RgScreenOcclusion[Idx].IsValid()) {
            Impl->ScreenOcclusionStates[Idx] = Impl->Graph.GetFinalTextureState(RgScreenOcclusion[Idx]);
        }
    }
    if (RgDofColor.IsValid()) {
        Impl->DofColorState = Impl->Graph.GetFinalTextureState(RgDofColor);
    }
    for (u32 Level = 0; Level < BloomLevelsUsed; ++Level) {
        Impl->BloomDownStates[Level] = Impl->Graph.GetFinalTextureState(RgBloomDown[Level]);
        Impl->BloomUpStates[Level] = Impl->Graph.GetFinalTextureState(RgBloomUp[Level]);
    }

    if (!Impl->RhiDevice.EndFrame(Cmd)) {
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
    return Impl->ShaderEnv.ShaderDirectory.string();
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
    bool Ok = Impl->PipelineRecipes
                  .CompileShaders(Impl->RhiDevice, Impl->Compiler, Impl->ShaderEnv, FreshShaders, &Result.Diagnostics);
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
             {"avg_lights_per_non_empty_cluster", Impl->LastStats.AvgLightsPerCluster},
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
             {"spot_beam_raymarch", Impl->ActiveScene.Volumetrics.SpotBeamRaymarch},
             {"beam_method", SpotBeamMethodName(Impl->ActiveScene.Volumetrics.BeamMethod)},
             {"temporal_history", Impl->CpuFogParams.LightScales.w > 0.5f},
             {"stable_froxels", (Impl->CpuFogParams.Flags & FogFlagStableFroxels) != 0u},
             {"max_distance_m", Impl->CpuFogParams.DepthParams.y},
         }},
        {"shader_hot_reload",
         {
             {"shader_dir", Impl->ShaderEnv.ShaderDirectory.generic_string()},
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
             {"depth_prepass_rendered", Impl->LastStats.DepthPrepassRendered},
             {"screen_occlusion_rendered", Impl->LastStats.ScreenOcclusionRendered},
             {"depth_of_field_rendered", Impl->LastStats.DepthOfFieldRendered},
             {"color_grading_applied", Impl->LastStats.ColorGradingApplied},
             {"local_lights", Impl->LastStats.LocalLights},
             {"local_shadow_tiles", Impl->LastStats.LocalShadowTiles},
             {"volumetric_froxels", Impl->LastStats.VolumetricFroxels},
             {"volumetric_beams", Impl->LastStats.VolumetricBeams},
         }},
        {"toon",
         {
             {"ramp_atlas_revision", Impl->UploadedToonRampRevision},
             {"ramp_atlas_bindless", Impl->ToonRampAtlasBindless},
             {"matcap_bindless", Impl->ToonMatCapBindless},
             {"prepass_target_valid", Impl->PrepassDepth.IsValid()},
             {"color_lut_size", Impl->UploadedLutSize},
             {"bloom_mip_capacity", Impl->BloomMipCount},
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
