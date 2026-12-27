#pragma once

#include "../shaders/GpuTypes.slang"
#include "plana/asset/AssetFormat.h"
#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/core/UiDrawList.h"
#include "plana/render/RenderSettings.h"
#include "plana/rhi/Device.h"

namespace plana::render {

inline constexpr u32 InstanceVertexFlagsShift = 1u;
inline constexpr u32 InstanceVertexFlagsMask = 7u;

inline constexpr u32 IndirectBucketShadowCascade0 = 0u;
inline constexpr u32 ShadowCascadeViewCount = 4u;
inline constexpr u32 IndirectBucketMain0 = IndirectBucketShadowCascade0 + ShadowCascadeViewCount;
inline constexpr u32 MainBucketCount = 8u;
inline constexpr u32 IndirectBucketOutline = IndirectBucketMain0 + MainBucketCount;
inline constexpr u32 IndirectBucketHairStencil = IndirectBucketOutline + 1u;
inline constexpr u32 IndirectBucketLocalShadow0 = IndirectBucketHairStencil + 1u;
inline constexpr u32 LocalShadowViewCount = 32u;
inline constexpr u32 IndirectBucketProbeFace0 = IndirectBucketLocalShadow0 + LocalShadowViewCount;
inline constexpr u32 ProbeFaceViewCount = 6u;
inline constexpr u32 IndirectBucketMainLate0 = IndirectBucketProbeFace0 + ProbeFaceViewCount;
inline constexpr u32 IndirectBucketFragmentCascade0 = IndirectBucketMainLate0 + MainBucketCount;
inline constexpr u32 IndirectBucketFragmentLocalShadow0 = IndirectBucketFragmentCascade0 + ShadowCascadeViewCount;
inline constexpr u32 IndirectBucketSkyCover = IndirectBucketFragmentLocalShadow0 + LocalShadowViewCount;
inline constexpr u32 IndirectBucketFragmentSkyCover = IndirectBucketSkyCover + 1u;
inline constexpr u32 IndirectBucketCount = IndirectBucketFragmentSkyCover + 1u;

struct DebugLineGpuVertex {
    core::Vec3 Position{};
    core::Vec4 Color{};
};

static_assert((asset::MeshVertexFlags::HasExtraStream << InstanceVertexFlagsShift) == InstanceFlagHasExtra);
static_assert((asset::MeshVertexFlags::HasColor0 << InstanceVertexFlagsShift) == InstanceFlagColor0);
static_assert((asset::MeshVertexFlags::HasTextureCoordinate1 << InstanceVertexFlagsShift) == InstanceFlagUv1);

static_assert(InvalidBindlessIndex == rhi::Device::InvalidBindlessIndex);
static_assert(WorldPatternPeriodM % CheckerSquaresPerUv == 0u, "the world grid's checker tile must divide the period");

// Modules below the renderer own these; the shaders must read the same numbers.
static_assert(ShadingModelLitPbr == static_cast<u32>(asset::ShadingModelId::LitPbr));
static_assert(ShadingModelUnlit == static_cast<u32>(asset::ShadingModelId::Unlit));
static_assert(ShadingModelToon == static_cast<u32>(asset::ShadingModelId::Toon));
static_assert(PartRoleNone == static_cast<u32>(asset::MaterialPartRole::None));
static_assert(PartRoleFace == static_cast<u32>(asset::MaterialPartRole::Face));
static_assert(PartRoleSkin == static_cast<u32>(asset::MaterialPartRole::Skin));
static_assert(PartRoleHair == static_cast<u32>(asset::MaterialPartRole::Hair));
static_assert(PartRoleEye == static_cast<u32>(asset::MaterialPartRole::Eye));
static_assert(PartRoleBrow == static_cast<u32>(asset::MaterialPartRole::Brow));
static_assert(PartRoleCloth == static_cast<u32>(asset::MaterialPartRole::Cloth));
static_assert(PartRoleMetal == static_cast<u32>(asset::MaterialPartRole::Metal));
static_assert(ToonFlagDisableOutline == asset::MaterialToonFlags::DisableOutline);
static_assert(ToonFlagHasShadeColor == asset::MaterialToonFlags::HasShadeColor);
static_assert(ToonFlagDisableSeeThrough == asset::MaterialToonFlags::DisableSeeThrough);
static_assert(ToonFlagEyeParallax == asset::MaterialToonFlags::EyeParallax);
static_assert(ToonFlagFabricSheen == asset::MaterialToonFlags::FabricSheen);
static_assert(ToonFlagFaceFeatureMap == asset::MaterialToonFlags::FaceFeatureMap);
static_assert(ToonFlagPaintedEyeHighlights == asset::MaterialToonFlags::PaintedEyeHighlights);
static_assert(ShapeKindRect == static_cast<u32>(core::UiShapeKind::Rect));
static_assert(ShapeKindSdfText == static_cast<u32>(core::UiShapeKind::SdfText));
static_assert(ShapeKindVideoRect == static_cast<u32>(core::UiShapeKind::VideoRect));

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

static_assert(sizeof(RenderToneCurveSettings) == 68, "ToneCurveSettings in ToneCurves.slang must mirror this struct");

}  // namespace plana::render
