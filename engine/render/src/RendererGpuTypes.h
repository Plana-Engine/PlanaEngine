#pragma once

#include "../shaders/GpuTypes.slang"
#include "plana/asset/AssetFormat.h"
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

static_assert(sizeof(GpuActiveMorphChannel) == 16, "GpuActiveMorphChannel must be 16 bytes");
static_assert(sizeof(GpuInstanceData) == 276, "GpuInstanceData must be 276 bytes");

static_assert(
    (asset::MeshVertexFlags::HasExtraStream << interop::InstanceVertexFlagsShift) == interop::InstanceFlagHasExtra
);
static_assert((asset::MeshVertexFlags::HasColor0 << interop::InstanceVertexFlagsShift) == interop::InstanceFlagColor0);
static_assert(
    (asset::MeshVertexFlags::HasTextureCoordinate1 << interop::InstanceVertexFlagsShift) == interop::InstanceFlagUv1
);

static_assert(InvalidBindlessIndex == rhi::Device::InvalidBindlessIndex);

constexpr u8 StencilRefHair = 1u;

inline constexpr rhi::Format PrepassNormalRoughnessFormat = rhi::Format::RGBA16Float;
inline constexpr rhi::Format WaterRippleFormat = rhi::Format::RGBA16Float;
// Caster maps hold a character id in one 8-bit channel; zero means no character.
inline constexpr rhi::Format CasterMapFormat = rhi::Format::R8Unorm;
inline constexpr u32 MaxShadowCharacterId = 255u;
inline constexpr rhi::Format GiIrradianceAtlasFormat = rhi::Format::RGBA16Float;
inline constexpr rhi::Format GiDistanceAtlasFormat = rhi::Format::RG16Float;
inline constexpr rhi::Format ScreenReflectionFormat = rhi::Format::RGBA16Float;
inline constexpr rhi::Format ScreenReflectionHitDistanceFormat = rhi::Format::R16Float;

inline constexpr std::array<u32, 3> LocalExposureGridSize{
    LocalExposureTilesX,
    LocalExposureTilesY,
    LocalExposureSlices
};
inline constexpr usize LocalExposureGridCells =
    static_cast<usize>(LocalExposureGridSize[0]) * LocalExposureGridSize[1] * (LocalExposureGridSize[2] + 1);

static_assert(sizeof(GpuSceneGlobals) == 1368, "GpuSceneGlobals must be 1368 bytes");
static_assert(sizeof(GpuMaterialData) == 208, "GpuMaterialData must be 208 bytes");
static_assert(sizeof(GpuDeformedVertex) == 16, "GpuDeformedVertex must be 16 bytes");
static_assert(sizeof(DeformPushConstants) == 84, "DeformPushConstants must be 84 bytes");
static_assert(sizeof(GpuGiVolume) == 48, "GpuGiVolume must be 48 bytes");
static_assert(sizeof(GiPushConstants) == 52, "GiPushConstants must be 52 bytes");
static_assert(sizeof(GpuReflectionProbe) == 48, "GpuReflectionProbe must be 48 bytes");
static_assert(
    sizeof(ReflectionProbeCapturePushConstants) == 80,
    "ReflectionProbeCapturePushConstants must be 80 bytes"
);
static_assert(sizeof(GpuLocalLight) == 112, "GpuLocalLight must be 112 bytes");
static_assert(sizeof(GpuDecal) == 96, "GpuDecal must be 96 bytes");
static_assert(sizeof(GpuLocalShadow) == 80, "GpuLocalShadow must be 80 bytes");
static_assert(sizeof(CullPushConstants) == 128, "CullPushConstants must be 128 bytes");
static_assert(sizeof(GpuOcclusionCullParams) == 272, "GpuOcclusionCullParams must be 272 bytes");
static_assert(sizeof(OcclusionCullPushConstants) == 32, "OcclusionCullPushConstants must be 32 bytes");
static_assert(sizeof(DepthPyramidBuildPushConstants) == 48, "DepthPyramidBuildPushConstants must be 48 bytes");
static_assert(sizeof(ShadowPushConstants) == 80, "ShadowPushConstants must be 80 bytes");
static_assert(sizeof(IblBakePushConstants) == 100, "IblBakePushConstants must be 100 bytes");
static_assert(sizeof(SkyAtmospherePushConstants) == 92, "SkyAtmospherePushConstants must be 92 bytes");
static_assert(sizeof(PbrPushConstants) == 32, "PbrPushConstants must be 32 bytes");
static_assert(sizeof(GpuFogParams) == 512, "GpuFogParams must be 512 bytes");
static_assert(sizeof(GpuParticle) == 112, "GpuParticle must be 112 bytes");
static_assert(sizeof(GpuParticlePuff) == 48, "GpuParticlePuff must be 48 bytes");
static_assert(sizeof(GpuParticleRibbonSegment) == 112, "GpuParticleRibbonSegment must be 112 bytes");

static_assert(sizeof(GpuParticleEmitter) == 640, "GpuParticleEmitter must be 640 bytes");
static_assert(sizeof(GpuParticleSpawn) == 64, "GpuParticleSpawn must be 64 bytes");
static_assert(sizeof(GpuParticleState) == 48, "GpuParticleState must be 48 bytes");
static_assert(sizeof(ParticleSimulatePushConstants) == 100, "ParticleSimulatePushConstants must be 100 bytes");
static_assert(sizeof(ParticlePushConstants) == 88, "ParticlePushConstants must be 88 bytes");
static_assert(sizeof(RenderToneCurveSettings) == 68, "ToneCurveSettings in ToneMap.slang must mirror this struct");
static_assert(sizeof(LocalExposurePushConstants) == 36, "LocalExposurePushConstants must be 36 bytes");
static_assert(sizeof(ToneMapPushConstants) == 128, "ToneMapPushConstants must be 128 bytes");
static_assert(sizeof(DofPushConstants) == 48, "DofPushConstants must be 48 bytes");
static_assert(sizeof(MotionBlurPushConstants) == 64, "MotionBlurPushConstants must be 64 bytes");
static_assert(sizeof(ScreenOcclusionPushConstants) == 112, "ScreenOcclusionPushConstants must be 112 bytes");
static_assert(sizeof(ScreenReflectionPushConstants) == 128, "ScreenReflectionPushConstants must be 128 bytes");
static_assert(sizeof(SunVisibilityPushConstants) == 60, "SunVisibilityPushConstants must be 60 bytes");
static_assert(sizeof(PanelVisibilityPushConstants) == 68, "PanelVisibilityPushConstants must be 68 bytes");
static_assert(sizeof(GiLookupPushConstants) == 56, "GiLookupPushConstants must be 56 bytes");
static_assert(sizeof(BloomPushConstants) == 48, "BloomPushConstants must be 48 bytes");
static_assert(sizeof(GpuWaterContact) == 48, "GpuWaterContact must be 48 bytes");
static_assert(sizeof(WaterRipplesPushConstants) == 32, "WaterRipplesPushConstants must be 32 bytes");
static_assert(sizeof(ParticleRefractionPushConstants) == 16, "ParticleRefractionPushConstants must be 16 bytes");
static_assert(sizeof(OverlayPushConstants) == 100, "OverlayPushConstants must match Overlay2D.slang");
static_assert(
    sizeof(SelectionOutlinePushConstants) == 112,
    "SelectionOutlinePushConstants must fit within 128-byte push constant limit"
);

}  // namespace plana::render
