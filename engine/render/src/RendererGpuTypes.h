#pragma once

// GPU-side structs shared by the Renderer and its pipeline recipes (RendererPipelines.cpp). Each mirrors a
// Slang struct byte for byte; the static_asserts pin the sizes the shaders expect.

#include <array>

#include "plana/asset/AssetFormat.h"
#include "plana/core/EngineRates.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"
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

// Matches `GpuInstanceData` in `PbrCommon.slang` (272 bytes).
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
};
static_assert(sizeof(GpuInstanceData) == 272, "GpuInstanceData must be 272 bytes");

// Instance bits 1..3 are asset::MeshVertexFlags bits 0..2 shifted up (see ShaderInterop.h).
static_assert(
    (asset::MeshVertexFlags::HasExtraStream << interop::InstanceVertexFlagsShift) == interop::InstanceFlagHasExtra
);
static_assert((asset::MeshVertexFlags::HasColor0 << interop::InstanceVertexFlagsShift) == interop::InstanceFlagColor0);
static_assert(
    (asset::MeshVertexFlags::HasTextureCoordinate1 << interop::InstanceVertexFlagsShift) == interop::InstanceFlagUv1
);

// Stencil reference written by the prepass on pixels where hair is the front-most opaque surface.
constexpr u8 StencilRefHair = 1u;

// Thin normal / roughness target of the prepass (rgb = world normal, a = roughness) and the screen-space reflection
// targets (rgb = reflected radiance, a = confidence).
inline constexpr rhi::Format PrepassNormalRoughnessFormat = rhi::Format::RGBA16Float;
inline constexpr rhi::Format ScreenReflectionFormat = rhi::Format::RGBA16Float;

// Matches `GpuSceneGlobals` in `PbrCommon.slang` (1184 bytes).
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
    // RG16F screen-space occlusion (ScreenOcclusion.slang): r = AO visibility, g = sun contact shadow visibility,
    // sampled at the pixel's own screen position. Invalid = both off.
    u32 ScreenOcclusionBindless = rhi::Device::InvalidBindlessIndex;

    // Camera + Toon look block (304 bytes).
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

    // Clustered local lights block (48 bytes). LocalLightCount == 0 skips every local light code path.
    u32 LocalLightBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 ClusterGridBindless = rhi::Device::InvalidBindlessIndex;
    u32 ClusterLightIndexBindless = rhi::Device::InvalidBindlessIndex;
    u32 LocalLightCount = 0;
    u32 ClusterTilesX = 1;
    u32 ClusterTilesY = 1;
    u32 ClusterSlices = 1;
    u32 ToonKeyLightIndex = 0xFFFFFFFFu;
    core::Vec4 ClusterZParams{0.0f, 0.0f, 0.0f, 0.0f};

    // Spot light shadow atlas block (16 bytes).
    u32 LocalShadowBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 LocalShadowAtlasBindless = rhi::Device::InvalidBindlessIndex;
    u32 LocalShadowCount = 0;
    f32 LocalShadowAtlasTexel = 0.0f;

    // Toon character indirect-light + self-shadow block (32 bytes).
    core::Vec4 ToonIndirectParams{0.35f, 1.0f, 0.45f, 0.6f};
    core::Vec4 ToonIndirectRangeAndSelfShadow{0.6f, 1.25f, 0.5f, 0.0f};

    // Toon light limit + rim direction block (16 bytes).
    core::Vec4 ToonLightLimitParams{1.0f, 1.0f, 0.0f, 0.0f};

    // Reflection probe block (16 bytes). ReflectionProbeCount == 0 = the sky IBL lights everything.
    u32 ReflectionProbeBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 ReflectionProbeCount = 0;
    // RGBA16F screen-space reflections (ScreenReflections.slang): rgb = reflected radiance, a = confidence, sampled
    // at the pixel's own screen position. Invalid = off this frame.
    u32 ScreenReflectionBindless = rhi::Device::InvalidBindlessIndex;
    u32 ReflectionProbeReserved1 = 0;
    // xyz = camera-relative eye position for view vectors: the origin for the main camera, the probe center while
    // a reflection probe is captured.
    core::Vec4 ShadingEyePosition{0.0f, 0.0f, 0.0f, 0.0f};

    // Volumetric fog block (16 bytes): read by transparent surfaces and particles drawn after the fog apply pass.
    u32 FogParamsBindless = rhi::Device::InvalidBindlessIndex;
    u32 FogIntegratedBindless = rhi::Device::InvalidBindlessIndex;
    u32 FogReserved0 = 0;
    u32 FogReserved1 = 0;

    // Clustered decals block (16 bytes): binned into the local light cluster grid. DecalCount == 0 skips decals.
    u32 DecalBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 DecalClusterGridBindless = rhi::Device::InvalidBindlessIndex;
    u32 DecalClusterIndexBindless = rhi::Device::InvalidBindlessIndex;
    u32 DecalCount = 0;

    // Realtime probe GI block (32 bytes, ProbeGi.slang). GiVolumeCount == 0 = the sky IBL and reflection probes light
    // diffuse surfaces.
    u32 GiVolumeBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 GiVolumeCount = 0;
    u32 GiIrradianceBindless = rhi::Device::InvalidBindlessIndex;
    u32 GiDistanceBindless = rhi::Device::InvalidBindlessIndex;
    u32 GiProbeStateBindless = rhi::Device::InvalidBindlessIndex;
    u32 GiReserved0 = 0;
    u32 GiReserved1 = 0;
    u32 GiReserved2 = 0;
};
static_assert(sizeof(GpuSceneGlobals) == 1184, "GpuSceneGlobals must be 1184 bytes");

// Matches `GpuGiVolume` in `PbrCommon.slang` (48 bytes).
struct GpuGiVolume {
    // xyz = camera-relative position of probe (0, 0, 0).
    core::Vec4 Origin{0.0f, 0.0f, 0.0f, 0.0f};
    // xyz = distance between neighboring probes along each axis in meters.
    core::Vec4 Spacing{1.0f, 1.0f, 1.0f, 0.0f};
    // Probes per axis, then the index of probe (0, 0, 0) in the probe buffers.
    std::array<u32, 4> CountsAndFirst{2u, 2u, 2u, 0u};
};
static_assert(sizeof(GpuGiVolume) == 48, "GpuGiVolume must be 48 bytes");

// Matches `GpuGiInstance` in `ProbeGiTrace.slang` (48 bytes): what a GI ray reads about the instance it hit (the
// acceleration structure instance's custom index).
struct GpuGiInstance {
    u32 FirstIndex = 0;
    i32 BaseVertex = 0;
    u32 MaterialIndex = 0;
    // 1 = both faces are surfaces (a GI ray hitting its back is not inside a wall).
    u32 DoubleSided = 0;
    core::Vec4 TintColor{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec2 UvScale{1.0f, 1.0f};
    u32 Reserved0 = 0;
    u32 Reserved1 = 0;
};
static_assert(sizeof(GpuGiInstance) == 48, "GpuGiInstance must be 48 bytes");

// Matches `GiPushConstants` in `ProbeGiTrace.slang` and `ProbeGiUpdate.slang` (64 bytes).
struct GiPushConstants {
    u32 GlobalsBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 RayBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 InstanceBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 VertexBufferBindless = rhi::Device::InvalidBindlessIndex;
    u32 IndexBufferBindless = rhi::Device::InvalidBindlessIndex;
    // Probes re-traced this frame: ProbeCount from FirstProbe on, wrapping at TotalProbes.
    u32 TotalProbes = 0;
    u32 FirstProbe = 0;
    u32 ProbeCount = 0;
    // Rotation of this frame's ray directions (quaternion xyzw), so successive updates cover new directions.
    core::Vec4 RayRotation{0.0f, 0.0f, 0.0f, 1.0f};
    // Share of a probe's old light an update keeps (0 the first time).
    f32 Hysteresis = 0.95f;
    // Only local lights within this many of the scene's lights light what a GI ray hits.
    u32 MaxBounceLights = 0;
    u32 Reserved0 = 0;
    u32 Reserved1 = 0;
};
static_assert(sizeof(GiPushConstants) == 64, "GiPushConstants must be 64 bytes");

// Matches `GpuReflectionProbe` in `PbrCommon.slang` (48 bytes). Positions are camera-relative.
struct GpuReflectionProbe {
    // xyz = box center (= capture point), w = blend distance in meters.
    core::Vec4 CenterAndBlendDistance{0.0f, 0.0f, 0.0f, 1.0f};
    // xyz = box half extents in meters, w = brightness relative to the sky IBL (probe scale / IBL intensity).
    core::Vec4 HalfExtentsAndIntensity{1.0f, 1.0f, 1.0f, 1.0f};
    u32 PrefilteredCubeBindless = rhi::Device::InvalidBindlessIndex;
    u32 IrradianceCubeBindless = rhi::Device::InvalidBindlessIndex;
    u32 Reserved0 = 0;
    u32 Reserved1 = 0;
};
static_assert(sizeof(GpuReflectionProbe) == 48, "GpuReflectionProbe must be 48 bytes");

// Matches `ReflectionProbeCapturePushConstants` in `ReflectionProbeCapture.slang`.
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

// Matches `GpuLocalLight` in `PbrCommon.slang` (96 bytes). Positions are camera-relative.
struct GpuLocalLight {
    core::Vec4 PositionAndRange{0.0f, 0.0f, 0.0f, 1.0f};
    // rgb = Color * Intensity, w = type (0 point, 1 spot).
    core::Vec4 RadianceAndType{0.0f, 0.0f, 0.0f, 0.0f};
    // xyz = unit spot direction, w = cos(outer half-angle).
    core::Vec4 DirectionAndCosOuter{0.0f, 0.0f, -1.0f, -1.0f};
    // x = cos(inner half-angle), y = 1 / (cosInner - cosOuter), z = VolumetricScale,
    // w = shadow atlas tile index (GpuLocalShadow), -1 when the light has no tile this frame.
    core::Vec4 SpotParams{1.0f, 1.0f, 1.0f, -1.0f};
    // xyz = unit spot right (the cookie's +U axis), w = cookie bindless texture index + 1 (0 = no cookie).
    core::Vec4 CookieRightAndTexture{1.0f, 0.0f, 0.0f, 0.0f};
    // x = IES profile bindless texture index + 1 (0 = no profile), yzw unused.
    core::Vec4 IesProfile{0.0f, 0.0f, 0.0f, 0.0f};
};
static_assert(sizeof(GpuLocalLight) == 96, "GpuLocalLight must be 96 bytes");

// Matches `GpuDecal` in `PbrCommon.slang` (96 bytes): one projected decal box, camera-relative. A point P lies in the
// box when dot(P - Center, axis) is within [-1, 1] for each scaled axis.
struct GpuDecal {
    // xyz = local +X / half width, w = base color bindless texture index + 1 (0 = none: the decal covers its whole
    // box).
    core::Vec4 RightAndTexture{1.0f, 0.0f, 0.0f, 0.0f};
    // xyz = local +Y / half height.
    core::Vec4 Up{0.0f, 1.0f, 0.0f, 0.0f};
    // xyz = projection direction (local -Z) / half depth.
    core::Vec4 Forward{0.0f, 0.0f, -1.0f, 0.0f};
    // xyz = box center.
    core::Vec4 Center{0.0f, 0.0f, 0.0f, 0.0f};
    // rgb = tint, a = opacity.
    core::Vec4 ColorAndOpacity{1.0f, 1.0f, 1.0f, 1.0f};
    // x = target roughness, y = roughness blend, z = cos(fade start angle), w = cos(fade end angle).
    core::Vec4 Params{0.5f, 0.0f, 0.5f, 0.17f};
};
static_assert(sizeof(GpuDecal) == 96, "GpuDecal must be 96 bytes");

// Matches `GpuLocalShadow` in `PbrCommon.slang` (80 bytes): one spot light shadow atlas tile.
struct GpuLocalShadow {
    core::Mat4 CameraRelativeViewProj{1.0f};
    // xy = tile origin, zw = tile size, in atlas UV.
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

// Matches `GpuOcclusionCullParams` in `OcclusionCulling.slang` (272 bytes, uploaded per frame).
struct GpuOcclusionCullParams {
    std::array<core::Vec4, 6> FrustumPlanes{};
    core::Mat4 ViewProj{1.0f};
    u32 InstanceCount = 0;
    u32 IndirectSliceCapacity = 0;
    u32 DepthPyramidLevelCount = 0;
    u32 Reserved0 = 0;
    core::Vec2 DepthSize{1.0f, 1.0f};
    std::array<u32, 2> DepthPyramidBaseSize{1u, 1u};
    std::array<u32, 4> Slots{};
    std::array<u32, 16> DepthPyramidLevelOffsets{};
};
static_assert(sizeof(GpuOcclusionCullParams) == 272, "GpuOcclusionCullParams must be 272 bytes");

// Matches `OcclusionCullPushConstants` in `OcclusionCulling.slang`.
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

// Matches `DepthPyramidBuildPushConstants` in `OcclusionCulling.slang`.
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
};

// Matches `GpuFogParams` in `Volumetrics.slang`: froxel grid, fog medium and beam list of one frame.
struct GpuFogParams {
    core::Mat4 ViewToCameraRelative{1.0f};
    // Previous frame's unjittered view-projection applied to current camera-relative positions.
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
    // Bits 0..1: render::SpotBeamMethod of the beams. Bit 2: XY sub-tile jitter (with temporal reuse).
    u32 Flags = 0;
    std::array<u32, 64> BeamLightIndices{};
};
static_assert(sizeof(GpuFogParams) == 496, "GpuFogParams must be 496 bytes");

struct VolumetricPushConstants {
    u32 GlobalsBufferBindless = 0;
    u32 FogParamsBindless = 0;
    u32 ScatterCurrentBindless = 0;
    u32 ScatterPreviousBindless = 0;
    u32 IntegratedBindless = 0;
    u32 DepthTextureBindless = 0;
    // This frame's injected froxels before the temporal pass.
    u32 RawBindless = 0;
};

// Matches GpuParticle in Particles.slang (64 bytes). Positions are camera-relative.
struct GpuParticle {
    core::Vec4 PositionAndSize{0.0f, 0.0f, 0.0f, 0.1f};  // xyz = center, w = diameter in meters
    // rgb = pre-exposed radiance (emitted and reflected light), a = opacity
    core::Vec4 RadianceAndOpacity{0.0f, 0.0f, 0.0f, 1.0f};
    // xyz = motion over the stretch time (0 = camera-facing), w = sprite angle (radians)
    core::Vec4 StretchAndRotation{0.0f, 0.0f, 0.0f, 0.0f};
    // bindless texture (ParticleNoTexture = round dot), flipbook columns | rows << 16, frame (float bits), flags
    std::array<u32, 4> Sprite{};
};
static_assert(sizeof(GpuParticle) == 64, "GpuParticle must be 64 bytes");

// Matches GpuParticleRibbonSegment in Particles.slang (112 bytes): the strip between two neighboring particles of a
// ribbon emitter. Positions are camera-relative; a side is the half-width offset across the strip at that end.
struct GpuParticleRibbonSegment {
    core::Vec4 NewerAndCoordinate{0.0f, 0.0f, 0.0f, 0.0f};  // xyz = newer point, w = texture u (its life fraction)
    core::Vec4 OlderAndCoordinate{0.0f, 0.0f, 0.0f, 0.0f};  // xyz = older point, w = texture u
    core::Vec4 NewerSide{0.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 OlderSide{0.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 NewerRadianceAndOpacity{0.0f, 0.0f, 0.0f, 0.0f};  // pre-exposed radiance, a = opacity
    core::Vec4 OlderRadianceAndOpacity{0.0f, 0.0f, 0.0f, 0.0f};
    std::array<u32, 4> Texture{0xFFFFFFFFu, 0u, 0u, 0u};  // bindless texture (ParticleNoTexture = soft strip), flags
};
static_assert(sizeof(GpuParticleRibbonSegment) == 112, "GpuParticleRibbonSegment must be 112 bytes");

// GpuParticleEmitter.Keys[3] and GpuParticle.Sprite[3] bits (keep in sync with ParticleSimulate.slang and
// Particles.slang).
inline constexpr u32 ParticleFlagLit = 1u;
inline constexpr u32 ParticleFlagAdditive = 2u;
// The emitter draws one ribbon through its particles (GpuParticleRibbonSegment) instead of sprites.
inline constexpr u32 ParticleFlagRibbon = 4u;
// Each particle is an opaque mesh instance written by MeshUpdateMain (GpuParticleEmitter.MeshInstances).
inline constexpr u32 ParticleFlagMesh = 8u;
// Set in the draw index of a sort pair that names a ribbon segment (ParticleRibbonSegments) instead of a sprite.
inline constexpr u32 ParticleRibbonDrawBit = 0x80000000u;
// GpuParticleEmitter.Texture[0] of an untextured emitter.
inline constexpr u32 ParticleNoTexture = 0xFFFFFFFFu;

// Matches GpuParticleEmitter in ParticleSimulate.slang (480 bytes): one RenderParticleEmitter of this frame.
struct GpuParticleEmitter {
    core::Vec4 AnchorAndDrag{0.0f, 0.0f, 0.0f, 0.0f};  // xyz = slot anchor relative to the camera, w = drag per second
    core::Vec4 SpawnOffsetAndRadius{0.0f, 0.0f, 0.0f, 0.0f};  // xyz = spawn origin - anchor, w = sphere radius (m)
    core::Vec4 AxisAndConeAngle{0.0f, 0.0f, -1.0f, 0.0f};  // xyz = unit axis, w = cone half-angle (radians)
    core::Vec4 SpeedAndLifetime{0.0f, 0.0f, 1.0f, 1.0f};  // speed min/max (m/s), lifetime min/max (s)
    // size min/max (m), pre-exposed emissive scale, velocity stretch (s)
    core::Vec4 SizeAndEmissive{0.1f, 0.1f, 0.0f, 0.0f};
    core::Vec4 ColorMin{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec4 ColorMax{1.0f, 1.0f, 1.0f, 1.0f};
    core::Vec4 Acceleration{0.0f, 0.0f, 0.0f, 0.0f};  // xyz = m/s^2
    std::array<u32, 4> Slots{};  // slot offset, capacity, first spawn slot, spawn count
    std::array<u32, 4> Keys{};  // spawn seed, size key count, color key count, ParticleFlag* bits
    std::array<core::Vec4, 4> SizeKeys{};  // (life fraction, scale) pairs, two per Vec4
    std::array<core::Vec4, 2> ColorKeyLifeFractions{};
    std::array<core::Vec4, 8> ColorKeys{};
    core::Vec4 Rotation{0.0f, 0.0f, 0.0f, 0.0f};  // angle min/max (radians), turn rate min/max (radians per second)
    // x = flipbook frames per second (0 = once over the lifetime), y = 1 for a random start frame
    core::Vec4 Flipbook{0.0f, 0.0f, 0.0f, 0.0f};
    std::array<u32, 4> Texture{ParticleNoTexture, 1u, 1u, 0u};  // bindless texture, flipbook columns, rows, draw run
    // xyz = spawn origin of the last frame that spawned, relative to the anchor (a ribbon spreads this frame's spawns
    // from there to SpawnOffsetAndRadius.xyz)
    core::Vec4 PreviousSpawnOffset{0.0f, 0.0f, 0.0f, 0.0f};
    // Depth buffer collision: bounce, friction, lifetime loss, surface thickness (m); thickness 0 = no collision
    core::Vec4 DepthCollision{0.0f, 0.0f, 0.0f, 0.0f};
    // Mesh emitter: first instance in this frame's instance buffer, instances per particle (its submeshes; 0 = none)
    std::array<u32, 4> MeshInstances{};
};
static_assert(sizeof(GpuParticleEmitter) == 480, "GpuParticleEmitter must be 480 bytes");

// Matches GpuParticleState in ParticleSimulate.slang (48 bytes): one particle slot (all zeros = dead).
struct GpuParticleState {
    core::Vec4 OffsetAndAge{0.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 VelocityAndLifetime{0.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 SizeBlendAndRotation{0.0f, 0.0f, 0.0f, 0.0f};  // size at spawn (m), color blend, angle, turn rate
};
static_assert(sizeof(GpuParticleState) == 48, "GpuParticleState must be 48 bytes");

// Matches ParticleSimulatePushConstants in ParticleSimulate.slang.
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
    // Scene globals for the light on lit particles.
    u32 GlobalsBufferBindless = 0;
    // Draw runs of this frame's emitters (TransparentOrder.h).
    u32 RunCount = 0;
    // Ribbon segments, indexed like the sprites (InvalidBindlessIndex while no emitter is a ribbon).
    u32 RibbonBufferBindless = 0xFFFFFFFFu;
    // Scene depth that DepthCollision emitters bounce off.
    u32 DepthTextureBindless = 0;
    // This frame's scene instances (mesh particles write theirs).
    u32 InstanceBufferBindless = 0xFFFFFFFFu;
    // 1 = the mesh emitter pass before culling, 0 = the sprite and ribbon pass after the opaque passes.
    u32 MeshPass = 0;
    // The camera's move since the last frame (current origin relative to the previous one), split so the struct
    // stays tightly packed.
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
    // Stats words of this draw run: its sprite count and its first sorted pair.
    u32 RunCountWord = 0;
    u32 RunFirstWord = 0;
    core::Vec4 CameraRight{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec4 CameraUp{0.0f, 1.0f, 0.0f, 0.0f};
    core::Vec4 CameraForward{0.0f, 0.0f, -1.0f, 0.0f};
    // Ribbon segments (ParticleSimulatePushConstants::RibbonBufferBindless).
    u32 RibbonBufferBindless = 0xFFFFFFFFu;
};
static_assert(sizeof(ParticlePushConstants) == 84, "ParticlePushConstants must be 84 bytes");

struct TaaPushConstants {
    u32 CurrentHdrBindless = 0;
    u32 PreviousHistoryBindless = 0;
    u32 VelocityBindless = 0;
    u32 ResetHistory = 0;
    core::Vec2 InverseResolution{1.0f / 1280.0f, 1.0f / 720.0f};
    f32 BlendFactor = 0.10f;
    // Particle coverage of this frame (Particles.slang output 1); InvalidBindlessIndex = none.
    u32 ReactiveBindless = 0xFFFFFFFFu;
};

struct ToneMapPushConstants {
    u32 HdrTextureBindless = 0;
    u32 ExposureBufferBindless = 0;
    u32 ToneMapOperator = 0;
    u32 UseExposureBuffer = 1;
    f32 ManualExposureScale = 1.0f;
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
};
static_assert(sizeof(ToneMapPushConstants) == 112, "ToneMapPushConstants must be 112 bytes");

// Matches `DofPushConstants` in `DepthOfField.slang`.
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

// Matches `MotionBlurPushConstants` in `MotionBlur.slang`.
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
    f32 MaxBlurRadiusPixels = 24.0f;
    u32 FrameIndex = 0;
    f32 Reserved0 = 0.0f;
    f32 Reserved1 = 0.0f;
    f32 Reserved2 = 0.0f;
};
static_assert(sizeof(MotionBlurPushConstants) == 64, "MotionBlurPushConstants must be 64 bytes");

// Matches `ScreenOcclusionPushConstants` in `ScreenOcclusion.slang`.
struct ScreenOcclusionPushConstants {
    u32 DepthBindless = 0;
    u32 SourceBindless = 0;
    u32 Flags = 0;
    u32 NoiseFrame = 0;
    core::Vec2 InverseResolution{1.0f / 1280.0f, 1.0f / 720.0f};
    f32 NearPlane = 0.1f;
    f32 FarPlane = 1000.0f;
    f32 HalfFovSlopeX = 1.0f;
    f32 HalfFovSlopeY = 1.0f;
    f32 AoRadiusM = 0.75f;
    f32 AoFalloffRange = 0.6f;
    f32 AoPower = 1.6f;
    u32 AoSliceCount = 2;
    u32 AoStepsPerSlice = 4;
    f32 ContactLengthM = 0.0f;
    core::Vec4 SunDirectionView{0.0f, 1.0f, 0.0f, 0.0f};
    core::Vec2 JitterNdc{0.0f, 0.0f};
    core::Vec2 Reserved{0.0f, 0.0f};
};
static_assert(sizeof(ScreenOcclusionPushConstants) == 96, "ScreenOcclusionPushConstants must be 96 bytes");
inline constexpr u32 ScreenOcclusionFlagAo = 1u;
inline constexpr u32 ScreenOcclusionFlagContact = 2u;

// Matches `ScreenReflectionPushConstants` in `ScreenReflections.slang`.
struct ScreenReflectionPushConstants {
    u32 GlobalsBindless = 0;
    u32 DepthBindless = 0;
    u32 NormalRoughnessBindless = 0;
    u32 HistoryBindless = 0;
    u32 SourceBindless = 0;
    u32 StepCount = 32;
    u32 NoiseFrame = 0;
    f32 MaxRoughness = 0.5f;
    // Prepass depth and normal targets (full resolution) and the reflection target this pass writes.
    core::Vec2 DepthInverseResolution{1.0f / 1280.0f, 1.0f / 720.0f};
    core::Vec2 OutputInverseResolution{1.0f / 640.0f, 1.0f / 360.0f};
    f32 NearPlane = 0.1f;
    f32 FarPlane = 1000.0f;
    f32 HalfFovSlopeX = 1.0f;
    f32 HalfFovSlopeY = 1.0f;
    f32 MaxDistanceM = 30.0f;
    f32 ThicknessM = 0.15f;
    core::Vec2 JitterNdc{0.0f, 0.0f};
    // xyz = this frame's camera origin minus last frame's (meters), to reproject hits into the TAA history.
    core::Vec4 CameraOriginDelta{0.0f, 0.0f, 0.0f, 0.0f};
};
static_assert(sizeof(ScreenReflectionPushConstants) == 96, "ScreenReflectionPushConstants must be 96 bytes");

// Matches `BloomPushConstants` in `Bloom.slang`.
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

struct FxaaPushConstants {
    u32 SourceTextureBindless = 0;
    u32 Enabled = 1;
    core::Vec2 InverseResolution{1.0f / 1280.0f, 1.0f / 720.0f};
};

// Overlay2D.slang push constants: one core::UiDrawCommand (its shape kind and core::UiRect) per draw.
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
    // UiRect::Rotation: the shader turns pixels back by it to measure the rectangle.
    f32 RectRotationRadians = 0.0f;
};
static_assert(sizeof(OverlayPushConstants) == 80, "OverlayPushConstants must match Overlay2D.slang");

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
