#pragma once

#include <array>

#include "plana/asset/AssetFormat.h"
#include "plana/core/EngineRates.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/render/RenderSettings.h"
#include "plana/render/ShaderInterop.h"
#include "plana/rhi/Device.h"

namespace plana::render {

struct DebugLineGpuVertex {
    core::Vec3 Position{};
    core::Vec4 Color{};
};

struct GpuLinePushConstants {
    core::Mat4 CameraRelativeViewProj{1.0f};
};

struct GpuActiveMorphChannel {
    u32 TargetIndex = 0;
    f32 Weight = 0.0f;
    f32 PreviousWeight = 0.0f;
    u32 Reserved = 0;
};
static_assert(sizeof(GpuActiveMorphChannel) == 16, "GpuActiveMorphChannel must be 16 bytes");

struct GpuInstanceData {
    core::Mat4 CameraRelativeModel{1.0f};
    core::Mat4 PreviousCameraRelativeModel{1.0f};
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
    u32 PreviousBonePaletteOffset = 0;
    u32 BoneCount = 0;
    u32 MorphDeltaBase = 0;
    u32 MorphVertexStride = 0;
    u32 ActiveMorphOffset = 0;
    u32 ActiveMorphCount = 0;
    core::Vec4 FaceCenterAndRadius{0.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 FaceForward{0.0f, 0.0f, -1.0f, 0.0f};
    core::Vec4 FaceRight{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 ShaderParams{0.0f, 0.0f, 0.0f, 0.0f};
};
static_assert(sizeof(GpuInstanceData) == 288, "GpuInstanceData must be 288 bytes");

static_assert(
    (asset::MeshVertexFlags::HasExtraStream << interop::InstanceVertexFlagsShift) == interop::InstanceFlagHasExtra
);
static_assert((asset::MeshVertexFlags::HasColor0 << interop::InstanceVertexFlagsShift) == interop::InstanceFlagColor0);
static_assert(
    (asset::MeshVertexFlags::HasTextureCoordinate1 << interop::InstanceVertexFlagsShift) == interop::InstanceFlagUv1
);

constexpr u8 StencilRefHair = 1u;

inline constexpr rhi::Format PrepassNormalRoughnessFormat = rhi::Format::RGBA16Float;
// Caster maps hold a character id in one 8-bit channel; zero means no character.
inline constexpr rhi::Format CasterMapFormat = rhi::Format::R8Unorm;
inline constexpr u32 MaxShadowCharacterId = 255u;
inline constexpr rhi::Format GiIrradianceAtlasFormat = rhi::Format::RGBA16Float;
inline constexpr rhi::Format GiDistanceAtlasFormat = rhi::Format::RG16Float;
inline constexpr rhi::Format ScreenReflectionFormat = rhi::Format::RGBA16Float;
inline constexpr rhi::Format ScreenReflectionHitDistanceFormat = rhi::Format::R16Float;

struct GpuSceneGlobals {
    core::Mat4 CameraRelativeViewProj{1.0f};
    core::Mat4 UnjitteredViewProj{1.0f};
    core::Mat4 PreviousUnjitteredViewProj{1.0f};
    core::Mat4 InverseViewProj{1.0f};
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
    u32 VisualizationMode = 0;
    u32 SkinVertexBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 BonePaletteBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 MorphDeltaBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 ActiveMorphBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 ScreenOcclusionBindless = rhi::Device::InvalidBindlessIndex;

    core::Mat4 CameraRelativeView{1.0f};
    core::Vec4 ViewportSizeAndInverse{1280.0f, 720.0f, 1.0f / 1280.0f, 1.0f / 720.0f};
    core::Vec4 CameraParams{0.1f, 1000.0f, 0.52f, 16.0f / 9.0f};
    core::Vec4 ToonLightParams{1.0f, 1.0f, 0.75f, 0.0f};
    core::Vec4 ToonSssTintAndStrength{1.0f, 0.42f, 0.30f, 0.22f};
    core::Vec4 ToonRimColorAndStrength{1.0f, 1.0f, 1.0f, 0.0f};
    core::Vec4 ToonRimParams{0.0f, 0.06f, 0.35f, 0.0f};
    core::Vec4 ToonFaceParams{0.04f, 0.8f, 0.0f, 0.0f};
    core::Vec4 ToonHairShadowParams{0.0f, 0.0f, 0.12f, 0.0f};
    core::Vec4 ToonHairSpecularParams{0.20f, 220.0f, 0.12f, 0.0f};
    core::Vec4 ToonHairSpecularParams2{0.06f, 40.0f, -0.18f, 0.0f};
    core::Vec4 ToonEyeParams{0.035f, 1.4f, 180.0f, 0.55f};
    core::Vec4 ToonSpecularParams{0.85f, 0.65f, 0.0f, 0.0f};
    core::Vec4 ToonOutlineParams{1.6f, 0.004f, 14.0f, 38.0f};
    core::Vec4 ToonOutlineColorAndBias{0.28f, 0.22f, 0.26f, 0.0006f};
    u32 ToonRampAtlasBindless = rhi::Device::InvalidBindlessIndex;
    u32 ToonMatCapBindless = rhi::Device::InvalidBindlessIndex;
    u32 PrepassDepthBindless = rhi::Device::InvalidBindlessIndex;
    f32 ToonScreenAoStrength = 0.5f;

    u32 LocalLightBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 ClusterGridBindless = rhi::Device::InvalidBindlessIndex;
    u32 ClusterLightIndexBindless = rhi::Device::InvalidBindlessIndex;
    u32 LocalLightCount = 0;
    u32 ClusterTilesX = 1;
    u32 ClusterTilesY = 1;
    u32 ClusterSlices = 1;
    u32 ToonKeyLightIndex = 0xFFFFFFFFu;
    core::Vec4 ClusterZParams{0.0f, 0.0f, 0.0f, 0.0f};

    u32 LocalShadowBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 LocalShadowAtlasBindless = rhi::Device::InvalidBindlessIndex;
    u32 LocalShadowCount = 0;
    f32 LocalShadowAtlasTexel = 0.0f;

    core::Vec4 ToonIndirectParams{0.35f, 1.0f, 0.45f, 0.6f};
    core::Vec4 ToonIndirectRangeAndOutline{0.6f, 1.25f, 0.5f, 0.6f};

    core::Vec4 ToonLightLimitParams{1.0f, 1.0f, 2.0f, 0.12f};
    core::Vec4 ToonCoolTintAndBlend{0.78f, 0.84f, 1.0f, 0.0f};
    core::Vec4 ToonSeeThroughParams{0.18f, 0.658f, 0.293f, 0.80f};
    core::Vec4 ToonFabricParams{0.35f, 0.25f, 0.0f, 0.0f};

    u32 ReflectionProbeBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 ReflectionProbeCount = 0;
    u32 ScreenReflectionBindless = rhi::Device::InvalidBindlessIndex;
    u32 ToonHairDepthBindless = rhi::Device::InvalidBindlessIndex;
    core::Vec4 ShadingEyePosition{0.0f, 0.0f, 0.0f, 0.0f};

    u32 FogParamsBindless = rhi::Device::InvalidBindlessIndex;
    u32 FogIntegratedBindless = rhi::Device::InvalidBindlessIndex;
    u32 CameraOrthographic = 0;
    f32 CameraOrthographicHalfHeight = 0.0f;

    u32 DecalBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 DecalClusterGridBindless = rhi::Device::InvalidBindlessIndex;
    u32 DecalClusterIndexBindless = rhi::Device::InvalidBindlessIndex;
    u32 DecalCount = 0;

    u32 GiVolumeBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 GiVolumeCount = 0;
    u32 GiIrradianceBindless = rhi::Device::InvalidBindlessIndex;
    u32 GiDistanceBindless = rhi::Device::InvalidBindlessIndex;
    u32 GiProbeStateBindless = rhi::Device::InvalidBindlessIndex;
    f32 GiSurfaceBias = 0.3f;
    f32 LocalShadowFilterScale = 1.0f;
    u32 ExposureBufferBindless = rhi::Device::InvalidBindlessIndex;
    std::array<u32, 4> CascadeCasterMapBindless{
        rhi::Device::InvalidBindlessIndex,
        rhi::Device::InvalidBindlessIndex,
        rhi::Device::InvalidBindlessIndex,
        rhi::Device::InvalidBindlessIndex,
    };
    u32 LocalCasterMapBindless = rhi::Device::InvalidBindlessIndex;
    u32 GiIrradianceAtlasBindless = rhi::Device::InvalidBindlessIndex;
    u32 GiDistanceAtlasBindless = rhi::Device::InvalidBindlessIndex;
    u32 StaticVertexBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 StaticIndexBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 InstanceBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 Reserved0 = 0;
    u32 Reserved1 = 0;

    core::Vec4 PatternOriginAndTime{0.0f, 0.0f, 0.0f, 0.0f};
};
static_assert(sizeof(GpuSceneGlobals) == 1296, "GpuSceneGlobals must be 1296 bytes");

struct GpuGiVolume {
    core::Vec4 Origin{0.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 Spacing{1.0f, 1.0f, 1.0f, 0.0f};
    std::array<u32, 4> CountsAndFirst{2u, 2u, 2u, 0u};
};
static_assert(sizeof(GpuGiVolume) == 48, "GpuGiVolume must be 48 bytes");

struct GiPushConstants {
    u32 GlobalsBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 RayBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 TotalProbes = 0;
    u32 FirstProbe = 0;
    u32 ProbeCount = 0;
    u32 RaysPerProbe = 128;
    u32 Reserved0 = 0;
    u32 Reserved1 = 0;
    core::Vec4 RayRotation{0.0f, 0.0f, 0.0f, 1.0f};
    f32 HistoryWeight = 0.95f;
    f32 FastHistoryWeight = 0.8f;
    u32 Reserved2 = 0;
    u32 Reserved3 = 0;
};
static_assert(sizeof(GiPushConstants) == 64, "GiPushConstants must be 64 bytes");

struct GpuReflectionProbe {
    core::Vec4 CenterAndBlendDistance{0.0f, 0.0f, 0.0f, 1.0f};
    core::Vec4 HalfExtentsAndIntensity{1.0f, 1.0f, 1.0f, 1.0f};
    u32 PrefilteredCubeBindless = rhi::Device::InvalidBindlessIndex;
    u32 IrradianceCubeBindless = rhi::Device::InvalidBindlessIndex;
    u32 Reserved0 = 0;
    u32 Reserved1 = 0;
};
static_assert(sizeof(GpuReflectionProbe) == 48, "GpuReflectionProbe must be 48 bytes");

struct ReflectionProbeCapturePushConstants {
    core::Mat4 FaceViewProj{1.0f};
    u32 Mode = 0;
    u32 FaceIndex = 0;
    u32 SourceBindless = 0;
    u32 TargetDimension = 1;
};
static_assert(
    sizeof(ReflectionProbeCapturePushConstants) == 80,
    "ReflectionProbeCapturePushConstants must be 80 bytes"
);

struct GpuLocalLight {
    core::Vec4 PositionAndRange{0.0f, 0.0f, 0.0f, 1.0f};
    core::Vec4 RadianceAndType{0.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 DirectionAndCosOuter{0.0f, 0.0f, -1.0f, -1.0f};
    core::Vec4 SpotParams{1.0f, 1.0f, 1.0f, -1.0f};
    core::Vec4 CookieRightAndTexture{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 IesProfile{0.0f, 0.0f, 0.0f, 0.0f};
};
static_assert(sizeof(GpuLocalLight) == 96, "GpuLocalLight must be 96 bytes");

struct GpuDecal {
    core::Vec4 RightAndTexture{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 Up{0.0f, 1.0f, 0.0f, 0.0f};
    core::Vec4 Forward{0.0f, 0.0f, -1.0f, 0.0f};
    core::Vec4 CenterAndWetness{0.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 ColorAndOpacity{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec4 Params{0.5f, 0.0f, 0.5f, 0.17f};
};
static_assert(sizeof(GpuDecal) == 96, "GpuDecal must be 96 bytes");

struct GpuLocalShadow {
    core::Mat4 CameraRelativeViewProj{1.0f};
    core::Vec4 AtlasRect{0.0f, 0.0f, 1.0f, 1.0f};
};
static_assert(sizeof(GpuLocalShadow) == 80, "GpuLocalShadow must be 80 bytes");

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

struct GpuOcclusionCullParams {
    std::array<core::Vec4, 6> FrustumPlanes{};
    core::Mat4 ViewProj{1.0f};
    u32 InstanceCount = 0;
    u32 IndirectSliceCapacity = 0;
    u32 DepthPyramidLevelCount = 0;
    u32 Reserved0 = 0;
    core::Vec2 DepthSize{1.0f, 1.0f};
    std::array<u32, 2> DepthPyramidBaseSize{1u, 1u};
    u32 FirstEarlyView = 0;
    u32 FirstLateView = 0;
    std::array<u32, 2> Reserved1{};
    std::array<u32, 16> DepthPyramidLevelOffsets{};
};
static_assert(sizeof(GpuOcclusionCullParams) == 272, "GpuOcclusionCullParams must be 272 bytes");

struct OcclusionCullPushConstants {
    u32 ParamsBufferBindless = 0;
    u32 InstanceBufferBindless = 0;
    u32 IndirectBufferBindless = 0;
    u32 CountBufferBindless = 0;
    u32 VisibilityBufferBindless = 0;
    u32 DepthPyramidBufferBindless = 0;
    u32 StatsBufferBindless = 0;
    u32 Phase = 0;
};
static_assert(sizeof(OcclusionCullPushConstants) == 32, "OcclusionCullPushConstants must be 32 bytes");

struct DepthPyramidBuildPushConstants {
    u32 SourceDepthBindless = 0;
    u32 DepthPyramidBufferBindless = 0;
    u32 SourceOffset = 0;
    u32 TargetOffset = 0;
    std::array<u32, 2> SourceSize{1u, 1u};
    std::array<u32, 2> TargetSize{1u, 1u};
    u32 Mode = 0;
    u32 Reserved0 = 0;
    u32 Reserved1 = 0;
    u32 Reserved2 = 0;
};
static_assert(sizeof(DepthPyramidBuildPushConstants) == 48, "DepthPyramidBuildPushConstants must be 48 bytes");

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
    core::Vec4 SunDirectionAndRoughness{0.55f, 0.80f, 0.65f, 0.0f};
    core::Vec4 ZenithColor{0.10f, 0.27f, 0.68f, 1.0f};
    core::Vec4 HorizonColor{0.58f, 0.74f, 0.94f, 1.0f};
    core::Vec4 GroundColor{0.14f, 0.13f, 0.12f, 1.0f};
    u32 Mode = 0;
    u32 FaceIndex = 0;
    u32 SourceCubeBindless = rhi::Device::InvalidBindlessIndex;
    u32 SampleCount = 64;
    u32 SkyTextureBindless = rhi::Device::InvalidBindlessIndex;
    f32 SkyYawRadians = 0.0f;
    u32 PanoramaCubeDimension = 0;
    u32 Reserved0 = 0;
};
static_assert(sizeof(IblBakePushConstants) == 96, "IblBakePushConstants must be 96 bytes");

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
    u32 PassFlags = 0;
    f32 PassAlphaScale = 1.0f;
    u32 Reserved0 = 0;
    u32 Reserved1 = 0;
};
static_assert(sizeof(PbrPushConstants) == 32, "PbrPushConstants must be 32 bytes");

struct ExposurePushConstants {
    u32 HdrTextureBindless = 0;
    u32 HistogramBufferBindless = 0;
    u32 ExposureBufferBindless = 0;
    u32 Width = 1;
    u32 Height = 1;
    f32 MinLogLum = -8.0f;
    f32 InverseLogLumRange = 1.0f / 14.0f;
    f32 LogLumRange = 14.0f;
    f32 DeltaSec = static_cast<f32>(core::DefaultFixedTickSec);
    f32 AdaptationSpeed = 3.0f;
    f32 TargetExposureScale = 1.0f;
    u32 AutoExposureEnabled = 1;
    f32 ManualExposureLinear = 1.0f;
    u32 ForceInstantAdapt = 0;
    f32 MinExposureScale = 0.15f;
    f32 MaxExposureScale = 4.0f;
    f32 MinMeteredLuminance = 0.04f;
    f32 MaxMeteredLuminance = 16.0f;
    f32 MeteredLowFraction = 0.1f;
    f32 MeteredHighFraction = 0.9f;
    f32 CompensatedFraction = 0.5f;
    u32 ToneMapOperator = 0;
    u32 ToneCurveBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 TonyLutBindless = rhi::Device::InvalidBindlessIndex;
};

inline constexpr std::array<u32, 3> LocalExposureGridSize{32, 18, 32};
inline constexpr usize LocalExposureGridCells =
    static_cast<usize>(LocalExposureGridSize[0]) * LocalExposureGridSize[1] * (LocalExposureGridSize[2] + 1);

struct LocalExposurePushConstants {
    u32 HdrTextureBindless = 0;
    u32 ExposureBufferBindless = 0;
    u32 LuminanceGridBindless = 0;
    u32 OffsetGridBindless = 0;
    f32 HighlightContrastScale = 1.0f;
    f32 ShadowContrastScale = 1.0f;
    f32 SurroundingsFraction = 0.0f;
    f32 MinExposureEv = 0.0f;
    f32 MaxExposureEv = 0.0f;
};
static_assert(sizeof(LocalExposurePushConstants) == 36, "LocalExposurePushConstants must be 36 bytes");

struct GpuFogParams {
    core::Mat4 ViewToCameraRelative{1.0f};
    core::Mat4 PreviousViewProjFromCurrent{1.0f};
    u32 GridX = 1;
    u32 GridY = 1;
    u32 GridZ = 1;
    u32 TilePixels = 16;
    core::Vec4 DepthParams{0.1f, 64.0f, 1.0f, 1.0f};
    core::Vec4 AlbedoAndDensity{1.0f, 1.0f, 1.0f, 0.0f};
    core::Vec4 HeightFog{0.0f, 0.0f, 0.5f, 0.3f};
    core::Vec4 LightScales{1.0f, 1.0f, 0.0f, 0.0f};
    core::Vec4 AmbientAndJitter{0.0f, 0.0f, 0.0f, 0.5f};
    u32 BeamCount = 0;
    u32 BeamSteps = 24;
    u32 FrameIndex = 0;
    u32 Flags = 0;
    f32 HistoryClampScale = 1.25f;
    u32 BeamShadowSegments = 8;
    u32 BeamShadowTaps = 4;
    u32 Reserved0 = 0;
    std::array<u32, 64> BeamLightIndices{};
};
static_assert(sizeof(GpuFogParams) == 512, "GpuFogParams must be 512 bytes");

struct VolumetricPushConstants {
    u32 GlobalsBufferBindless = 0;
    u32 FogParamsBindless = 0;
    u32 ScatterCurrentBindless = 0;
    u32 ScatterPreviousBindless = 0;
    u32 IntegratedBindless = 0;
    u32 DepthTextureBindless = 0;
    u32 RawBindless = 0;
};

struct GpuParticle {
    core::Vec4 PositionAndSize{0.0f, 0.0f, 0.0f, 0.1f};
    core::Vec4 RadianceAndOpacity{0.0f, 0.0f, 0.0f, 1.0f};
    core::Vec4 StretchAndRotation{0.0f, 0.0f, 0.0f, 0.0f};
    std::array<u32, 4> Sprite{};
    core::Vec4 Material{0.0f, 0.0f, 0.0f, 0.0f};
};
static_assert(sizeof(GpuParticle) == 80, "GpuParticle must be 80 bytes");

struct GpuParticleRibbonSegment {
    core::Vec4 NewerAndCoordinate{0.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 OlderAndCoordinate{0.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 NewerSide{0.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 OlderSide{0.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 NewerRadianceAndOpacity{0.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 OlderRadianceAndOpacity{0.0f, 0.0f, 0.0f, 0.0f};
    std::array<u32, 4> Texture{0xFFFFFFFFu, 0u, 0u, 0u};
};
static_assert(sizeof(GpuParticleRibbonSegment) == 112, "GpuParticleRibbonSegment must be 112 bytes");

inline constexpr u32 ParticleFlagLit = 1u;
inline constexpr u32 ParticleFlagAdditive = 2u;
inline constexpr u32 ParticleFlagRibbon = 4u;
inline constexpr u32 ParticleFlagMesh = 8u;
inline constexpr u32 ParticleFlagMaterial = 16u;
inline constexpr u32 ParticleFlagRefraction = 32u;
inline constexpr u32 ParticleRibbonDrawBit = 0x80000000u;
inline constexpr u32 ParticleNoTexture = 0xFFFFFFFFu;

struct GpuParticleEmitter {
    core::Vec4 AnchorAndDrag{0.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 SpawnOffsetAndRadius{0.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 AxisAndConeAngle{0.0f, 0.0f, -1.0f, 0.0f};
    core::Vec4 SpeedAndLifetime{0.0f, 0.0f, 1.0f, 1.0f};
    core::Vec4 SizeAndEmissive{0.1f, 0.1f, 0.0f, 0.0f};
    core::Vec4 ColorMin{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec4 ColorMax{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec4 Acceleration{0.0f, 0.0f, 0.0f, 0.0f};
    u32 SlotOffset = 0u;
    u32 Capacity = 0u;
    u32 SpawnCursor = 0u;
    u32 SpawnCount = 0u;
    u32 SpawnSeed = 0u;
    u32 SizeKeyCount = 0u;
    u32 ColorKeyCount = 0u;
    u32 Flags = 0u;
    std::array<core::Vec4, 4> SizeKeys{};
    std::array<core::Vec4, 2> ColorKeyLifeFractions{};
    std::array<core::Vec4, 8> ColorKeys{};
    core::Vec4 Rotation{0.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 Flipbook{0.0f, 0.0f, 0.0f, 0.0f};
    u32 TextureBindless = ParticleNoTexture;
    u32 FlipbookColumns = 1u;
    u32 FlipbookRows = 1u;
    u32 DrawRun = 0u;
    core::Vec4 PreviousSpawnOffset{0.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 DepthCollision{0.0f, 0.0f, 0.0f, 0.0f};
    u32 FirstMeshInstance = 0u;
    u32 InstancesPerParticle = 0u;
    u32 Reserved0 = 0u;
    u32 Reserved1 = 0u;
    u32 DissolveMaskBindless = ParticleNoTexture;
    u32 DistortionMaskBindless = ParticleNoTexture;
    u32 DissolveKeyCount = 0u;
    u32 AlphaMaskBindless = ParticleNoTexture;
    std::array<core::Vec4, 4> DissolveKeys{};
    core::Vec4 DissolveEdge{0.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 UvMotion{0.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 Distortion{0.0f, 0.0f, 0.0f, 0.0f};
};
static_assert(sizeof(GpuParticleEmitter) == 608, "GpuParticleEmitter must be 608 bytes");

struct GpuParticleState {
    core::Vec4 OffsetAndAge{0.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 VelocityAndLifetime{0.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 SizeBlendAndRotation{0.0f, 0.0f, 0.0f, 0.0f};
};
static_assert(sizeof(GpuParticleState) == 48, "GpuParticleState must be 48 bytes");

struct ParticleSimulatePushConstants {
    u32 EmitterBufferBindless = 0;
    u32 StateBufferBindless = 0;
    u32 DrawBufferBindless = 0;
    u32 SortKeyBufferBindless = 0;
    u32 StatsBufferBindless = 0;
    u32 EmitterCount = 0;
    u32 SortCount = 0;
    u32 SortBlockSize = 0;
    u32 SortCompareDistance = 0;
    f32 DeltaSec = 0.0f;
    u32 GlobalsBufferBindless = 0;
    u32 RunCount = 0;
    u32 RibbonBufferBindless = 0xFFFFFFFFu;
    u32 DepthTextureBindless = 0;
    u32 InstanceBufferBindless = 0xFFFFFFFFu;
    u32 MeshPass = 0;
    f32 CameraMoveX = 0.0f;
    f32 CameraMoveY = 0.0f;
    f32 CameraMoveZ = 0.0f;
};
static_assert(sizeof(ParticleSimulatePushConstants) == 76, "ParticleSimulatePushConstants must be 76 bytes");

struct ParticlePushConstants {
    u32 GlobalsBufferBindless = 0;
    u32 DrawBufferBindless = 0;
    u32 DepthTextureBindless = 0;
    u32 SlotCount = 0;
    u32 SortKeyBufferBindless = 0;
    u32 StatsBufferBindless = 0;
    u32 RunCountWord = 0;
    u32 RunFirstWord = 0;
    core::Vec4 CameraRight{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 CameraUp{0.0f, 1.0f, 0.0f, 0.0f};
    core::Vec4 CameraForward{0.0f, 0.0f, -1.0f, 0.0f};
    u32 RibbonBufferBindless = 0xFFFFFFFFu;
    u32 EmitterBufferBindless = 0xFFFFFFFFu;
};
static_assert(sizeof(ParticlePushConstants) == 88, "ParticlePushConstants must be 88 bytes");

struct TaaPushConstants {
    u32 CurrentHdrBindless = 0;
    u32 PreviousHistoryBindless = 0;
    u32 VelocityBindless = 0;
    u32 ResetHistory = 0;
    core::Vec2 InverseResolution{1.0f / 1280.0f, 1.0f / 720.0f};
    f32 BlendFactor = 0.10f;
    u32 ReactiveBindless = 0xFFFFFFFFu;
    f32 ReactiveCurrentWeight = 0.75f;
    f32 MotionCurrentWeight = 0.25f;
    f32 HistoryClampScale = 1.25f;
};

struct ToneMapPushConstants {
    u32 HdrTextureBindless = 0;
    u32 ExposureBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 ToneMapOperator = 0;
    u32 ToneCurveBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 LocalExposureGridBindless = rhi::Device::InvalidBindlessIndex;
    f32 BloomIntensity = 0.0f;
    u32 BloomTextureBindless = rhi::Device::InvalidBindlessIndex;
    u32 LutTextureBindless = rhi::Device::InvalidBindlessIndex;
    core::Vec4 ShadowTintAndPivot{1.0f, 1.0f, 1.0f, 0.25f};
    core::Vec4 MidtoneTintAndPivot{1.0f, 1.0f, 1.0f, 0.65f};
    core::Vec4 HighlightTintAndSaturation{1.0f, 1.0f, 1.0f, 1.0f};
    f32 Contrast = 1.0f;
    f32 LutStrength = 1.0f;
    f32 LutSize = 0.0f;
    u32 ColorGradingEnabled = 0;
    u32 TonyLutBindless = rhi::Device::InvalidBindlessIndex;
    u32 DiffusionTextureBindless = rhi::Device::InvalidBindlessIndex;
    f32 DiffusionStrength = 0.0f;
    f32 DiffusionGlowScale = 1.0f;
    f32 VignetteStrength = 0.0f;
    f32 VignetteStartFraction = 0.4f;
    f32 FilmGrainStrength = 0.0f;
    u32 FrameIndex = 0;
};
static_assert(sizeof(RenderToneCurveSettings) == 68, "ToneCurveSettings in ToneMap.slang must mirror this struct");
static_assert(sizeof(ToneMapPushConstants) == 128, "ToneMapPushConstants must be 128 bytes");

struct DofPushConstants {
    u32 HdrTextureBindless = 0;
    u32 DepthTextureBindless = 0;
    core::Vec2 InverseResolution{1.0f / 1280.0f, 1.0f / 720.0f};
    f32 NearPlane = 0.1f;
    f32 FarPlane = 1000.0f;
    f32 FocusDistance = 2.0f;
    f32 CocPixelScale = 0.0f;
    f32 MaxCocRadiusPixels = 12.0f;
    f32 RadiusStepScale = 1.0f;
    f32 Reserved0 = 0.0f;
    f32 Reserved1 = 0.0f;
};
static_assert(sizeof(DofPushConstants) == 48, "DofPushConstants must be 48 bytes");

struct MotionBlurPushConstants {
    u32 HdrTextureBindless = 0;
    u32 VelocityBindless = 0;
    u32 DepthTextureBindless = 0;
    u32 SampleCount = 12;
    core::Vec2 Resolution{1280.0f, 720.0f};
    core::Vec2 InverseResolution{1.0f / 1280.0f, 1.0f / 720.0f};
    f32 NearPlane = 0.1f;
    f32 FarPlane = 1000.0f;
    f32 ShutterFraction = 0.5f;
    f32 MaxRadiusPixels = 24.0f;
    u32 FrameIndex = 0;
    f32 SoftDepthExtentM = 0.15f;
    u32 Orthographic = 0;
    f32 Reserved1 = 0.0f;
};
static_assert(sizeof(MotionBlurPushConstants) == 64, "MotionBlurPushConstants must be 64 bytes");

struct ScreenOcclusionPushConstants {
    u32 DepthBindless = 0;
    u32 SourceBindless = 0;
    u32 Flags = 0;
    u32 NoiseFrame = 0;
    core::Vec2 InverseResolution{1.0f / 1280.0f, 1.0f / 720.0f};
    f32 NearPlane = 0.1f;
    f32 FarPlane = 1000.0f;
    f32 HalfSlopeX = 1.0f;
    f32 HalfSlopeY = 1.0f;
    f32 AoRadiusM = 0.75f;
    f32 AoFalloffRange = 0.6f;
    f32 AoPower = 1.6f;
    u32 AoSliceCount = 2;
    u32 AoStepsPerSlice = 4;
    f32 ContactLengthM = 0.0f;
    core::Vec4 SunDirectionView{0.0f, 1.0f, 0.0f, 0.0f};
    core::Vec2 JitterNdc{0.0f, 0.0f};
    f32 ContactThicknessM = 0.02f;
    f32 ContactThicknessPerM = 0.008f;
    u32 ContactStepCount = 24;
    u32 Orthographic = 0;
    f32 HalfOffsetX = 0.0f;
    f32 HalfOffsetY = 0.0f;
};
static_assert(sizeof(ScreenOcclusionPushConstants) == 112, "ScreenOcclusionPushConstants must be 112 bytes");
inline constexpr u32 ScreenOcclusionFlagAo = 1u;
inline constexpr u32 ScreenOcclusionFlagContact = 2u;

struct ScreenReflectionPushConstants {
    u32 GlobalsBindless = 0;
    u32 DepthBindless = 0;
    u32 NormalRoughnessBindless = 0;
    u32 HistoryBindless = 0;
    u32 SourceBindless = 0;
    u32 StepCount = 32;
    u32 NoiseFrame = 0;
    f32 MaxRoughness = 0.5f;
    core::Vec2 DepthInverseResolution{1.0f / 1280.0f, 1.0f / 720.0f};
    core::Vec2 OutputInverseResolution{1.0f / 640.0f, 1.0f / 360.0f};
    f32 NearPlane = 0.1f;
    f32 FarPlane = 1000.0f;
    f32 HalfSlopeX = 1.0f;
    f32 HalfSlopeY = 1.0f;
    f32 MaxDistanceM = 30.0f;
    f32 ThicknessM = 0.15f;
    core::Vec2 JitterNdc{0.0f, 0.0f};
    core::Vec4 CameraOriginDelta{0.0f, 0.0f, 0.0f, 0.0f};
    u32 RefineStepCount = 5;
    f32 ScreenEdgeFade = 0.08f;
    f32 ThicknessPerM = 0.02f;
    u32 Orthographic = 0;
    f32 HalfOffsetX = 0.0f;
    f32 HalfOffsetY = 0.0f;
    u32 RecentBindless = rhi::Device::InvalidBindlessIndex;
    u32 HitDistanceBindless = rhi::Device::InvalidBindlessIndex;
};
static_assert(sizeof(ScreenReflectionPushConstants) == 128, "ScreenReflectionPushConstants must be 128 bytes");

struct BloomPushConstants {
    u32 SourceTextureBindless = 0;
    u32 AddTextureBindless = rhi::Device::InvalidBindlessIndex;
    u32 ExposureBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 Mode = 0;
    core::Vec2 SourceTexelSize{1.0f / 640.0f, 1.0f / 360.0f};
    f32 Threshold = 1.0f;
    f32 SoftKnee = 0.5f;
    f32 Scatter = 0.7f;
    f32 Reserved0 = 0.0f;
    f32 Reserved1 = 0.0f;
    f32 Reserved2 = 0.0f;
};
static_assert(sizeof(BloomPushConstants) == 48, "BloomPushConstants must be 48 bytes");

struct ParticleRefractionPushConstants {
    u32 HdrTextureBindless = 0;
    u32 ShiftTextureBindless = 0;
    core::Vec2 AspectScale{1.0f, 1.0f};
};
static_assert(sizeof(ParticleRefractionPushConstants) == 16, "ParticleRefractionPushConstants must be 16 bytes");

struct FxaaPushConstants {
    u32 SourceTextureBindless = 0;
    u32 Enabled = 1;
    core::Vec2 InverseResolution{1.0f / 1280.0f, 1.0f / 720.0f};
};

struct OverlayPushConstants {
    core::Vec2 Scale{1.0f, 1.0f};
    core::Vec2 Translate{-1.0f, -1.0f};
    core::Vec4 CornerRadii{0.0f};
    core::Vec2 RectMin{0.0f, 0.0f};
    core::Vec2 RectSize{0.0f, 0.0f};
    core::Vec2 GradientDirection{0.0f, 0.0f};
    u32 BindlessTextureIndex = rhi::Device::InvalidBindlessIndex;
    u32 ShapeKind = 0;
    f32 BorderWidth = 0.0f;
    u32 BorderColorRgba8 = 0;
    u32 GradientEndColorRgba8 = 0;
    f32 RectRotationRadians = 0.0f;
    u32 ChromaBlueTextureIndex = rhi::Device::InvalidBindlessIndex;
    u32 ChromaRedTextureIndex = rhi::Device::InvalidBindlessIndex;
};
static_assert(sizeof(OverlayPushConstants) == 88, "OverlayPushConstants must match Overlay2D.slang");

struct SelectionOutlinePushConstants {
    core::Mat4 Mvp{1.0f};
    core::Vec4 OutlineColor{1.0f, 0.58f, 0.10f, 0.95f};
    core::Vec2 InverseResolution{1.0f / 1280.0f, 1.0f / 720.0f};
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

}  // namespace plana::render
