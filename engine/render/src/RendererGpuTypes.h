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

static_assert(sizeof(RenderToneCurveSettings) == 68, "ToneCurveSettings in ToneCurves.slang must mirror this struct");

}  // namespace plana::render
