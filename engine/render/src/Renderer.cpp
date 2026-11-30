#include "plana/render/Renderer.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <nlohmann/json.hpp>
#include <vector>

#include "plana/asset/AssetFormat.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Log.h"
#include "plana/core/Profiler.h"
#include "plana/platform/FileSystem.h"
#include "plana/platform/Platform.h"
#include "plana/render/ProceduralGeometry.h"
#include "plana/rhi/ShaderCompiler.h"

namespace plana::render {

namespace {

struct TriangleVertex {
    core::Vec3 Position{};
    core::Vec3 Color{};
};

struct DebugLineGpuVertex {
    core::Vec3 Position{};
    core::Vec4 Color{};
};

// Legacy M1/M2 push constants (`Common.slang`, exact 128 bytes).
struct GpuDrawPushConstants {
    core::Mat4 CameraRelativeMvp{1.0f};
    core::Vec4 NormalCol0AndLightX{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 NormalCol1AndLightY{0.0f, 1.0f, 0.0f, 1.0f};
    core::Vec4 NormalCol2AndLightZ{0.0f, 0.0f, 1.0f, 0.0f};
    u32 BindlessTextureIndex = 0;
    u32 BindlessBufferIndex = 0;
    u32 TintRgba8 = 0xFFFFFFFFu;
    u32 Flags = 0;
};
static_assert(
    sizeof(GpuDrawPushConstants) == 128,
    "GpuDrawPushConstants must fit within Vulkan universal 128-byte push constant limit"
);

struct GpuLinePushConstants {
    core::Mat4 CameraRelativeViewProj{1.0f};
};

struct GpuActiveMorphChannel {
    u32 TargetIndex = 0;
    f32 Weight = 0.0f;
    f32 PrevWeight = 0.0f;
    u32 Reserved = 0;
};
static_assert(sizeof(GpuActiveMorphChannel) == 16, "GpuActiveMorphChannel must be 16 bytes");

// Matches `GpuInstanceData` in `PbrCommon.slang` (224 bytes).
struct GpuInstanceData {
    core::Mat4 CameraRelativeModel{1.0f};
    core::Mat4 PrevCameraRelativeModel{1.0f};
    core::Vec4 BoundingSphere{0.0f, 0.0f, 0.0f, 1.0f};
    core::Vec4 TintColor{1.0f, 1.0f, 1.0f, 1.0f};
    u32 FirstIndex = 0;
    u32 IndexCount = 0;
    i32 BaseVertex = 0;
    u32 MaterialIndex = 0;
    core::Vec2 UvScale{1.0f, 1.0f};
    u32 Flags = 0;
    u32 ExtraVertexBase = 0;
    u32 SkinVertexBase = 0;
    u32 BonePaletteOffset = 0;
    u32 PrevBonePaletteOffset = 0;
    u32 BoneCount = 0;
    u32 MorphDeltaBase = 0;
    u32 MorphVertexStride = 0;
    u32 ActiveMorphOffset = 0;
    u32 ActiveMorphCount = 0;
};
static_assert(sizeof(GpuInstanceData) == 224, "GpuInstanceData must be 224 bytes");

// Matches `GpuSceneGlobals` in `PbrCommon.slang` (672 bytes).
struct GpuSceneGlobals {
    core::Mat4 CameraRelativeViewProj{1.0f};
    core::Mat4 UnjitteredViewProj{1.0f};
    core::Mat4 PrevUnjitteredViewProj{1.0f};
    core::Mat4 InvViewProj{1.0f};
    std::array<core::Mat4, 4> CascadeViewProj{
        core::Mat4{1.0f},
        core::Mat4{1.0f},
        core::Mat4{1.0f},
        core::Mat4{1.0f},
    };
    core::Vec4 CascadeSplitsViewZ{12.0f, 28.0f, 55.0f, 85.0f};
    core::Vec4 SunDirectionAndIntensity{0.55f, 0.80f, 0.65f, 3.2f};
    core::Vec4 SunColorAndIblIntensity{1.0f, 0.96f, 0.90f, 1.0f};
    core::Vec4 SkyHorizonColor{0.58f, 0.74f, 0.94f, 1.0f};
    core::Vec4 SkyZenithColor{0.10f, 0.27f, 0.68f, 1.0f};
    core::Vec4 GroundAlbedoColor{0.14f, 0.13f, 0.12f, 1.0f};
    u32 IrradianceCubeBindless = rhi::Device::InvalidBindlessIndex;
    u32 PrefilteredCubeBindless = rhi::Device::InvalidBindlessIndex;
    u32 SkyCubeBindless = rhi::Device::InvalidBindlessIndex;
    u32 BrdfLutBindless = rhi::Device::InvalidBindlessIndex;
    u32 ShadowArrayBindless = rhi::Device::InvalidBindlessIndex;
    u32 CascadeCount = 4;
    u32 ExtraVertexBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 MaterialBufferBindless = rhi::Device::InvalidBindlessIndex;
    f32 ShadowNormalBias = 0.025f;
    f32 ShadowPcfRadius = 1.0f / 1024.0f;
    u32 DebugViewMode = 0;
    u32 SkinVertexBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 BonePaletteBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 MorphDeltaBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 ActiveMorphBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 Reserved3 = 0;
};
static_assert(sizeof(GpuSceneGlobals) == 672, "GpuSceneGlobals must be 672 bytes");

struct CullPushConstants {
    std::array<core::Vec4, 6> FrustumPlanes{};
    u32 InstanceCount = 0;
    u32 InstanceBufferBindless = 0;
    u32 IndirectBufferBindless = 0;
    u32 CountBufferBindless = 0;
    u32 CountElementIndex = 0;
    u32 IndirectBaseOffset = 0;
    u32 FilterFlags = 0;
    u32 CullingEnabled = 1;
};
static_assert(sizeof(CullPushConstants) == 128, "CullPushConstants must be 128 bytes");

struct ShadowPushConstants {
    core::Mat4 LightViewProj{1.0f};
    u32 InstanceBufferBindless = 0;
    u32 MaterialBufferBindless = 0;
    u32 ExtraVertexBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 SkinVertexBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 BonePaletteBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 MorphDeltaBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 ActiveMorphBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 Reserved2 = 0;
};
static_assert(sizeof(ShadowPushConstants) == 96, "ShadowPushConstants must be 96 bytes");

struct IblBakePushConstants {
    core::Vec4 SunDirAndRoughness{0.55f, 0.80f, 0.65f, 0.0f};
    core::Vec4 ZenithColor{0.10f, 0.27f, 0.68f, 1.0f};
    core::Vec4 HorizonColor{0.58f, 0.74f, 0.94f, 1.0f};
    core::Vec4 GroundColor{0.14f, 0.13f, 0.12f, 1.0f};
    u32 Mode = 0;
    u32 FaceIndex = 0;
    u32 SourceCubeBindless = rhi::Device::InvalidBindlessIndex;
    u32 SampleCount = 64;
};
static_assert(sizeof(IblBakePushConstants) == 80, "IblBakePushConstants must be 80 bytes");

struct SkyboxPushConstants {
    u32 GlobalsBufferBindless = 0;
    u32 Reserved0 = 0;
    u32 Reserved1 = 0;
    u32 Reserved2 = 0;
};

struct PbrPushConstants {
    u32 GlobalsBufferBindless = 0;
    u32 InstanceBufferBindless = 0;
    u32 ExplicitInstanceIndex = 0;
    u32 UseExplicitInstance = 0;
};

struct ExposurePushConstants {
    u32 HdrTextureBindless = 0;
    u32 HistogramBufferBindless = 0;
    u32 ExposureBufferBindless = 0;
    u32 Width = 1;
    u32 Height = 1;
    f32 MinLogLum = -8.0f;
    f32 InvLogLumRange = 1.0f / 14.0f;
    f32 LogLumRange = 14.0f;
    f32 DeltaSeconds = 1.0f / 60.0f;
    f32 AdaptationSpeed = 3.0f;
    f32 TargetExposureScale = 1.0f;
    u32 AutoExposureEnabled = 1;
    f32 ManualExposureLinear = 1.0f;
    u32 ForceInstantAdapt = 0;
};

struct TaaPushConstants {
    u32 CurrHdrBindless = 0;
    u32 PrevHistoryBindless = 0;
    u32 VelocityBindless = 0;
    u32 ResetHistory = 0;
    core::Vec2 InvResolution{1.0f / 1280.0f, 1.0f / 720.0f};
    f32 BlendFactor = 0.10f;
    f32 Reserved0 = 0.0f;
};

struct ToneMapPushConstants {
    u32 HdrTextureBindless = 0;
    u32 ExposureBufferBindless = 0;
    u32 ToneMapOperator = 0;
    u32 UseExposureBuffer = 1;
    f32 ManualExposureScale = 1.0f;
    f32 Reserved0 = 0.0f;
    f32 Reserved1 = 0.0f;
    f32 Reserved2 = 0.0f;
};

struct FxaaPushConstants {
    u32 SourceTextureBindless = 0;
    u32 Enabled = 1;
    core::Vec2 InvResolution{1.0f / 1280.0f, 1.0f / 720.0f};
};

struct OverlayPushConstants {
    core::Vec2 Scale{1.0f, 1.0f};
    core::Vec2 Translate{-1.0f, -1.0f};
    u32 BindlessTextureIndex = rhi::Device::InvalidBindlessIndex;
    u32 Reserved0 = 0;
    u32 Reserved1 = 0;
    u32 Reserved2 = 0;
};

struct SelectionOutlinePushConstants {
    core::Mat4 Mvp{1.0f};
    core::Vec4 OutlineColor{1.0f, 0.58f, 0.10f, 0.95f};
    core::Vec2 InvResolution{1.0f / 1280.0f, 1.0f / 720.0f};
    core::Vec2 UvScale{1.0f, 1.0f};
    u32 MaskTextureBindless = rhi::Device::InvalidBindlessIndex;
    u32 MaterialBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 MaterialIndex = 0;
    f32 ThicknessPixels = 2.25f;
    u32 GlobalsBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 InstanceBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 InstanceIndex = 0;
    u32 Reserved0 = 0;
};
static_assert(
    sizeof(SelectionOutlinePushConstants) == 128,
    "SelectionOutlinePushConstants must fit within 128-byte push constant limit"
);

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
        const f32 NormLen = glm::length(core::Vec3{Plane.x, Plane.y, Plane.z});
        if (NormLen > 1e-6f) {
            Plane /= NormLen;
        }
    }
    return Planes;
}

void ComputeCascadedShadowMatrices(
    const CameraData& Cam,
    const core::Vec3& SafeSunDir,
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
        (std::abs(SafeSunDir.y) < 0.98f) ? core::Vec3{0.0f, 1.0f, 0.0f} : core::Vec3{0.0f, 0.0f, 1.0f};
    const core::Mat4 LightBasis = glm::lookAtRH(SafeSunDir, core::Vec3{0.0f, 0.0f, 0.0f}, LightUp);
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

std::filesystem::path ResolveShaderDir(const std::string& ConfiguredDir) {
    std::error_code Ec;
    if (!ConfiguredDir.empty()) {
        const std::filesystem::path Direct(ConfiguredDir);
        if (std::filesystem::exists(Direct / "PbrLit.slang", Ec)) {
            return Direct;
        }
    }

    const std::filesystem::path ExeDir(platform::VirtualFileSystem::GetExecutableDirectory());
    const std::filesystem::path Cwd = std::filesystem::current_path(Ec);
    const std::array<std::filesystem::path, 5> Candidates = {
#if defined(PLANA_SHADER_SOURCE_DIR)
        std::filesystem::path(PLANA_SHADER_SOURCE_DIR),
#else
        Cwd / "engine" / "render" / "shaders",
#endif
        Cwd / "engine" / "render" / "shaders",
        ExeDir / "shaders",
        Cwd / "shaders",
        Cwd.parent_path() / "shaders",
    };

    for (const auto& Dir : Candidates) {
        if (!Dir.empty() && std::filesystem::exists(Dir / "Common.slang", Ec) &&
            std::filesystem::exists(Dir / "PbrLit.slang", Ec)) {
            return Dir;
        }
    }
    for (const auto& Dir : Candidates) {
        if (!Dir.empty() && std::filesystem::exists(Dir / "Common.slang", Ec)) {
            return Dir;
        }
    }
    return {};
}

}  // namespace

struct Renderer::ImplState {
    static constexpr u32 FrameRingSlots = 2;
    static constexpr u32 MaxShadowCascades = 4;
    static constexpr u32 MaxIndirectViews = 6;  // 4 shadow cascades + 1 single-sided + 1 double-sided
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
    GpuAssetCache AssetCache;
    RenderGraph Graph;

    u32 TargetWidth = 0;
    u32 TargetHeight = 0;
    u32 ViewportWidth = 0;
    u32 ViewportHeight = 0;
    u32 RequestedViewportWidth = 0;
    u32 RequestedViewportHeight = 0;
    bool InspectorCompositionMode = false;

    // Final output & readback
    rhi::TextureHandle SceneColor{};
    rhi::TextureHandle SceneDepth{};
    rhi::BufferHandle ReadbackBuffer{};
    u32 SceneColorBindless = rhi::Device::InvalidBindlessIndex;
    rhi::ResourceState SceneColorState = rhi::ResourceState::Undefined;
    rhi::ResourceState SceneDepthState = rhi::ResourceState::Undefined;

    // Viewport-sized M3 HDR / TAA / LDR targets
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
    core::Vec3 BakedSunDir{0.0f, 1.0f, 0.0f};
    core::Vec3 BakedZenith{-1.0f, -1.0f, -1.0f};
    core::Vec3 BakedHorizon{-1.0f, -1.0f, -1.0f};
    core::Vec3 BakedGround{-1.0f, -1.0f, -1.0f};

    // Samplers
    rhi::SamplerHandle NearestRepeatSampler{};
    rhi::SamplerHandle MaterialAnisoSampler{};
    rhi::SamplerHandle LinearClampSampler{};
    rhi::SamplerHandle ShadowCompareSampler{};

    // Legacy M1/M2 resources (preserved bit-exact for existing golden tests)
    rhi::BufferHandle TriangleVertexBuffer{};
    rhi::ShaderHandle TriangleVs{};
    rhi::ShaderHandle TriangleFs{};
    rhi::GraphicsPipelineHandle TrianglePipeline{};

    ProceduralGeometryAtlas GeometryAtlas{};
    rhi::BufferHandle MeshVertexBuffer{};
    rhi::BufferHandle MeshIndexBuffer{};
    rhi::ShaderHandle CubeVs{};
    rhi::ShaderHandle CubeFs{};
    rhi::GraphicsPipelineHandle CubePipeline{};
    rhi::ShaderReflection CubeVsReflection{};
    rhi::ShaderReflection CubeFsReflection{};
    rhi::TextureHandle CheckerTexture{};
    rhi::BufferHandle PaletteStorageBuffer{};
    u32 CheckerBindlessIndex = rhi::Device::InvalidBindlessIndex;
    u32 PaletteBindlessIndex = rhi::Device::InvalidBindlessIndex;

    // Debug Line pipelines & buffers
    rhi::ShaderHandle DebugLineVs{};
    rhi::ShaderHandle DebugLineFs{};
    rhi::GraphicsPipelineHandle DebugLineDepthPipeline{};
    rhi::GraphicsPipelineHandle DebugLineOverlayPipeline{};
    std::array<rhi::BufferHandle, FrameRingSlots> DebugLineBuffers{};
    usize DebugLineVertexCapacity = InitialMaxDebugLineVertices;

    // M3 PBR / Compute / PostProcess / Overlay shaders & pipelines
    rhi::ShaderHandle CullCs{};
    rhi::ComputePipelineHandle CullPipeline{};

    rhi::ShaderHandle ShadowVs{};
    rhi::ShaderHandle ShadowFs{};
    rhi::GraphicsPipelineHandle ShadowPipeline{};

    rhi::ShaderHandle IblBakeVs{};
    rhi::ShaderHandle IblBakeFs{};
    rhi::GraphicsPipelineHandle IblCubeBakePipeline{};
    rhi::GraphicsPipelineHandle IblBrdfLutPipeline{};

    rhi::ShaderHandle PbrVs{};
    rhi::ShaderHandle PbrFs{};
    rhi::ShaderHandle PbrTransparentFs{};
    rhi::GraphicsPipelineHandle PbrSingleSidedPipeline{};
    rhi::GraphicsPipelineHandle PbrDoubleSidedPipeline{};
    rhi::GraphicsPipelineHandle PbrTransparentSingleSidedPipeline{};
    rhi::GraphicsPipelineHandle PbrTransparentDoubleSidedPipeline{};

    rhi::ShaderHandle SkyboxVs{};
    rhi::ShaderHandle SkyboxFs{};
    rhi::GraphicsPipelineHandle SkyboxPipeline{};

    rhi::ShaderHandle HistogramBuildCs{};
    rhi::ShaderHandle ExposureAdaptCs{};
    rhi::ComputePipelineHandle HistogramBuildPipeline{};
    rhi::ComputePipelineHandle ExposureAdaptPipeline{};

    rhi::ShaderHandle TaaVs{};
    rhi::ShaderHandle TaaFs{};
    rhi::GraphicsPipelineHandle TaaPipeline{};

    rhi::ShaderHandle ToneMapVs{};
    rhi::ShaderHandle ToneMapFs{};
    rhi::GraphicsPipelineHandle ToneMapPipeline{};

    rhi::ShaderHandle FxaaVs{};
    rhi::ShaderHandle FxaaFs{};
    rhi::GraphicsPipelineHandle FxaaPipeline{};

    rhi::ShaderHandle OverlayVs{};
    rhi::ShaderHandle OverlayFs{};
    rhi::GraphicsPipelineHandle OverlayPipeline{};

    rhi::ShaderHandle SelectionMaskVs{};
    rhi::ShaderHandle SelectionMaskFs{};
    rhi::ShaderHandle SelectionOutlineVs{};
    rhi::ShaderHandle SelectionOutlineFs{};
    rhi::GraphicsPipelineHandle SelectionMaskPipeline{};
    rhi::GraphicsPipelineHandle SelectionOutlinePipeline{};
    u64 SelectedEntityId = 0;

    // M3 GPU Per-Frame Ring & Persistent Buffers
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

    bool EnsureDebugLineBufferCapacity(usize NeededVertices) {
        if (NeededVertices <= DebugLineVertexCapacity && DebugLineBuffers[0].IsValid()) {
            return true;
        }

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
                    .SizeBytes = NewCap * MaxIndirectViews * sizeof(rhi::DrawIndexedIndirectCommand),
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

    bool EnsureShadowMapArray(u32 DesiredResolution) {
        const u32 ClampedRes = std::clamp(DesiredResolution, 256u, 4096u);
        if (ShadowArrayTex.IsValid() && ShadowMapResolution == ClampedRes) {
            return true;
        }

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
                .Width = ClampedRes,
                .Height = ClampedRes,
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
        ShadowMapResolution = ClampedRes;
        ShadowArrayState = rhi::ResourceState::Undefined;
        return ShadowArrayBindless != rhi::Device::InvalidBindlessIndex;
    }

    bool RecreateViewportTargets(u32 NewViewW, u32 NewViewH) {
        NewViewW = std::max(1u, NewViewW);
        NewViewH = std::max(1u, NewViewH);
        if (HdrSceneColor.IsValid() && ViewportWidth == NewViewW && ViewportHeight == NewViewH) {
            return true;
        }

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
                .Usage = rhi::TextureUsage::DepthStencilAttachment,
                .DebugName = "ViewportDepthTarget",
            }
        );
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
                .Usage = rhi::TextureUsage::DepthStencilAttachment,
                .DebugName = "SceneDepthTarget",
            }
        );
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
            (InspectorCompositionMode && RequestedViewportWidth > 0) ? RequestedViewportWidth : NewWidth;
        const u32 DesiredViewH =
            (InspectorCompositionMode && RequestedViewportHeight > 0) ? RequestedViewportHeight : NewHeight;
        if (!RecreateViewportTargets(DesiredViewW, DesiredViewH)) {
            return false;
        }

        return SceneColor.IsValid() && SceneDepth.IsValid() && ReadbackBuffer.IsValid();
    }

    void BakeIblEnvironmentIfNeeded(const core::Vec3& SafeSunDir, const RenderEnvironmentSettings& Env) {
        const auto VecDiff = [](const core::Vec3& A, const core::Vec3& B) {
            return glm::length(A - B) > 0.005f;
        };
        if (!IblDirty && BrdfLutBaked && !VecDiff(SafeSunDir, BakedSunDir) &&
            !VecDiff(Env.SkyZenithColor, BakedZenith) && !VecDiff(Env.SkyHorizonColor, BakedHorizon) &&
            !VecDiff(Env.GroundColor, BakedGround)) {
            return;
        }

        PLANA_PROFILE_SCOPE("Renderer::BakeIblEnvironment");
        (void)RhiDevice.ImmediateSubmit([&](rhi::CommandList& BakeCmd) {
            // 1. Render SkyCube (4 mip levels x 6 faces)
            BakeCmd.TextureTransition(SkyCubeTex, rhi::ResourceState::Undefined, rhi::ResourceState::ColorAttachment);
            BakeCmd.BindGraphicsPipeline(IblCubeBakePipeline);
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
                    Push.SunDirAndRoughness = core::Vec4{SafeSunDir, 0.0f};
                    Push.ZenithColor = core::Vec4{Env.SkyZenithColor, 1.0f};
                    Push.HorizonColor = core::Vec4{Env.SkyHorizonColor, 1.0f};
                    Push.GroundColor = core::Vec4{Env.GroundColor, 1.0f};
                    Push.Mode = 0;
                    Push.FaceIndex = Face;
                    Push.SourceCubeBindless = SkyCubeBindless;
                    Push.SampleCount = 1;
                    BakeCmd.PushConstants(IblCubeBakePipeline, &Push, sizeof(Push), 0);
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
            BakeCmd.BindGraphicsPipeline(IblCubeBakePipeline);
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
                BakeCmd.PushConstants(IblCubeBakePipeline, &Push, sizeof(Push), 0);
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
            BakeCmd.BindGraphicsPipeline(IblCubeBakePipeline);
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
                    Push.SunDirAndRoughness = core::Vec4{SafeSunDir, Roughness};
                    Push.Mode = 2;
                    Push.FaceIndex = Face;
                    Push.SourceCubeBindless = SkyCubeBindless;
                    Push.SampleCount = 64;
                    BakeCmd.PushConstants(IblCubeBakePipeline, &Push, sizeof(Push), 0);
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
                BakeCmd.BindGraphicsPipeline(IblBrdfLutPipeline);

                IblBakePushConstants Push{};
                Push.Mode = 3;
                Push.SampleCount = 128;
                BakeCmd.PushConstants(IblBrdfLutPipeline, &Push, sizeof(Push), 0);
                BakeCmd.Draw(3, 1, 0, 0);
                BakeCmd.EndRendering();
                BakeCmd
                    .TextureTransition(BrdfLutTex, rhi::ResourceState::ColorAttachment, rhi::ResourceState::ShaderRead);
                BrdfLutBaked = true;
            }
        });

        BakedSunDir = SafeSunDir;
        BakedZenith = Env.SkyZenithColor;
        BakedHorizon = Env.SkyHorizonColor;
        BakedGround = Env.GroundColor;
        IblDirty = false;
    }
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

bool Renderer::Initialize(const RendererConfig& Config) {
    if (Impl->Initialized) {
        return true;
    }

    Impl->Config = Config;
    Impl->Assets = Config.Assets;
    Impl->LastStats = RenderFrameStats{};
    Impl->RenderedFrames = 0;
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
                .SizeBytes = 8 * sizeof(u32),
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

    const std::filesystem::path ShaderDir = ResolveShaderDir(Config.ShaderSearchDir);
    if (ShaderDir.empty()) {
        PLANA_LOG_ERROR("Renderer", "Could not locate Slang shader directory (Common.slang)");
        Shutdown();
        return false;
    }
    const std::vector<std::string> SearchPaths = {ShaderDir.string()};

    const auto CompileStage = [&](const char* ModuleName,
                                  const char* FileName,
                                  const char* EntryPoint,
                                  rhi::ShaderStage Stage,
                                  const char* DebugName,
                                  rhi::ShaderReflection* OutRefl = nullptr) -> rhi::ShaderHandle {
        const auto Blob = Impl->Compiler.Compile(
            rhi::ShaderCompileRequest{
                .ModuleName = ModuleName,
                .SourcePath = (ShaderDir / FileName).string(),
                .EntryPoint = EntryPoint,
                .Stage = Stage,
                .SearchPaths = SearchPaths,
            }
        );
        if (!Blob.Success) {
            PLANA_LOG_ERROR("Renderer", "Shader compile failed ({}:{}): {}", FileName, EntryPoint, Blob.Diagnostics);
            return {};
        }
        if (OutRefl != nullptr) {
            *OutRefl = Blob.Reflection;
        }
        return Impl->RhiDevice.CreateShader(Blob.SpirvWords, Stage, Blob.Reflection.SpirvEntryPoint, DebugName);
    };

    // 1. Legacy Triangle + LitCube + DebugLine shaders
    Impl->TriangleVs = CompileStage("Triangle", "Triangle.slang", "VertexMain", rhi::ShaderStage::Vertex, "TriangleVS");
    Impl->TriangleFs =
        CompileStage("Triangle", "Triangle.slang", "FragmentMain", rhi::ShaderStage::Fragment, "TriangleFS");
    Impl->CubeVs = CompileStage(
        "LitCube",
        "LitCube.slang",
        "VertexMain",
        rhi::ShaderStage::Vertex,
        "LitCubeVS",
        &Impl->CubeVsReflection
    );
    Impl->CubeFs = CompileStage(
        "LitCube",
        "LitCube.slang",
        "FragmentMain",
        rhi::ShaderStage::Fragment,
        "LitCubeFS",
        &Impl->CubeFsReflection
    );
    Impl->DebugLineVs =
        CompileStage("DebugLine", "DebugLine.slang", "VertexMain", rhi::ShaderStage::Vertex, "DebugLineVS");
    Impl->DebugLineFs =
        CompileStage("DebugLine", "DebugLine.slang", "FragmentMain", rhi::ShaderStage::Fragment, "DebugLineFS");

    // 2. M3 Shaders (Cull, Shadow, IBL, PBR, Skybox, Exposure, TAA, ToneMap, FXAA, Overlay2D)
    Impl->CullCs = CompileStage(
        "CullInstances",
        "CullInstances.slang",
        "ComputeMain",
        rhi::ShaderStage::Compute,
        "CullInstancesCS"
    );
    Impl->ShadowVs =
        CompileStage("ShadowDepth", "ShadowDepth.slang", "VertexMain", rhi::ShaderStage::Vertex, "ShadowDepthVS");
    Impl->ShadowFs =
        CompileStage("ShadowDepth", "ShadowDepth.slang", "FragmentMain", rhi::ShaderStage::Fragment, "ShadowDepthFS");
    Impl->IblBakeVs = CompileStage("IblBake", "IblBake.slang", "VertexMain", rhi::ShaderStage::Vertex, "IblBakeVS");
    Impl->IblBakeFs = CompileStage("IblBake", "IblBake.slang", "FragmentMain", rhi::ShaderStage::Fragment, "IblBakeFS");
    Impl->PbrVs = CompileStage("PbrLit", "PbrLit.slang", "VertexMain", rhi::ShaderStage::Vertex, "PbrLitVS");
    Impl->PbrFs = CompileStage("PbrLit", "PbrLit.slang", "FragmentMain", rhi::ShaderStage::Fragment, "PbrLitFS");
    Impl->PbrTransparentFs = CompileStage(
        "PbrLit",
        "PbrLit.slang",
        "FragmentMainTransparent",
        rhi::ShaderStage::Fragment,
        "PbrTransparentFS"
    );
    Impl->SkyboxVs = CompileStage("Skybox", "Skybox.slang", "VertexMain", rhi::ShaderStage::Vertex, "SkyboxVS");
    Impl->SkyboxFs = CompileStage("Skybox", "Skybox.slang", "FragmentMain", rhi::ShaderStage::Fragment, "SkyboxFS");
    Impl->HistogramBuildCs = CompileStage(
        "LuminanceHistogram",
        "LuminanceHistogram.slang",
        "BuildHistogram",
        rhi::ShaderStage::Compute,
        "LuminanceHistogramCS"
    );
    Impl->ExposureAdaptCs = CompileStage(
        "LuminanceHistogram",
        "LuminanceHistogram.slang",
        "AdaptExposure",
        rhi::ShaderStage::Compute,
        "AdaptExposureCS"
    );
    Impl->TaaVs =
        CompileStage("TaaResolve", "TaaResolve.slang", "VertexMain", rhi::ShaderStage::Vertex, "TaaResolveVS");
    Impl->TaaFs =
        CompileStage("TaaResolve", "TaaResolve.slang", "FragmentMain", rhi::ShaderStage::Fragment, "TaaResolveFS");
    Impl->ToneMapVs = CompileStage("ToneMap", "ToneMap.slang", "VertexMain", rhi::ShaderStage::Vertex, "ToneMapVS");
    Impl->ToneMapFs = CompileStage("ToneMap", "ToneMap.slang", "FragmentMain", rhi::ShaderStage::Fragment, "ToneMapFS");
    Impl->FxaaVs = CompileStage("Fxaa", "Fxaa.slang", "VertexMain", rhi::ShaderStage::Vertex, "FxaaVS");
    Impl->FxaaFs = CompileStage("Fxaa", "Fxaa.slang", "FragmentMain", rhi::ShaderStage::Fragment, "FxaaFS");
    Impl->OverlayVs =
        CompileStage("Overlay2D", "Overlay2D.slang", "VertexMain", rhi::ShaderStage::Vertex, "Overlay2DVS");
    Impl->OverlayFs =
        CompileStage("Overlay2D", "Overlay2D.slang", "FragmentMain", rhi::ShaderStage::Fragment, "Overlay2DFS");
    Impl->SelectionMaskVs = CompileStage(
        "SelectionOutline",
        "SelectionOutline.slang",
        "MaskVertexMain",
        rhi::ShaderStage::Vertex,
        "SelectionMaskVS"
    );
    Impl->SelectionMaskFs = CompileStage(
        "SelectionOutline",
        "SelectionOutline.slang",
        "MaskFragmentMain",
        rhi::ShaderStage::Fragment,
        "SelectionMaskFS"
    );
    Impl->SelectionOutlineVs = CompileStage(
        "SelectionOutline",
        "SelectionOutline.slang",
        "OutlineVertexMain",
        rhi::ShaderStage::Vertex,
        "SelectionOutlineVS"
    );
    Impl->SelectionOutlineFs = CompileStage(
        "SelectionOutline",
        "SelectionOutline.slang",
        "OutlineFragmentMain",
        rhi::ShaderStage::Fragment,
        "SelectionOutlineFS"
    );

    if (!Impl->TriangleVs.IsValid() || !Impl->TriangleFs.IsValid() || !Impl->CubeVs.IsValid() ||
        !Impl->CubeFs.IsValid() || !Impl->DebugLineVs.IsValid() || !Impl->DebugLineFs.IsValid() ||
        !Impl->CullCs.IsValid() || !Impl->ShadowVs.IsValid() || !Impl->ShadowFs.IsValid() ||
        !Impl->IblBakeVs.IsValid() || !Impl->IblBakeFs.IsValid() || !Impl->PbrVs.IsValid() || !Impl->PbrFs.IsValid() ||
        !Impl->PbrTransparentFs.IsValid() || !Impl->SkyboxVs.IsValid() || !Impl->SkyboxFs.IsValid() ||
        !Impl->HistogramBuildCs.IsValid() || !Impl->ExposureAdaptCs.IsValid() || !Impl->TaaVs.IsValid() ||
        !Impl->TaaFs.IsValid() || !Impl->ToneMapVs.IsValid() || !Impl->ToneMapFs.IsValid() || !Impl->FxaaVs.IsValid() ||
        !Impl->FxaaFs.IsValid() || !Impl->OverlayVs.IsValid() || !Impl->OverlayFs.IsValid() ||
        !Impl->SelectionMaskVs.IsValid() || !Impl->SelectionMaskFs.IsValid() || !Impl->SelectionOutlineVs.IsValid() ||
        !Impl->SelectionOutlineFs.IsValid()) {
        Shutdown();
        return false;
    }

    // Create Legacy Graphics Pipelines
    Impl->TrianglePipeline = Impl->RhiDevice.CreateGraphicsPipeline(
        rhi::GraphicsPipelineDesc{
            .VertexShader = Impl->TriangleVs,
            .FragmentShader = Impl->TriangleFs,
            .VertexAttributes =
                {
                    {.Location = 0, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 0},
                    {.Location = 1, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = sizeof(core::Vec3)},
                },
            .VertexStrideBytes = sizeof(TriangleVertex),
            .ColorAttachmentFormats = {rhi::Format::RGBA8Unorm},
            .DepthAttachmentFormat = rhi::Format::D32Float,
            .DepthTestEnable = false,
            .DepthWriteEnable = false,
            .Cull = rhi::CullMode::None,
            .PushConstantBytes = 0,
            .DebugName = "TrianglePipeline",
        }
    );

    const u32 ReflectedPushSize = std::max<u32>(
        {static_cast<u32>(sizeof(GpuDrawPushConstants)),
         Impl->CubeVsReflection.PushConstantBytes,
         Impl->CubeFsReflection.PushConstantBytes}
    );

    Impl->CubePipeline = Impl->RhiDevice.CreateGraphicsPipeline(
        rhi::GraphicsPipelineDesc{
            .VertexShader = Impl->CubeVs,
            .FragmentShader = Impl->CubeFs,
            .VertexAttributes =
                {
                    {.Location = 0, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 0},
                    {.Location = 1, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 12},
                    {.Location = 2, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 24},
                    {.Location = 3, .AttributeFormat = rhi::Format::RG32Float, .OffsetBytes = 36},
                },
            .VertexStrideBytes = sizeof(StaticMeshVertex),
            .ColorAttachmentFormats = {rhi::Format::RGBA8Unorm},
            .DepthAttachmentFormat = rhi::Format::D32Float,
            .DepthTestEnable = true,
            .DepthWriteEnable = true,
            .DepthCompare = rhi::CompareOp::LessOrEqual,
            .Cull = rhi::CullMode::Back,
            .PushConstantBytes = ReflectedPushSize,
            .DebugName = "LitProceduralPipeline",
        }
    );

    rhi::GraphicsPipelineDesc LinePipeDesc{
        .VertexShader = Impl->DebugLineVs,
        .FragmentShader = Impl->DebugLineFs,
        .VertexAttributes =
            {
                {.Location = 0, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 0},
                {.Location = 1, .AttributeFormat = rhi::Format::RGBA32Float, .OffsetBytes = 12},
            },
        .VertexStrideBytes = sizeof(DebugLineGpuVertex),
        .ColorAttachmentFormats = {rhi::Format::RGBA8Unorm},
        .DepthAttachmentFormat = rhi::Format::D32Float,
        .DepthTestEnable = true,
        .DepthWriteEnable = false,
        .DepthCompare = rhi::CompareOp::LessOrEqual,
        .Cull = rhi::CullMode::None,
        .Topology = rhi::PrimitiveTopology::LineList,
        .PushConstantBytes = sizeof(GpuLinePushConstants),
        .DebugName = "DebugLineDepthPipeline",
    };
    Impl->DebugLineDepthPipeline = Impl->RhiDevice.CreateGraphicsPipeline(LinePipeDesc);
    LinePipeDesc.DepthTestEnable = false;
    LinePipeDesc.DebugName = "DebugLineOverlayPipeline";
    Impl->DebugLineOverlayPipeline = Impl->RhiDevice.CreateGraphicsPipeline(LinePipeDesc);

    // Create M3 Compute & Graphics Pipelines
    Impl->CullPipeline = Impl->RhiDevice.CreateComputePipeline(
        rhi::ComputePipelineDesc{
            .ComputeShader = Impl->CullCs,
            .PushConstantBytes = sizeof(CullPushConstants),
            .DebugName = "GpuCullInstancesPipeline",
        }
    );
    Impl->HistogramBuildPipeline = Impl->RhiDevice.CreateComputePipeline(
        rhi::ComputePipelineDesc{
            .ComputeShader = Impl->HistogramBuildCs,
            .PushConstantBytes = sizeof(ExposurePushConstants),
            .DebugName = "LuminanceHistogramPipeline",
        }
    );
    Impl->ExposureAdaptPipeline = Impl->RhiDevice.CreateComputePipeline(
        rhi::ComputePipelineDesc{
            .ComputeShader = Impl->ExposureAdaptCs,
            .PushConstantBytes = sizeof(ExposurePushConstants),
            .DebugName = "ExposureAdaptPipeline",
        }
    );

    const std::vector<rhi::VertexAttribute> ShadowVertexAttrs = {
        {.Location = 0, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 0},
        {.Location = 1, .AttributeFormat = rhi::Format::RG32Float, .OffsetBytes = 40},
    };
    const std::vector<rhi::VertexAttribute> PbrVertexAttrs = {
        {.Location = 0, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 0},
        {.Location = 1, .AttributeFormat = rhi::Format::RGB32Float, .OffsetBytes = 12},
        {.Location = 2, .AttributeFormat = rhi::Format::RGBA32Float, .OffsetBytes = 24},
        {.Location = 3, .AttributeFormat = rhi::Format::RG32Float, .OffsetBytes = 40},
    };

    Impl->ShadowPipeline = Impl->RhiDevice.CreateGraphicsPipeline(
        rhi::GraphicsPipelineDesc{
            .VertexShader = Impl->ShadowVs,
            .FragmentShader = Impl->ShadowFs,
            .VertexAttributes = ShadowVertexAttrs,
            .VertexStrideBytes = sizeof(asset::PbrStaticVertex),
            .ColorAttachmentFormats = {},
            .DepthAttachmentFormat = rhi::Format::D32Float,
            .DepthTestEnable = true,
            .DepthWriteEnable = true,
            .DepthCompare = rhi::CompareOp::LessOrEqual,
            .Cull = rhi::CullMode::None,
            .DepthClampEnable = true,
            .DepthBiasEnable = true,
            .DepthBiasConstantFactor = 1.25f,
            .DepthBiasSlopeFactor = 1.75f,
            .PushConstantBytes = sizeof(ShadowPushConstants),
            .DebugName = "CsmShadowDepthPipeline",
        }
    );

    Impl->IblCubeBakePipeline = Impl->RhiDevice.CreateGraphicsPipeline(
        rhi::GraphicsPipelineDesc{
            .VertexShader = Impl->IblBakeVs,
            .FragmentShader = Impl->IblBakeFs,
            .ColorAttachmentFormats = {rhi::Format::RGBA16Float},
            .Cull = rhi::CullMode::None,
            .PushConstantBytes = sizeof(IblBakePushConstants),
            .DebugName = "IblCubeBakePipeline",
        }
    );
    Impl->IblBrdfLutPipeline = Impl->RhiDevice.CreateGraphicsPipeline(
        rhi::GraphicsPipelineDesc{
            .VertexShader = Impl->IblBakeVs,
            .FragmentShader = Impl->IblBakeFs,
            .ColorAttachmentFormats = {rhi::Format::RG16Float},
            .Cull = rhi::CullMode::None,
            .PushConstantBytes = sizeof(IblBakePushConstants),
            .DebugName = "IblBrdfLutPipeline",
        }
    );

    rhi::GraphicsPipelineDesc PbrPipeDesc{
        .VertexShader = Impl->PbrVs,
        .FragmentShader = Impl->PbrFs,
        .VertexAttributes = PbrVertexAttrs,
        .VertexStrideBytes = sizeof(asset::PbrStaticVertex),
        .ColorAttachmentFormats = {rhi::Format::RGBA16Float, rhi::Format::RG16Float},
        .DepthAttachmentFormat = rhi::Format::D32Float,
        .DepthTestEnable = true,
        .DepthWriteEnable = true,
        .DepthCompare = rhi::CompareOp::LessOrEqual,
        .Cull = rhi::CullMode::Back,
        .PushConstantBytes = sizeof(PbrPushConstants),
        .DebugName = "PbrSingleSidedPipeline",
    };
    Impl->PbrSingleSidedPipeline = Impl->RhiDevice.CreateGraphicsPipeline(PbrPipeDesc);

    PbrPipeDesc.Cull = rhi::CullMode::None;
    PbrPipeDesc.DebugName = "PbrDoubleSidedPipeline";
    Impl->PbrDoubleSidedPipeline = Impl->RhiDevice.CreateGraphicsPipeline(PbrPipeDesc);

    rhi::GraphicsPipelineDesc PbrTransDesc{
        .VertexShader = Impl->PbrVs,
        .FragmentShader = Impl->PbrTransparentFs,
        .VertexAttributes = PbrVertexAttrs,
        .VertexStrideBytes = sizeof(asset::PbrStaticVertex),
        .ColorAttachmentFormats = {rhi::Format::RGBA16Float},
        .DepthAttachmentFormat = rhi::Format::D32Float,
        .DepthTestEnable = true,
        .DepthWriteEnable = false,
        .DepthCompare = rhi::CompareOp::LessOrEqual,
        .Cull = rhi::CullMode::Back,
        .AlphaBlendEnable = true,
        .PushConstantBytes = sizeof(PbrPushConstants),
        .DebugName = "PbrTransparentSingleSidedPipeline",
    };
    Impl->PbrTransparentSingleSidedPipeline = Impl->RhiDevice.CreateGraphicsPipeline(PbrTransDesc);

    PbrTransDesc.Cull = rhi::CullMode::None;
    PbrTransDesc.DebugName = "PbrTransparentDoubleSidedPipeline";
    Impl->PbrTransparentDoubleSidedPipeline = Impl->RhiDevice.CreateGraphicsPipeline(PbrTransDesc);

    Impl->SkyboxPipeline = Impl->RhiDevice.CreateGraphicsPipeline(
        rhi::GraphicsPipelineDesc{
            .VertexShader = Impl->SkyboxVs,
            .FragmentShader = Impl->SkyboxFs,
            .ColorAttachmentFormats = {rhi::Format::RGBA16Float, rhi::Format::RG16Float},
            .DepthAttachmentFormat = rhi::Format::D32Float,
            .DepthTestEnable = true,
            .DepthWriteEnable = false,
            .DepthCompare = rhi::CompareOp::LessOrEqual,
            .Cull = rhi::CullMode::None,
            .PushConstantBytes = sizeof(SkyboxPushConstants),
            .DebugName = "HdrSkyboxPipeline",
        }
    );

    Impl->TaaPipeline = Impl->RhiDevice.CreateGraphicsPipeline(
        rhi::GraphicsPipelineDesc{
            .VertexShader = Impl->TaaVs,
            .FragmentShader = Impl->TaaFs,
            .ColorAttachmentFormats = {rhi::Format::RGBA16Float},
            .Cull = rhi::CullMode::None,
            .PushConstantBytes = sizeof(TaaPushConstants),
            .DebugName = "TaaResolvePipeline",
        }
    );

    Impl->ToneMapPipeline = Impl->RhiDevice.CreateGraphicsPipeline(
        rhi::GraphicsPipelineDesc{
            .VertexShader = Impl->ToneMapVs,
            .FragmentShader = Impl->ToneMapFs,
            .ColorAttachmentFormats = {rhi::Format::RGBA8Unorm},
            .Cull = rhi::CullMode::None,
            .PushConstantBytes = sizeof(ToneMapPushConstants),
            .DebugName = "ToneMapPipeline",
        }
    );

    Impl->FxaaPipeline = Impl->RhiDevice.CreateGraphicsPipeline(
        rhi::GraphicsPipelineDesc{
            .VertexShader = Impl->FxaaVs,
            .FragmentShader = Impl->FxaaFs,
            .ColorAttachmentFormats = {rhi::Format::RGBA8Unorm},
            .Cull = rhi::CullMode::None,
            .PushConstantBytes = sizeof(FxaaPushConstants),
            .DebugName = "FxaaPipeline",
        }
    );

    Impl->OverlayPipeline = Impl->RhiDevice.CreateGraphicsPipeline(
        rhi::GraphicsPipelineDesc{
            .VertexShader = Impl->OverlayVs,
            .FragmentShader = Impl->OverlayFs,
            .VertexAttributes =
                {
                    {.Location = 0, .AttributeFormat = rhi::Format::RG32Float, .OffsetBytes = 0},
                    {.Location = 1, .AttributeFormat = rhi::Format::RG32Float, .OffsetBytes = 8},
                    {.Location = 2, .AttributeFormat = rhi::Format::RGBA8Unorm, .OffsetBytes = 16},
                },
            .VertexStrideBytes = sizeof(OverlayVertex),
            .ColorAttachmentFormats = {rhi::Format::RGBA8Unorm},
            .DepthTestEnable = false,
            .DepthWriteEnable = false,
            .Cull = rhi::CullMode::None,
            .AlphaBlendEnable = true,
            .PushConstantBytes = sizeof(OverlayPushConstants),
            .DebugName = "Overlay2DPipeline",
        }
    );

    Impl->SelectionMaskPipeline = Impl->RhiDevice.CreateGraphicsPipeline(
        rhi::GraphicsPipelineDesc{
            .VertexShader = Impl->SelectionMaskVs,
            .FragmentShader = Impl->SelectionMaskFs,
            .VertexAttributes = ShadowVertexAttrs,
            .VertexStrideBytes = sizeof(asset::PbrStaticVertex),
            .ColorAttachmentFormats = {rhi::Format::R8Unorm},
            .DepthTestEnable = false,
            .DepthWriteEnable = false,
            .Cull = rhi::CullMode::None,
            .PushConstantBytes = sizeof(SelectionOutlinePushConstants),
            .DebugName = "SelectionMaskPipeline",
        }
    );

    Impl->SelectionOutlinePipeline = Impl->RhiDevice.CreateGraphicsPipeline(
        rhi::GraphicsPipelineDesc{
            .VertexShader = Impl->SelectionOutlineVs,
            .FragmentShader = Impl->SelectionOutlineFs,
            .ColorAttachmentFormats = {rhi::Format::RGBA8Unorm},
            .DepthTestEnable = false,
            .DepthWriteEnable = false,
            .Cull = rhi::CullMode::None,
            .AlphaBlendEnable = true,
            .PushConstantBytes = sizeof(SelectionOutlinePushConstants),
            .DebugName = "SelectionOutlinePipeline",
        }
    );

    if (!Impl->TrianglePipeline.IsValid() || !Impl->CubePipeline.IsValid() || !Impl->DebugLineDepthPipeline.IsValid() ||
        !Impl->DebugLineOverlayPipeline.IsValid() || !Impl->CullPipeline.IsValid() || !Impl->ShadowPipeline.IsValid() ||
        !Impl->IblCubeBakePipeline.IsValid() || !Impl->IblBrdfLutPipeline.IsValid() ||
        !Impl->PbrSingleSidedPipeline.IsValid() || !Impl->PbrDoubleSidedPipeline.IsValid() ||
        !Impl->PbrTransparentSingleSidedPipeline.IsValid() || !Impl->PbrTransparentDoubleSidedPipeline.IsValid() ||
        !Impl->SkyboxPipeline.IsValid() || !Impl->HistogramBuildPipeline.IsValid() ||
        !Impl->ExposureAdaptPipeline.IsValid() || !Impl->TaaPipeline.IsValid() || !Impl->ToneMapPipeline.IsValid() ||
        !Impl->FxaaPipeline.IsValid() || !Impl->OverlayPipeline.IsValid() || !Impl->SelectionMaskPipeline.IsValid() ||
        !Impl->SelectionOutlinePipeline.IsValid()) {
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
        "Initialized M3 Renderer ({}x{}, swapchain={}, scene={})",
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
    const u32 ViewW = Impl->InspectorCompositionMode ? Impl->ViewportWidth : Impl->TargetWidth;
    const u32 ViewH = Impl->InspectorCompositionMode ? Impl->ViewportHeight : Impl->TargetHeight;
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

void Renderer::SetInspectorCompositionMode(bool Enabled) noexcept {
    Impl->InspectorCompositionMode = Enabled;
}

bool Renderer::IsInspectorCompositionMode() const noexcept {
    return Impl ? Impl->InspectorCompositionMode : false;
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
    if (Impl->InspectorCompositionMode) {
        return Impl->RequestedViewportWidth > 0 ? Impl->RequestedViewportWidth : Impl->ViewportWidth;
    }
    return Impl->TargetWidth;
}

u32 Renderer::GetViewportHeight() const noexcept {
    if (!Impl) {
        return 0u;
    }
    if (Impl->InspectorCompositionMode) {
        return Impl->RequestedViewportHeight > 0 ? Impl->RequestedViewportHeight : Impl->ViewportHeight;
    }
    return Impl->TargetHeight;
}

u32 Renderer::GetViewportBindlessTextureIndex() const noexcept {
    if (!Impl) {
        return rhi::Device::InvalidBindlessIndex;
    }
    return Impl->InspectorCompositionMode ? Impl->ViewportColorBindless : Impl->SceneColorBindless;
}

void Renderer::SetSelectedEntityId(u64 EntityId) noexcept {
    if (Impl) {
        Impl->SelectedEntityId = EntityId;
    }
}

u64 Renderer::GetSelectedEntityId() const noexcept {
    return Impl ? Impl->SelectedEntityId : 0ULL;
}

bool Renderer::RenderFrame(bool CaptureFrame) {
    PLANA_PROFILE_SCOPE("Renderer::RenderFrame");
    if (!IsInitialized()) {
        return false;
    }

    const bool DoCapture = CaptureFrame || Impl->Config.EnableReadback;
    const DemoSceneKind Mode = Impl->Config.DemoScene;
    const bool UsePbr = (Mode != DemoSceneKind::Triangle) && Impl->ActiveScene.UsePbrPipeline;

    // 1. Handle swapchain or inspector docked viewport resizing BEFORE BeginFrame.
    if (Impl->RhiDevice.HasSwapchain()) {
        const u32 SwapW = Impl->RhiDevice.GetSwapchainWidth();
        const u32 SwapH = Impl->RhiDevice.GetSwapchainHeight();
        if (SwapW > 0 && SwapH > 0 && (SwapW != Impl->TargetWidth || SwapH != Impl->TargetHeight)) {
            Impl->RecreateRenderTargets(SwapW, SwapH);
        }
    }

    if (Impl->InspectorCompositionMode) {
        const u32 DesiredW = (Impl->RequestedViewportWidth > 0) ? Impl->RequestedViewportWidth : Impl->TargetWidth;
        const u32 DesiredH = (Impl->RequestedViewportHeight > 0) ? Impl->RequestedViewportHeight : Impl->TargetHeight;
        if (DesiredW != Impl->ViewportWidth || DesiredH != Impl->ViewportHeight) {
            Impl->RecreateViewportTargets(DesiredW, DesiredH);
        }
    } else if (Impl->ViewportWidth != Impl->TargetWidth || Impl->ViewportHeight != Impl->TargetHeight) {
        Impl->RecreateViewportTargets(Impl->TargetWidth, Impl->TargetHeight);
    }

    // 2. Prepare Debug Line CPU staging data and ensure capacity BEFORE BeginFrame
    u32 DepthLineVertexCount = 0;
    u32 OverlayLineVertexCount = 0;
    std::vector<DebugLineGpuVertex> DepthVerts;
    std::vector<DebugLineGpuVertex> OverlayVerts;
    const bool HasDebugLines = (Mode != DemoSceneKind::Triangle) && !Impl->ActiveScene.DebugLines.empty();

    if (HasDebugLines) {
        const usize TotalVerts = Impl->ActiveScene.DebugLines.size() * 2ULL;
        if (!Impl->EnsureDebugLineBufferCapacity(TotalVerts)) {
            return false;
        }

        DepthVerts.reserve(TotalVerts);
        for (const DebugLineSegment& Seg : Impl->ActiveScene.DebugLines) {
            auto& Dest = Seg.DepthTest ? DepthVerts : OverlayVerts;
            Dest.push_back(DebugLineGpuVertex{.Position = Seg.CameraRelativeStart, .Color = Seg.Color});
            Dest.push_back(DebugLineGpuVertex{.Position = Seg.CameraRelativeEnd, .Color = Seg.Color});
        }

        DepthLineVertexCount = static_cast<u32>(DepthVerts.size());
        OverlayLineVertexCount = static_cast<u32>(OverlayVerts.size());
    }

    // 3. Ensure 2D Overlay dynamic buffer capacity BEFORE BeginFrame
    const bool HasOverlay = !Impl->PendingOverlay.IsEmpty();
    if (HasOverlay) {
        if (!Impl->EnsureOverlayBufferCapacity(
                Impl->PendingOverlay.Vertices.size(),
                Impl->PendingOverlay.Indices.size()
            )) {
            return false;
        }
    }

    // 4. Prepare M3 PBR Assets, IBL, and CPU Instance list BEFORE BeginFrame (uses ImmediateSubmit)
    const core::Vec3 SafeSun = (glm::dot(Impl->ActiveScene.SunDirection, Impl->ActiveScene.SunDirection) > 1e-8f)
        ? glm::normalize(Impl->ActiveScene.SunDirection)
        : core::Vec3{0.0f, 1.0f, 0.0f};

    u32 PbrInstanceCount = 0;
    u32 TotalPbrTriangles = 0;
    bool HasDoubleSidedInstances = false;
    std::vector<GpuInstanceData> CpuInstances;
    std::vector<GpuActiveMorphChannel> CpuActiveMorphs;
    std::vector<TransparentDrawItem> TransparentDraws;
    std::vector<SelectedOutlineDrawItem> SelectedDraws;

    if (UsePbr) {
        PLANA_PROFILE_SCOPE("Renderer::PreparePbrFrame");
        Impl->AssetCache.BeginFrameUploads();
        if (Impl->Assets != nullptr) {
            (void)Impl->AssetCache.EvictUnreferenced(*Impl->Assets);
        }

        if (!Impl->EnsureShadowMapArray(Impl->ActiveScene.Environment.ShadowMapResolution)) {
            return false;
        }
        Impl->BakeIblEnvironmentIfNeeded(SafeSun, Impl->ActiveScene.Environment);

        const core::WorldPos64 PrevCamOrigin =
            Impl->HasPrevCamera ? Impl->PrevCameraOrigin : Impl->ActiveScene.Camera.WorldOrigin;
        CameraData PrepCam = Impl->ActiveScene.Camera;
        const u32 PrepW = Impl->InspectorCompositionMode ? Impl->ViewportWidth : Impl->TargetWidth;
        const u32 PrepH = Impl->InspectorCompositionMode ? Impl->ViewportHeight : Impl->TargetHeight;
        if (PrepH > 0) {
            PrepCam.AspectRatio = static_cast<f32>(PrepW) / static_cast<f32>(PrepH);
        }
        const std::array<core::Vec4, 6> PrepFrustumPlanes =
            ExtractFrustumPlanesZo(PrepCam.ComputeCameraRelativeViewProj());

        CpuInstances.reserve(Impl->ActiveScene.Objects.size() * 2u + 1u);
        std::vector<GpuSubmeshDrawSlice> SubmeshSlices;

        for (usize ObjIdx = 0; ObjIdx < Impl->ActiveScene.Objects.size(); ++ObjIdx) {
            const RenderObject& Obj = Impl->ActiveScene.Objects[ObjIdx];
            SubmeshSlices.clear();
            if (!Obj.CookedMeshPath.empty() && Impl->Assets != nullptr) {
                const bool Ready = Impl->AssetCache.ResolveCookedMesh(
                    *Impl->Assets,
                    Obj.CookedMeshPath,
                    Obj.MaterialOverridePath,
                    Obj.WaitForAssetLoad,
                    SubmeshSlices
                );
                if (!Ready) {
                    continue;
                }
            } else {
                GpuSubmeshDrawSlice ProcSlice =
                    Impl->AssetCache.GetProceduralSlice(Obj.MeshKind, Obj.UseBindlessChecker);
                if (!Obj.MaterialOverridePath.empty() && Impl->Assets != nullptr) {
                    ProcSlice.MaterialIndex =
                        Impl->AssetCache.ResolveMaterial(*Impl->Assets, Obj.MaterialOverridePath, Obj.WaitForAssetLoad);
                    ProcSlice.DoubleSided = Impl->AssetCache.IsMaterialDoubleSided(ProcSlice.MaterialIndex);
                    ProcSlice.AlphaBlend = Impl->AssetCache.IsMaterialAlphaBlend(ProcSlice.MaterialIndex);
                }
                SubmeshSlices.push_back(ProcSlice);
            }

            const core::Mat4 CamRelModel = Obj.BuildCameraRelativeModelMatrix(Impl->ActiveScene.Camera.WorldOrigin);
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
                const auto DefaultWeights = Impl->AssetCache.FindMeshDefaultMorphWeights(Obj.CookedMeshPath);
                const bool HasSceneMorphs = Obj.MorphChannelCount > 0u &&
                    (static_cast<usize>(Obj.MorphChannelOffset) + Obj.MorphChannelCount <=
                     Impl->ActiveScene.MorphChannels.size());
                if (DefaultWeights.empty() && !HasSceneMorphs) {
                    return;
                }

                const auto MorphNames = Impl->AssetCache.FindMeshMorphTargetNames(Obj.CookedMeshPath);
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
                        const RenderMorphWeight& Src =
                            Impl->ActiveScene.MorphChannels[Obj.MorphChannelOffset + ChOffset];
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
                    WorldRadius = std::max(
                        RestWorldRadius * 1.25f,
                        glm::length(RestWorldCenter - ObjectRootCamRel) + 0.55f * MaxScale
                    );
                }

                // Select mesh LOD [0..LodCount-1] from camera distance and LodBias (using character
                // root distance on skinned/modular parts so all outfit slots transition in
                // lockstep).
                u32 ChosenLod = 0u;
                if (Obj.ForcedLodLevel >= 0) {
                    ChosenLod = std::min(static_cast<u32>(Obj.ForcedLodLevel), std::max(1u, Slice.LodCount) - 1u);
                } else if (Slice.LodCount > 1u) {
                    const core::Vec3 LodAnchor = Obj.HasSkinning ? ObjectRootCamRel : WorldCenter;
                    const f32 EffectiveDist = glm::length(LodAnchor) / std::max(0.1f, Obj.LodBias);
                    if (EffectiveDist >= 48.0f) {
                        ChosenLod = 3u;
                    } else if (EffectiveDist >= 26.0f) {
                        ChosenLod = 2u;
                    } else if (EffectiveDist >= 13.0f) {
                        ChosenLod = 1u;
                    }
                    ChosenLod = std::min(ChosenLod, Slice.LodCount - 1u);
                }
                const u32 LodFirstIndex = Slice.Lods[ChosenLod].FirstIndex;
                const u32 LodIndexCount = Slice.Lods[ChosenLod].IndexCount;
                if (LodIndexCount == 0u) {
                    continue;
                }

                u32 InstFlags = (Obj.CastShadows && !Slice.AlphaBlend) ? 1u : 0u;
                InstFlags |= (Slice.VertexFlags & 7u) << 1u;
                if (Obj.ShadingOverride != RenderShadingOverride::FromMaterial) {
                    const u32 OverrideModel = static_cast<u32>(Obj.ShadingOverride) - 1u;
                    InstFlags |= 16u | ((OverrideModel & 3u) << 5u);
                }
                if (Slice.DoubleSided) {
                    InstFlags |= 128u;
                    if (!Slice.AlphaBlend) {
                        HasDoubleSidedInstances = true;
                    }
                }
                if (Slice.AlphaBlend) {
                    InstFlags |= 1024u;
                }

                const bool HasValidCurrPalette = Obj.HasSkinning && Obj.BoneCount > 0u &&
                    (static_cast<usize>(Obj.BonePaletteOffset) + Obj.BoneCount <=
                     Impl->ActiveScene.BoneMatrices.size());
                const bool UseMeshSkinning =
                    HasValidCurrPalette && (Slice.VertexFlags & asset::MeshVertexFlags::HasSkinning) != 0u;
                if (UseMeshSkinning) {
                    InstFlags |= 256u;
                }
                const auto PrevPaletteBase = static_cast<u32>(Impl->ActiveScene.BoneMatrices.size());
                const bool HasValidPrevPalette = UseMeshSkinning &&
                    (static_cast<usize>(Obj.PrevBonePaletteOffset) + Obj.BoneCount <=
                     Impl->ActiveScene.PrevBoneMatrices.size());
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
                        InstFlags |= 512u;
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
                CpuInstances.push_back(Inst);
                TotalPbrTriangles += LodIndexCount / 3u;

                if (Slice.AlphaBlend) {
                    if (!Impl->ActiveScene.PostProcess.GpuCullingEnabled ||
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

                if (Impl->SelectedEntityId != 0ULL && Obj.EntityId == Impl->SelectedEntityId) {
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

        std::ranges::sort(TransparentDraws, [](const TransparentDrawItem& Lhs, const TransparentDrawItem& Rhs) {
            const f32 DepthL = std::isfinite(Lhs.CameraDepthSq) ? Lhs.CameraDepthSq : 0.0f;
            const f32 DepthR = std::isfinite(Rhs.CameraDepthSq) ? Rhs.CameraDepthSq : 0.0f;
            if (DepthL != DepthR) {
                return DepthL > DepthR;
            }
            return Lhs.TieKey < Rhs.TieKey;
        });

        Impl->AssetCache.SyncMaterialBuffer();
        PbrInstanceCount = static_cast<u32>(CpuInstances.size());
        const usize TotalBoneMatrices =
            Impl->ActiveScene.BoneMatrices.size() + Impl->ActiveScene.PrevBoneMatrices.size();
        if (!Impl->EnsureInstanceAndIndirectCapacity(PbrInstanceCount) ||
            !Impl->EnsureBonePaletteCapacity(TotalBoneMatrices) ||
            !Impl->EnsureActiveMorphCapacity(CpuActiveMorphs.size())) {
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

    const u32 RingSlot = Impl->RhiDevice.GetCurrentFrameSlot() % ImplState::FrameRingSlots;
    const u32 ViewW = Impl->InspectorCompositionMode ? Impl->ViewportWidth : Impl->TargetWidth;
    const u32 ViewH = Impl->InspectorCompositionMode ? Impl->ViewportHeight : Impl->TargetHeight;

    CameraData Cam = Impl->ActiveScene.Camera;
    if (ViewH > 0) {
        Cam.AspectRatio = static_cast<f32>(ViewW) / static_cast<f32>(ViewH);
    }

    // 6. Upload per-frame CPU->GPU ring buffers AFTER InFlightFence wait for RingSlot
    rhi::BufferHandle ActiveLineBuffer{};
    if (HasDebugLines) {
        ActiveLineBuffer = Impl->DebugLineBuffers[RingSlot];
        if (void* Mapped = Impl->RhiDevice.MapBuffer(ActiveLineBuffer); Mapped != nullptr) {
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
            Impl->RhiDevice.UnmapBuffer(ActiveLineBuffer);
        }
    }

    rhi::BufferHandle ActiveOverlayVb{};
    rhi::BufferHandle ActiveOverlayIb{};
    if (HasOverlay) {
        ActiveOverlayVb = Impl->OverlayVertexBuffers[RingSlot];
        ActiveOverlayIb = Impl->OverlayIndexBuffers[RingSlot];
        if (void* MappedVb = Impl->RhiDevice.MapBuffer(ActiveOverlayVb); MappedVb != nullptr) {
            std::memcpy(
                MappedVb,
                Impl->PendingOverlay.Vertices.data(),
                Impl->PendingOverlay.Vertices.size() * sizeof(OverlayVertex)
            );
            Impl->RhiDevice.UnmapBuffer(ActiveOverlayVb);
        }
        if (void* MappedIb = Impl->RhiDevice.MapBuffer(ActiveOverlayIb); MappedIb != nullptr) {
            std::memcpy(
                MappedIb,
                Impl->PendingOverlay.Indices.data(),
                Impl->PendingOverlay.Indices.size() * sizeof(u32)
            );
            Impl->RhiDevice.UnmapBuffer(ActiveOverlayIb);
        }
    }

    u32 ActiveCascadeCount = 0;
    std::array<core::Mat4, 4> CascadeMatrices{};
    const core::Mat4 UnjitteredViewProj = Cam.ComputeCameraRelativeViewProj();

    if (UsePbr) {
        if (!CpuInstances.empty()) {
            if (void* MappedInst = Impl->RhiDevice.MapBuffer(Impl->InstanceBuffers[RingSlot]); MappedInst != nullptr) {
                std::memcpy(MappedInst, CpuInstances.data(), CpuInstances.size() * sizeof(GpuInstanceData));
                Impl->RhiDevice.UnmapBuffer(Impl->InstanceBuffers[RingSlot]);
            }
        }
        const usize CurrBoneCount = Impl->ActiveScene.BoneMatrices.size();
        const usize PrevBoneCount = Impl->ActiveScene.PrevBoneMatrices.size();
        if (CurrBoneCount + PrevBoneCount > 0u) {
            if (void* MappedBones = Impl->RhiDevice.MapBuffer(Impl->BonePaletteBuffers[RingSlot]);
                MappedBones != nullptr) {
                auto* DstMats = static_cast<core::Mat4*>(MappedBones);
                if (CurrBoneCount > 0u) {
                    std::memcpy(DstMats, Impl->ActiveScene.BoneMatrices.data(), CurrBoneCount * sizeof(core::Mat4));
                }
                if (PrevBoneCount > 0u) {
                    std::memcpy(
                        DstMats + CurrBoneCount,
                        Impl->ActiveScene.PrevBoneMatrices.data(),
                        PrevBoneCount * sizeof(core::Mat4)
                    );
                }
                Impl->RhiDevice.UnmapBuffer(Impl->BonePaletteBuffers[RingSlot]);
            }
        }
        if (!CpuActiveMorphs.empty()) {
            if (void* MappedMorphs = Impl->RhiDevice.MapBuffer(Impl->ActiveMorphBuffers[RingSlot]);
                MappedMorphs != nullptr) {
                std::memcpy(
                    MappedMorphs,
                    CpuActiveMorphs.data(),
                    CpuActiveMorphs.size() * sizeof(GpuActiveMorphChannel)
                );
                Impl->RhiDevice.UnmapBuffer(Impl->ActiveMorphBuffers[RingSlot]);
            }
        }

        core::Vec4 CascadeSplits{};
        ComputeCascadedShadowMatrices(
            Cam,
            SafeSun,
            Impl->ActiveScene.Environment,
            Impl->ShadowMapResolution,
            ActiveCascadeCount,
            CascadeSplits,
            CascadeMatrices
        );
        Impl->LastCascadeSplits = {CascadeSplits.x, CascadeSplits.y, CascadeSplits.z, CascadeSplits.w};

        core::Mat4 JitteredProj = Cam.ComputeProjection();
        if (Impl->ActiveScene.PostProcess.AntiAliasing == AntiAliasingMode::Taa) {
            const u32 SampleIdx = static_cast<u32>((Impl->RenderedFrames % 8ULL) + 1ULL);
            const f32 JitterX = (HaltonSequence(SampleIdx, 2u) - 0.5f) * 2.0f / static_cast<f32>(std::max(1u, ViewW));
            const f32 JitterY = (HaltonSequence(SampleIdx, 3u) - 0.5f) * 2.0f / static_cast<f32>(std::max(1u, ViewH));
            JitteredProj[2][0] += JitterX;
            JitteredProj[2][1] += JitterY;
        }
        const core::Mat4 JitteredViewProj = JitteredProj * Cam.ComputeCameraRelativeView();

        // PrevCameraRelativeModel in GpuInstanceData already subtracts PrevCameraOrigin, and
        // CameraData::ComputeCameraRelativeView() is pure rotation around (0,0,0), so
        // PrevUnjitteredViewProj requires no extra camera-origin translation!
        const core::Mat4 PrevAdjustedViewProj = Impl->HasPrevCamera ? Impl->PrevUnjitteredViewProj : UnjitteredViewProj;

        GpuSceneGlobals Globals{};
        Globals.CameraRelativeViewProj = JitteredViewProj;
        Globals.UnjitteredViewProj = UnjitteredViewProj;
        Globals.PrevUnjitteredViewProj = PrevAdjustedViewProj;
        Globals.InvViewProj = glm::inverse(UnjitteredViewProj);
        Globals.CascadeViewProj = CascadeMatrices;
        Globals.CascadeSplitsViewZ = CascadeSplits;
        Globals.SunDirectionAndIntensity = core::Vec4{SafeSun, Impl->ActiveScene.Environment.SunIntensity};
        Globals.SunColorAndIblIntensity = core::Vec4{
            Impl->ActiveScene.Environment.SunColor,
            Impl->ActiveScene.Environment.IblIntensity,
        };
        Globals.SkyHorizonColor = core::Vec4{Impl->ActiveScene.Environment.SkyHorizonColor, 1.0f};
        Globals.SkyZenithColor = core::Vec4{Impl->ActiveScene.Environment.SkyZenithColor, 1.0f};
        Globals.GroundAlbedoColor = core::Vec4{Impl->ActiveScene.Environment.GroundColor, 1.0f};
        Globals.IrradianceCubeBindless = Impl->IrradianceCubeBindless;
        Globals.PrefilteredCubeBindless = Impl->PrefilteredCubeBindless;
        Globals.SkyCubeBindless = Impl->SkyCubeBindless;
        Globals.BrdfLutBindless = Impl->BrdfLutBindless;
        Globals.ShadowArrayBindless = Impl->ShadowArrayBindless;
        Globals.CascadeCount = ActiveCascadeCount;
        Globals.ExtraVertexBufferBindless = Impl->AssetCache.GetExtraVertexBindlessIndex();
        Globals.MaterialBufferBindless = Impl->AssetCache.GetMaterialBindlessIndex();
        Globals.ShadowNormalBias = Impl->ActiveScene.Environment.ShadowNormalBias;
        Globals.ShadowPcfRadius = 1.25f / static_cast<f32>(std::max(1u, Impl->ShadowMapResolution));
        Globals.DebugViewMode = Impl->ActiveScene.PostProcess.DebugViewMode;
        Globals.SkinVertexBufferBindless = Impl->AssetCache.GetSkinVertexBindlessIndex();
        Globals.BonePaletteBufferBindless = Impl->BonePaletteBindless[RingSlot];
        Globals.MorphDeltaBufferBindless = Impl->AssetCache.GetMorphDeltaBindlessIndex();
        Globals.ActiveMorphBufferBindless = Impl->ActiveMorphBindless[RingSlot];

        if (void* MappedGlobals = Impl->RhiDevice.MapBuffer(Impl->GlobalsBuffers[RingSlot]); MappedGlobals != nullptr) {
            std::memcpy(MappedGlobals, &Globals, sizeof(GpuSceneGlobals));
            Impl->RhiDevice.UnmapBuffer(Impl->GlobalsBuffers[RingSlot]);
        }
    }

    Impl->LastStats = RenderFrameStats{};
    Impl->Graph.Reset();

    const RgTextureHandle RgSceneColor =
        Impl->Graph.ImportTexture("SceneColor", Impl->SceneColor, Impl->SceneColorState);
    const RgTextureHandle RgSceneDepth =
        Impl->Graph.ImportTexture("SceneDepth", Impl->SceneDepth, Impl->SceneDepthState);
    const RgBufferHandle RgReadback =
        Impl->Graph.ImportBuffer("ReadbackStaging", Impl->ReadbackBuffer, rhi::ResourceState::Undefined);

    const RgTextureHandle RgViewportColor = Impl->InspectorCompositionMode
        ? Impl->Graph.ImportTexture("ViewportColor", Impl->ViewportColor, Impl->ViewportColorState)
        : RgSceneColor;
    const RgTextureHandle RgViewportDepth = Impl->InspectorCompositionMode
        ? Impl->Graph.ImportTexture("ViewportDepth", Impl->ViewportDepth, Impl->ViewportDepthState)
        : RgSceneDepth;
    const bool HasSelectionOutline = !SelectedDraws.empty();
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
    RgTextureHandle RgLdrTemp{};
    RgTextureHandle RgSelectionMask{};

    if (!UsePbr) {
        // =========================================================================================
        // Legacy M1/M2 Pipeline Path (Bit-exact compatibility with Triangle & LitCube golden
        // images)
        // =========================================================================================
        const RgTextureHandle RgChecker =
            Impl->Graph.ImportTexture("BindlessChecker", Impl->CheckerTexture, rhi::ResourceState::ShaderRead);
        const RgBufferHandle RgPalette =
            Impl->Graph.ImportBuffer("BindlessPalette", Impl->PaletteStorageBuffer, rhi::ResourceState::ShaderRead);

        Impl->Graph.AddPass(
            "OpaqueGeometryPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteColor(RgViewportColor, true, core::Vec4{0.05f, 0.07f, 0.11f, 1.0f});
                Builder.WriteDepth(RgViewportDepth, true, 1.0f);
                if (Mode != DemoSceneKind::Triangle) {
                    Builder.ReadTexture(RgChecker, rhi::ResourceState::ShaderRead);
                    Builder.ReadBuffer(RgPalette, rhi::ResourceState::ShaderRead);
                }
                if (!HasSelectionOutline && !HasDebugLines && !HasOverlay && !Impl->InspectorCompositionMode &&
                    !DoCapture && !Impl->RhiDevice.HasSwapchain()) {
                    Builder.MarkSideEffect();
                }
            },
            [this, Mode, ViewW, ViewH, Cam, SafeSun](rhi::CommandList& PassCmd) {
                PassCmd.SetViewportAndScissor(ViewW, ViewH, true);

                if (Mode == DemoSceneKind::Triangle) {
                    PassCmd.BindGraphicsPipeline(Impl->TrianglePipeline);
                    PassCmd.BindVertexBuffer(Impl->TriangleVertexBuffer);
                    PassCmd.Draw(3, 1, 0, 0);
                    ++Impl->LastStats.DrawCalls;
                    Impl->LastStats.TrianglesSubmitted += 1;
                    return;
                }

                if (Impl->ActiveScene.Objects.empty()) {
                    return;
                }

                PassCmd.BindGraphicsPipeline(Impl->CubePipeline);
                PassCmd.BindVertexBuffer(Impl->MeshVertexBuffer);
                PassCmd.BindIndexBufferU32(Impl->MeshIndexBuffer);

                const core::Mat4 ViewProj = Cam.ComputeCameraRelativeViewProj();
                for (const RenderObject& Obj : Impl->ActiveScene.Objects) {
                    const MeshSlice& Slice = Impl->GeometryAtlas.GetSlice(Obj.MeshKind);
                    const core::Mat4 CameraRelModel = Obj.BuildCameraRelativeModelMatrix(Cam.WorldOrigin);
                    const core::Mat3 NormalMat = Obj.BuildNormalMatrix();

                    GpuDrawPushConstants Push{};
                    Push.CameraRelativeMvp = ViewProj * CameraRelModel;
                    Push.NormalCol0AndLightX = core::Vec4{NormalMat[0].x, NormalMat[0].y, NormalMat[0].z, SafeSun.x};
                    Push.NormalCol1AndLightY = core::Vec4{NormalMat[1].x, NormalMat[1].y, NormalMat[1].z, SafeSun.y};
                    Push.NormalCol2AndLightZ = core::Vec4{NormalMat[2].x, NormalMat[2].y, NormalMat[2].z, SafeSun.z};
                    Push.BindlessTextureIndex = Impl->CheckerBindlessIndex;
                    Push.BindlessBufferIndex = Impl->PaletteBindlessIndex;
                    Push.TintRgba8 = PackColorRgba8(Obj.TintColor);
                    Push.Flags = PackDrawFlags(Obj.UseBindlessChecker, Obj.UvScale);

                    PassCmd.PushConstants(Impl->CubePipeline, &Push, sizeof(Push), 0);
                    PassCmd.DrawIndexed(Slice.IndexCount, 1, Slice.FirstIndex, Slice.VertexOffset, 0);
                    ++Impl->LastStats.DrawCalls;
                    ++Impl->LastStats.InstancesSubmitted;
                    Impl->LastStats.TrianglesSubmitted += Slice.IndexCount / 3u;
                }
            }
        );
    } else {
        // =========================================================================================
        // M3 GPU-Driven HDR Bindless PBR + CSM + Split-Sum IBL + Post-Processing RenderGraph v2
        // =========================================================================================
        RgHdrColor = Impl->Graph.ImportTexture("HdrSceneColor", Impl->HdrSceneColor, Impl->HdrColorState);
        RgVelocity = Impl->Graph.ImportTexture("VelocityBuffer", Impl->VelocityTexture, Impl->VelocityState);
        RgShadowArray = Impl->Graph.ImportTexture(
            "CsmShadowArray",
            Impl->ShadowArrayTex,
            Impl->ShadowArrayState,
            1u,
            ImplState::MaxShadowCascades
        );
        RgGlobals =
            Impl->Graph.ImportBuffer("PbrGlobals", Impl->GlobalsBuffers[RingSlot], rhi::ResourceState::ShaderRead);
        RgInstances =
            Impl->Graph.ImportBuffer("PbrInstances", Impl->InstanceBuffers[RingSlot], rhi::ResourceState::ShaderRead);
        const RgBufferHandle RgIndirect =
            Impl->Graph.ImportBuffer("PbrIndirectCmds", Impl->IndirectBuffers[RingSlot], rhi::ResourceState::Undefined);
        const RgBufferHandle RgCounts =
            Impl->Graph.ImportBuffer("PbrDrawCounts", Impl->DrawCountBuffers[RingSlot], rhi::ResourceState::Undefined);
        RgMaterials = Impl->Graph.ImportBuffer(
            "GlobalMaterialTable",
            Impl->AssetCache.GetMaterialBuffer(),
            rhi::ResourceState::ShaderRead
        );
        const RgBufferHandle RgExtraVtx = Impl->Graph.ImportBuffer(
            "GlobalExtraVertexArena",
            Impl->AssetCache.GetExtraVertexBuffer(),
            rhi::ResourceState::ShaderRead
        );
        RgSkinVtx = Impl->Graph.ImportBuffer(
            "GlobalSkinVertexArena",
            Impl->AssetCache.GetSkinVertexBuffer(),
            rhi::ResourceState::ShaderRead
        );
        RgBones = Impl->Graph.ImportBuffer(
            "PbrBonePalettes",
            Impl->BonePaletteBuffers[RingSlot],
            rhi::ResourceState::ShaderRead
        );
        RgMorphDeltas = Impl->Graph.ImportBuffer(
            "GlobalMorphDeltaArena",
            Impl->AssetCache.GetMorphDeltaBuffer(),
            rhi::ResourceState::ShaderRead
        );
        RgActiveMorphs = Impl->Graph.ImportBuffer(
            "PbrActiveMorphs",
            Impl->ActiveMorphBuffers[RingSlot],
            rhi::ResourceState::ShaderRead
        );
        const RgBufferHandle RgHistogram = Impl->Graph.ImportBuffer(
            "LuminanceHistogram",
            Impl->LuminanceHistogramBuffer,
            rhi::ResourceState::StorageReadWrite
        );
        const RgBufferHandle RgExposure =
            Impl->Graph.ImportBuffer("ExposureState", Impl->ExposureStateBuffer, rhi::ResourceState::ShaderRead);

        Impl->LastStats.InstancesSubmitted = PbrInstanceCount;
        Impl->LastStats.TrianglesSubmitted = TotalPbrTriangles;
        Impl->LastStats.ShadowCascadesRendered = ActiveCascadeCount;
        Impl->LastStats.UploadedAssetBytes = Impl->AssetCache.GetLastFrameUploadedBytes();

        // Pass 1: Clear GPU indirect draw count buffer (and indirect commands if fallback path)
        const bool NeedsZeroIndirect = !Impl->RhiDevice.GetProperties().SupportsDrawIndirectCount;
        Impl->Graph.AddPass(
            "ResetIndirectCountsPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteBuffer(RgCounts, rhi::ResourceState::TransferDst);
                if (NeedsZeroIndirect) {
                    Builder.WriteBuffer(RgIndirect, rhi::ResourceState::TransferDst);
                }
            },
            [this, RingSlot, NeedsZeroIndirect, PbrInstanceCount](rhi::CommandList& PassCmd) {
                PassCmd.FillBufferU32(Impl->DrawCountBuffers[RingSlot], 0, 8 * sizeof(u32), 0u);
                if (NeedsZeroIndirect && PbrInstanceCount > 0u) {
                    const u64 IndBytes = static_cast<u64>(PbrInstanceCount) * ImplState::MaxIndirectViews *
                        sizeof(rhi::DrawIndexedIndirectCommand);
                    PassCmd.FillBufferU32(Impl->IndirectBuffers[RingSlot], 0, IndBytes, 0u);
                }
            }
        );

        // Pass 2: GPU Frustum Culling Compute Pass (CSM Cascades + Main Camera Views)
        const u32 IndirectSliceCapacity = std::max(1u, PbrInstanceCount);
        const bool GpuCullOn = Impl->ActiveScene.PostProcess.GpuCullingEnabled;

        Impl->Graph.AddPass(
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
             HasDoubleSidedInstances](rhi::CommandList& PassCmd) {
                if (PbrInstanceCount == 0u) {
                    return;
                }
                PassCmd.BindComputePipeline(Impl->CullPipeline);
                const u32 GroupCountX = (PbrInstanceCount + 63u) / 64u;

                for (u32 CascadeIdx = 0; CascadeIdx < ActiveCascadeCount; ++CascadeIdx) {
                    CullPushConstants Push{};
                    Push.FrustumPlanes = ExtractFrustumPlanesZo(CascadeMatrices[CascadeIdx]);
                    // Disable ortho near plane because ShadowPipeline uses DepthClampEnable=true
                    // to clamp tall/distant sunward shadow casters to z=0.0.
                    Push.FrustumPlanes[4] = core::Vec4{0.0f, 0.0f, 0.0f, 1.0f};
                    Push.InstanceCount = PbrInstanceCount;
                    Push.InstanceBufferBindless = Impl->InstanceBindless[RingSlot];
                    Push.IndirectBufferBindless = Impl->IndirectBindless[RingSlot];
                    Push.CountBufferBindless = Impl->DrawCountBindless[RingSlot];
                    Push.CountElementIndex = CascadeIdx;
                    Push.IndirectBaseOffset = CascadeIdx * IndirectSliceCapacity;
                    Push.FilterFlags = 1u;  // RequireShadowCaster
                    Push.CullingEnabled = GpuCullOn ? 1u : 0u;
                    PassCmd.PushComputeConstants(Impl->CullPipeline, &Push, sizeof(Push), 0);
                    PassCmd.Dispatch(GroupCountX, 1, 1);
                }

                // Main View Slot 4: Single-Sided (or all if no double-sided instances exist)
                CullPushConstants MainPush{};
                MainPush.FrustumPlanes = ExtractFrustumPlanesZo(UnjitteredViewProj);
                MainPush.InstanceCount = PbrInstanceCount;
                MainPush.InstanceBufferBindless = Impl->InstanceBindless[RingSlot];
                MainPush.IndirectBufferBindless = Impl->IndirectBindless[RingSlot];
                MainPush.CountBufferBindless = Impl->DrawCountBindless[RingSlot];
                MainPush.CountElementIndex = 4u;
                MainPush.IndirectBaseOffset = 4u * IndirectSliceCapacity;
                MainPush.FilterFlags = HasDoubleSidedInstances ? 2u : 0u;
                MainPush.CullingEnabled = GpuCullOn ? 1u : 0u;
                PassCmd.PushComputeConstants(Impl->CullPipeline, &MainPush, sizeof(MainPush), 0);
                PassCmd.Dispatch(GroupCountX, 1, 1);

                // Main View Slot 5: Double-Sided instances
                if (HasDoubleSidedInstances) {
                    MainPush.CountElementIndex = 5u;
                    MainPush.IndirectBaseOffset = 5u * IndirectSliceCapacity;
                    MainPush.FilterFlags = 4u;
                    PassCmd.PushComputeConstants(Impl->CullPipeline, &MainPush, sizeof(MainPush), 0);
                    PassCmd.Dispatch(GroupCountX, 1, 1);
                }
            }
        );

        // Pass 3..6: Directional Cascaded Shadow Map Depth Passes
        const u32 ShadowRes = Impl->ShadowMapResolution;
        for (u32 CascadeIdx = 0; CascadeIdx < ActiveCascadeCount; ++CascadeIdx) {
            const core::Mat4 CascadeMat = CascadeMatrices[CascadeIdx];
            Impl->Graph.AddPass(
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
                [this, RingSlot, CascadeIdx, CascadeMat, ShadowRes, PbrInstanceCount, IndirectSliceCapacity](
                    rhi::CommandList& PassCmd
                ) {
                    if (PbrInstanceCount == 0u) {
                        return;
                    }
                    PassCmd.SetViewportAndScissor(ShadowRes, ShadowRes, true);
                    PassCmd.BindGraphicsPipeline(Impl->ShadowPipeline);
                    PassCmd.BindVertexBuffer(Impl->AssetCache.GetVertexBuffer());
                    PassCmd.BindIndexBufferU32(Impl->AssetCache.GetIndexBuffer());

                    ShadowPushConstants Push{};
                    Push.LightViewProj = CascadeMat;
                    Push.InstanceBufferBindless = Impl->InstanceBindless[RingSlot];
                    Push.MaterialBufferBindless = Impl->AssetCache.GetMaterialBindlessIndex();
                    Push.ExtraVertexBufferBindless = Impl->AssetCache.GetExtraVertexBindlessIndex();
                    Push.SkinVertexBufferBindless = Impl->AssetCache.GetSkinVertexBindlessIndex();
                    Push.BonePaletteBufferBindless = Impl->BonePaletteBindless[RingSlot];
                    Push.MorphDeltaBufferBindless = Impl->AssetCache.GetMorphDeltaBindlessIndex();
                    Push.ActiveMorphBufferBindless = Impl->ActiveMorphBindless[RingSlot];
                    PassCmd.PushConstants(Impl->ShadowPipeline, &Push, sizeof(Push), 0);

                    const u64 CmdOffset =
                        static_cast<u64>(CascadeIdx) * IndirectSliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand);
                    PassCmd.DrawIndexedIndirectCount(
                        Impl->IndirectBuffers[RingSlot],
                        CmdOffset,
                        Impl->DrawCountBuffers[RingSlot],
                        CascadeIdx * sizeof(u32),
                        PbrInstanceCount
                    );
                    ++Impl->LastStats.DrawCalls;
                    Impl->LastStats.IndirectDrawMaxCount += PbrInstanceCount;
                }
            );
        }

        // Pass 7: HDR Opaque PBR + Skybox Pass (MRT: HdrSceneColor + VelocityBuffer + Depth)
        Impl->Graph.AddPass(
            "HdrPbrAndSkyboxPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteColor(RgHdrColor, true, core::Vec4{0.0f, 0.0f, 0.0f, 1.0f});
                Builder.WriteColor(RgVelocity, true, core::Vec4{0.0f, 0.0f, 0.0f, 0.0f});
                Builder.WriteDepth(RgViewportDepth, true, 1.0f);
                Builder.ReadTexture(RgShadowArray, rhi::ResourceState::ShaderRead);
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
                    PassCmd.BindVertexBuffer(Impl->AssetCache.GetVertexBuffer());
                    PassCmd.BindIndexBufferU32(Impl->AssetCache.GetIndexBuffer());

                    PbrPushConstants PbrPush{};
                    PbrPush.GlobalsBufferBindless = Impl->GlobalsBindless[RingSlot];
                    PbrPush.InstanceBufferBindless = Impl->InstanceBindless[RingSlot];
                    PbrPush.ExplicitInstanceIndex = 0;
                    PbrPush.UseExplicitInstance = 0;

                    PassCmd.BindGraphicsPipeline(Impl->PbrSingleSidedPipeline);
                    PassCmd.PushConstants(Impl->PbrSingleSidedPipeline, &PbrPush, sizeof(PbrPush), 0);
                    const u64 SingleOffset = 4ULL * IndirectSliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand);
                    PassCmd.DrawIndexedIndirectCount(
                        Impl->IndirectBuffers[RingSlot],
                        SingleOffset,
                        Impl->DrawCountBuffers[RingSlot],
                        4u * sizeof(u32),
                        PbrInstanceCount
                    );
                    ++Impl->LastStats.DrawCalls;
                    Impl->LastStats.IndirectDrawMaxCount += PbrInstanceCount;

                    if (HasDoubleSidedInstances) {
                        PassCmd.BindGraphicsPipeline(Impl->PbrDoubleSidedPipeline);
                        PassCmd.PushConstants(Impl->PbrDoubleSidedPipeline, &PbrPush, sizeof(PbrPush), 0);
                        const u64 DoubleOffset = 5ULL * IndirectSliceCapacity * sizeof(rhi::DrawIndexedIndirectCommand);
                        PassCmd.DrawIndexedIndirectCount(
                            Impl->IndirectBuffers[RingSlot],
                            DoubleOffset,
                            Impl->DrawCountBuffers[RingSlot],
                            5u * sizeof(u32),
                            PbrInstanceCount
                        );
                        ++Impl->LastStats.DrawCalls;
                        Impl->LastStats.IndirectDrawMaxCount += PbrInstanceCount;
                    }
                }

                // Skybox background at depth == 1.0 (unflipped fullscreen triangle)
                PassCmd.SetViewportAndScissor(ViewW, ViewH, false);
                PassCmd.BindGraphicsPipeline(Impl->SkyboxPipeline);
                SkyboxPushConstants SkyPush{};
                SkyPush.GlobalsBufferBindless = Impl->GlobalsBindless[RingSlot];
                PassCmd.PushConstants(Impl->SkyboxPipeline, &SkyPush, sizeof(SkyPush), 0);
                PassCmd.Draw(3, 1, 0, 0);
                ++Impl->LastStats.DrawCalls;
            }
        );

        // Pass 7b (Optional): Sorted Back-to-Front AlphaMode::Blend Transparent PBR Pass
        // Binds single color attachment (HdrSceneColor) + DepthRead (DepthWrite=false) so velocity
        // MRT buffer is untouched and translucent visors/eye-highlights blend cleanly over sky &
        // opaque geometry.
        if (!TransparentDraws.empty()) {
            Impl->Graph.AddPass(
                "HdrTransparentPbrPass",
                [&](RenderGraph::PassBuilder& Builder) {
                    Builder.WriteColor(RgHdrColor, false);
                    Builder.WriteDepth(RgViewportDepth, false);
                    Builder.ReadTexture(RgShadowArray, rhi::ResourceState::ShaderRead);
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
                    PassCmd.BindVertexBuffer(Impl->AssetCache.GetVertexBuffer());
                    PassCmd.BindIndexBufferU32(Impl->AssetCache.GetIndexBuffer());

                    bool BoundDoubleSided = false;
                    bool HasBoundPipeline = false;

                    PbrPushConstants PbrPush{};
                    PbrPush.GlobalsBufferBindless = Impl->GlobalsBindless[RingSlot];
                    PbrPush.InstanceBufferBindless = Impl->InstanceBindless[RingSlot];
                    PbrPush.UseExplicitInstance = 1u;

                    for (const TransparentDrawItem& Item : TransparentDraws) {
                        const rhi::GraphicsPipelineHandle DesiredPipe = Item.DoubleSided
                            ? Impl->PbrTransparentDoubleSidedPipeline
                            : Impl->PbrTransparentSingleSidedPipeline;
                        if (!HasBoundPipeline || BoundDoubleSided != Item.DoubleSided) {
                            PassCmd.BindGraphicsPipeline(DesiredPipe);
                            HasBoundPipeline = true;
                            BoundDoubleSided = Item.DoubleSided;
                        }
                        PbrPush.ExplicitInstanceIndex = Item.InstanceIndex;
                        PassCmd.PushConstants(DesiredPipe, &PbrPush, sizeof(PbrPush), 0);
                        PassCmd.DrawIndexed(Item.IndexCount, 1, Item.FirstIndex, Item.BaseVertex, 0);
                        ++Impl->LastStats.DrawCalls;
                    }
                }
            );
        }

        // Pass 8 (Optional): Temporal Anti-Aliasing (TAA) Resolve Pass
        RgTextureHandle RgResolvedHdr = RgHdrColor;
        u32 ResolvedHdrBindless = Impl->HdrSceneBindless;
        const AntiAliasingMode AaMode = Impl->ActiveScene.PostProcess.AntiAliasing;

        if (AaMode == AntiAliasingMode::Taa) {
            const u32 CurrIdx = static_cast<u32>(Impl->RenderedFrames % 2ULL);
            const u32 PrevIdx = 1u - CurrIdx;
            const RgTextureHandle RgTaaCurr =
                Impl->Graph.ImportTexture("TaaHistoryCurr", Impl->TaaHistory[CurrIdx], Impl->TaaHistoryStates[CurrIdx]);
            const RgTextureHandle RgTaaPrev =
                Impl->Graph.ImportTexture("TaaHistoryPrev", Impl->TaaHistory[PrevIdx], Impl->TaaHistoryStates[PrevIdx]);
            const bool ResetHistory = !Impl->TaaHistoryValid;

            Impl->Graph.AddPass(
                "TaaResolvePass",
                [&](RenderGraph::PassBuilder& Builder) {
                    Builder.ReadTexture(RgHdrColor, rhi::ResourceState::ShaderRead);
                    Builder.ReadTexture(RgVelocity, rhi::ResourceState::ShaderRead);
                    Builder.ReadTexture(RgTaaPrev, rhi::ResourceState::ShaderRead);
                    Builder.WriteColor(RgTaaCurr, false);
                },
                [this, ViewW, ViewH, PrevIdx, ResetHistory](rhi::CommandList& PassCmd) {
                    PassCmd.SetViewportAndScissor(ViewW, ViewH, false);
                    PassCmd.BindGraphicsPipeline(Impl->TaaPipeline);

                    TaaPushConstants Push{};
                    Push.CurrHdrBindless = Impl->HdrSceneBindless;
                    Push.PrevHistoryBindless = Impl->TaaHistoryBindless[PrevIdx];
                    Push.VelocityBindless = Impl->VelocityBindless;
                    Push.ResetHistory = ResetHistory ? 1u : 0u;
                    Push.InvResolution = core::Vec2{
                        1.0f / static_cast<f32>(std::max(1u, ViewW)),
                        1.0f / static_cast<f32>(std::max(1u, ViewH)),
                    };
                    Push.BlendFactor = 0.10f;
                    PassCmd.PushConstants(Impl->TaaPipeline, &Push, sizeof(Push), 0);
                    PassCmd.Draw(3, 1, 0, 0);
                    ++Impl->LastStats.DrawCalls;
                }
            );

            Impl->TaaHistoryStates[PrevIdx] = rhi::ResourceState::ShaderRead;
            // TaaHistory[CurrIdx] will be transitioned to ShaderRead by Histogram & ToneMap passes!
            Impl->TaaHistoryStates[CurrIdx] = rhi::ResourceState::ShaderRead;
            Impl->TaaHistoryValid = true;
            RgResolvedHdr = RgTaaCurr;
            ResolvedHdrBindless = Impl->TaaHistoryBindless[CurrIdx];
        } else {
            Impl->TaaHistoryValid = false;
        }

        // Pass 9 & 10: Auto-Exposure Luminance Histogram + Temporal Adaptation Compute Passes
        const RenderPostProcessSettings PostCfg = Impl->ActiveScene.PostProcess;
        const bool ForceInstant = !Impl->ExposureInitialized || PostCfg.ForceInstantExposure;
        const f32 FrameDt = std::clamp(Impl->ActiveScene.DeltaSeconds, 1.0f / 240.0f, 0.25f);

        Impl->Graph.AddPass(
            "LuminanceHistogramPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(RgResolvedHdr, rhi::ResourceState::ShaderRead);
                Builder.WriteBuffer(RgHistogram, rhi::ResourceState::StorageReadWrite);
            },
            [this, ViewW, ViewH, ResolvedHdrBindless](rhi::CommandList& PassCmd) {
                PassCmd.BindComputePipeline(Impl->HistogramBuildPipeline);
                ExposurePushConstants Push{};
                Push.HdrTextureBindless = ResolvedHdrBindless;
                Push.HistogramBufferBindless = Impl->HistogramBindless;
                Push.ExposureBufferBindless = Impl->ExposureBindless;
                Push.Width = ViewW;
                Push.Height = ViewH;
                PassCmd.PushComputeConstants(Impl->HistogramBuildPipeline, &Push, sizeof(Push), 0);
                PassCmd.Dispatch((ViewW + 15u) / 16u, (ViewH + 15u) / 16u, 1u);
            }
        );

        Impl->Graph.AddPass(
            "ExposureAdaptationPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteBuffer(RgHistogram, rhi::ResourceState::StorageReadWrite);
                Builder.WriteBuffer(RgExposure, rhi::ResourceState::StorageReadWrite);
            },
            [this, ViewW, ViewH, PostCfg, FrameDt, ForceInstant](rhi::CommandList& PassCmd) {
                PassCmd.BindComputePipeline(Impl->ExposureAdaptPipeline);
                ExposurePushConstants Push{};
                Push.HistogramBufferBindless = Impl->HistogramBindless;
                Push.ExposureBufferBindless = Impl->ExposureBindless;
                Push.Width = ViewW;
                Push.Height = ViewH;
                Push.DeltaSeconds = FrameDt;
                Push.AdaptationSpeed = std::max(0.1f, PostCfg.AdaptationSpeed);
                Push.TargetExposureScale = std::exp2(PostCfg.ManualExposureEv);
                Push.AutoExposureEnabled = PostCfg.AutoExposureEnabled ? 1u : 0u;
                Push.ManualExposureLinear = std::exp2(PostCfg.ManualExposureEv);
                Push.ForceInstantAdapt = ForceInstant ? 1u : 0u;
                PassCmd.PushComputeConstants(Impl->ExposureAdaptPipeline, &Push, sizeof(Push), 0);
                PassCmd.Dispatch(1u, 1u, 1u);
            }
        );
        Impl->ExposureInitialized = true;

        // Pass 11: Tone Mapping (ACES / AgX / Khronos Neutral) -> LDR
        const bool RunFxaa = (AaMode == AntiAliasingMode::Fxaa);
        RgLdrTemp = RunFxaa ? Impl->Graph.ImportTexture("LdrToneMappedTemp", Impl->LdrPostTemp, Impl->LdrTempState)
                            : RgViewportColor;
        const bool FinalPassNeedsSideEffect = !RunFxaa && !HasSelectionOutline && !HasDebugLines && !HasOverlay &&
            !Impl->InspectorCompositionMode && !DoCapture && !Impl->RhiDevice.HasSwapchain();

        Impl->Graph.AddPass(
            "ToneMapPass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(RgResolvedHdr, rhi::ResourceState::ShaderRead);
                Builder.ReadBuffer(RgExposure, rhi::ResourceState::ShaderRead);
                Builder.WriteColor(RgLdrTemp, false);
                if (FinalPassNeedsSideEffect) {
                    Builder.MarkSideEffect();
                }
            },
            [this, ViewW, ViewH, ResolvedHdrBindless, PostCfg](rhi::CommandList& PassCmd) {
                PassCmd.SetViewportAndScissor(ViewW, ViewH, false);
                PassCmd.BindGraphicsPipeline(Impl->ToneMapPipeline);

                ToneMapPushConstants Push{};
                Push.HdrTextureBindless = ResolvedHdrBindless;
                Push.ExposureBufferBindless = Impl->ExposureBindless;
                Push.ToneMapOperator = static_cast<u32>(PostCfg.ToneMapper);
                Push.UseExposureBuffer = 1u;
                Push.ManualExposureScale = std::exp2(PostCfg.ManualExposureEv);
                PassCmd.PushConstants(Impl->ToneMapPipeline, &Push, sizeof(Push), 0);
                PassCmd.Draw(3, 1, 0, 0);
                ++Impl->LastStats.DrawCalls;
            }
        );

        // Pass 12 (Optional): FXAA Anti-Aliasing Pass
        if (RunFxaa) {
            Impl->Graph.AddPass(
                "FxaaPass",
                [&](RenderGraph::PassBuilder& Builder) {
                    Builder.ReadTexture(RgLdrTemp, rhi::ResourceState::ShaderRead);
                    Builder.WriteColor(RgViewportColor, false);
                    if (!HasSelectionOutline && !HasDebugLines && !HasOverlay && !Impl->InspectorCompositionMode &&
                        !DoCapture && !Impl->RhiDevice.HasSwapchain()) {
                        Builder.MarkSideEffect();
                    }
                },
                [this, ViewW, ViewH](rhi::CommandList& PassCmd) {
                    PassCmd.SetViewportAndScissor(ViewW, ViewH, false);
                    PassCmd.BindGraphicsPipeline(Impl->FxaaPipeline);

                    FxaaPushConstants Push{};
                    Push.SourceTextureBindless = Impl->LdrPostTempBindless;
                    Push.Enabled = 1u;
                    Push.InvResolution = core::Vec2{
                        1.0f / static_cast<f32>(std::max(1u, ViewW)),
                        1.0f / static_cast<f32>(std::max(1u, ViewH)),
                    };
                    PassCmd.PushConstants(Impl->FxaaPipeline, &Push, sizeof(Push), 0);
                    PassCmd.Draw(3, 1, 0, 0);
                    ++Impl->LastStats.DrawCalls;
                }
            );
        }

        Impl->PrevCameraOrigin = Cam.WorldOrigin;
        Impl->PrevUnjitteredViewProj = UnjitteredViewProj;
        Impl->HasPrevCamera = true;
    }

    // Selected Entity Silhouette Outline Pass (Mask + Smooth Edge Composite onto ViewportColor)
    if (HasSelectionOutline) {
        RgSelectionMask = Impl->Graph.ImportTexture("SelectionMask", Impl->SelectionMaskTex, Impl->SelectionMaskState);

        Impl->Graph.AddPass(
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
                PassCmd.BindGraphicsPipeline(Impl->SelectionMaskPipeline);
                PassCmd.BindVertexBuffer(Impl->AssetCache.GetVertexBuffer());
                PassCmd.BindIndexBufferU32(Impl->AssetCache.GetIndexBuffer());

                const u32 MatBufBindless = Impl->AssetCache.GetMaterialBindlessIndex();
                const u32 GlobalsBufBindless = Impl->GlobalsBindless[RingSlot];
                const u32 InstBufBindless = Impl->InstanceBindless[RingSlot];
                for (const SelectedOutlineDrawItem& Item : SelectedDraws) {
                    SelectionOutlinePushConstants Push{};
                    Push.Mvp = UnjitteredViewProj * Item.CamRelModel;
                    Push.OutlineColor = core::Vec4{1.0f, 1.0f, 1.0f, Item.TintAlpha};
                    Push.UvScale = Item.UvScale;
                    Push.MaterialBufferBindless =
                        Item.UseMaterialAlphaMask ? MatBufBindless : rhi::Device::InvalidBindlessIndex;
                    Push.MaterialIndex = Item.MaterialIndex;
                    if (Item.UsePbrInstance) {
                        Push.GlobalsBufferBindless = GlobalsBufBindless;
                        Push.InstanceBufferBindless = InstBufBindless;
                        Push.InstanceIndex = Item.InstanceIndex;
                    }
                    PassCmd.PushConstants(Impl->SelectionMaskPipeline, &Push, sizeof(Push), 0);
                    PassCmd.DrawIndexed(Item.IndexCount, 1, Item.FirstIndex, Item.BaseVertex, 0);
                    ++Impl->LastStats.DrawCalls;
                }
            }
        );

        Impl->Graph.AddPass(
            "SelectionOutlinePass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.ReadTexture(RgSelectionMask, rhi::ResourceState::ShaderRead);
                Builder.WriteColor(RgViewportColor, false);
                if (!HasDebugLines && !HasOverlay && !Impl->InspectorCompositionMode && !DoCapture &&
                    !Impl->RhiDevice.HasSwapchain()) {
                    Builder.MarkSideEffect();
                }
            },
            [this, ViewW, ViewH](rhi::CommandList& PassCmd) {
                PassCmd.SetViewportAndScissor(ViewW, ViewH, false);
                PassCmd.BindGraphicsPipeline(Impl->SelectionOutlinePipeline);

                SelectionOutlinePushConstants Push{};
                Push.OutlineColor = core::Vec4{1.0f, 0.58f, 0.10f, 0.95f};
                Push.InvResolution = core::Vec2{
                    1.0f / static_cast<f32>(std::max(1u, ViewW)),
                    1.0f / static_cast<f32>(std::max(1u, ViewH)),
                };
                Push.MaskTextureBindless = Impl->SelectionMaskBindless;
                Push.ThicknessPixels = 2.25f;
                PassCmd.PushConstants(Impl->SelectionOutlinePipeline, &Push, sizeof(Push), 0);
                PassCmd.Draw(3, 1, 0, 0);
                ++Impl->LastStats.DrawCalls;
            }
        );
    }

    // Debug Line Pass (draws onto ViewportColor)
    if (HasDebugLines) {
        const RgBufferHandle RgDebugVb =
            Impl->Graph.ImportBuffer("DebugLineVB", ActiveLineBuffer, rhi::ResourceState::VertexAndIndexBuffer);

        Impl->Graph.AddPass(
            "DebugLinePass",
            [&](RenderGraph::PassBuilder& Builder) {
                Builder.WriteColor(RgViewportColor, false);
                Builder.WriteDepth(RgViewportDepth, false);
                Builder.ReadBuffer(RgDebugVb, rhi::ResourceState::VertexAndIndexBuffer);
                if (!HasOverlay && !Impl->InspectorCompositionMode && !DoCapture && !Impl->RhiDevice.HasSwapchain()) {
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
                    PassCmd.BindGraphicsPipeline(Impl->DebugLineDepthPipeline);
                    PassCmd.PushConstants(Impl->DebugLineDepthPipeline, &LinePush, sizeof(LinePush), 0);
                    PassCmd.Draw(DepthLineVertexCount, 1, 0, 0);
                    ++Impl->LastStats.DrawCalls;
                }
                if (OverlayLineVertexCount > 0) {
                    PassCmd.BindGraphicsPipeline(Impl->DebugLineOverlayPipeline);
                    PassCmd.PushConstants(Impl->DebugLineOverlayPipeline, &LinePush, sizeof(LinePush), 0);
                    PassCmd.Draw(OverlayLineVertexCount, 1, DepthLineVertexCount, 0);
                    ++Impl->LastStats.DrawCalls;
                }
                Impl->LastStats.DebugLinesSubmitted = (DepthLineVertexCount + OverlayLineVertexCount) / 2u;
            }
        );
    }

    // 2D Overlay / Dear ImGui Composition Pass
    if (Impl->InspectorCompositionMode || HasOverlay) {
        const u32 OutW = Impl->TargetWidth;
        const u32 OutH = Impl->TargetHeight;
        const bool ClearBg = Impl->InspectorCompositionMode;
        const u64 UploadedOverlayIndexCount = Impl->PendingOverlay.Indices.size();
        Impl->ActiveOverlayDisplayW = Impl->PendingOverlay.DisplayWidth;
        Impl->ActiveOverlayDisplayH = Impl->PendingOverlay.DisplayHeight;
        Impl->ActiveOverlayCommands = std::move(Impl->PendingOverlay.Commands);
        Impl->PendingOverlay.Clear();

        RgBufferHandle RgOverlayVb{};
        RgBufferHandle RgOverlayIb{};
        if (HasOverlay) {
            RgOverlayVb =
                Impl->Graph.ImportBuffer("OverlayVB", ActiveOverlayVb, rhi::ResourceState::VertexAndIndexBuffer);
            RgOverlayIb =
                Impl->Graph.ImportBuffer("OverlayIB", ActiveOverlayIb, rhi::ResourceState::VertexAndIndexBuffer);
        }

        Impl->Graph.AddPass(
            "Overlay2DPass",
            [&](RenderGraph::PassBuilder& Builder) {
                if (Impl->InspectorCompositionMode) {
                    Builder.ReadTexture(RgViewportColor, rhi::ResourceState::ShaderRead);
                }
                if (HasOverlay) {
                    Builder.ReadBuffer(RgOverlayVb, rhi::ResourceState::VertexAndIndexBuffer);
                    Builder.ReadBuffer(RgOverlayIb, rhi::ResourceState::VertexAndIndexBuffer);
                }
                Builder.WriteColor(RgSceneColor, ClearBg, core::Vec4{0.09f, 0.10f, 0.12f, 1.0f});
                if (!DoCapture && !Impl->RhiDevice.HasSwapchain()) {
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

                PassCmd.BindGraphicsPipeline(Impl->OverlayPipeline);
                PassCmd.BindVertexBuffer(ActiveOverlayVb);
                PassCmd.BindIndexBufferU32(ActiveOverlayIb);

                const f32 DispW = static_cast<f32>(
                    std::max(1u, Impl->ActiveOverlayDisplayW > 0 ? Impl->ActiveOverlayDisplayW : OutW)
                );
                const f32 DispH = static_cast<f32>(
                    std::max(1u, Impl->ActiveOverlayDisplayH > 0 ? Impl->ActiveOverlayDisplayH : OutH)
                );

                OverlayPushConstants Push{};
                Push.Scale = core::Vec2{2.0f / DispW, 2.0f / DispH};
                Push.Translate = core::Vec2{-1.0f, -1.0f};

                for (const OverlayDrawCmd& CmdItem : Impl->ActiveOverlayCommands) {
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
                        ? Impl->AssetCache.GetDefaultWhiteBindlessIndex()
                        : CmdItem.BindlessTextureIndex;
                    PassCmd.PushConstants(Impl->OverlayPipeline, &Push, sizeof(Push), 0);
                    PassCmd.DrawIndexed(CmdItem.IndexCount, 1, CmdItem.FirstIndex, CmdItem.VertexOffset, 0);
                    ++Impl->LastStats.DrawCalls;
                    ++Impl->LastStats.OverlayDrawCalls;
                }
            }
        );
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
    if (Impl->InspectorCompositionMode) {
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
    if (RgLdrTemp.IsValid() && RgLdrTemp != RgViewportColor) {
        Impl->LdrTempState = Impl->Graph.GetFinalTextureState(RgLdrTemp);
    }
    if (RgSelectionMask.IsValid()) {
        Impl->SelectionMaskState = Impl->Graph.GetFinalTextureState(RgSelectionMask);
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

nlohmann::json Renderer::Inspect() const {
    return nlohmann::json{
        {"subsystem", "plana::render::Renderer"},
        {"initialized", Impl->Initialized},
        {"target_width", Impl->TargetWidth},
        {"target_height", Impl->TargetHeight},
        {"viewport_width", GetViewportWidth()},
        {"viewport_height", GetViewportHeight()},
        {"inspector_composition_mode", Impl->InspectorCompositionMode},
        {"use_pbr_pipeline", Impl->ActiveScene.UsePbrPipeline},
        {"rendered_frames", Impl->RenderedFrames},
        {"demo_scene",
         Impl->Config.DemoScene == DemoSceneKind::Triangle
             ? "Triangle"
             : (Impl->Config.DemoScene == DemoSceneKind::RotatingCube ? "RotatingCube" : "WorldScene")},
        {"csm_splits_view_z", Impl->LastCascadeSplits},
        {"shadow_map_resolution", Impl->ShadowMapResolution},
        {"ibl_baked", !Impl->IblDirty && Impl->BrdfLutBaked},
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
         }},
        {"gpu_asset_cache", Impl->AssetCache.Inspect()},
        {"shader_compiler", Impl->Compiler.Inspect()},
        {"lit_cube_vs_reflection", Impl->CubeVsReflection.ToJson()},
        {"lit_cube_fs_reflection", Impl->CubeFsReflection.ToJson()},
        {"render_graph", Impl->Graph.Inspect()},
        {"rhi_device", Impl->RhiDevice.Inspect()},
    };
}

}  // namespace plana::render
