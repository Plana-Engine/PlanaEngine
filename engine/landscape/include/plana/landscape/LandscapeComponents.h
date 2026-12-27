#pragma once

#include <vector>

#include "plana/core/Angle.h"
#include "plana/core/AssetPath.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/Types.h"

namespace plana::world {
class World;
}  // namespace plana::world

namespace plana::landscape {

// Fills an area with copies of the entity's Mesh: grass, flowers, pebbles. What can be bumped into is an
// entity of its own instead.
struct GroundCoverComponent {
    core::Vec2 SizeM{10.0f, 10.0f};
    f32 SpacingM = 0.3f;
    u32 Seed = 0;
    f32 MinScale = 0.8f;
    f32 MaxScale = 1.2f;
    core::Degrees MaxTiltDeg{6.0f};
    f32 FullDensityDistanceM = 15.0f;
    f32 ViewDistanceM = 50.0f;
    f32 SlopeAlignWeight = 1.0f;
    core::Degrees MaxSlopeDeg{50.0f};
    core::Vec4 LayerDensityScale{1.0f, 1.0f, 1.0f, 1.0f};

    bool operator==(const GroundCoverComponent&) const = default;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

inline constexpr f32 MinTerrainLayerTileSizeM = 0.01f;

struct TerrainLayer {
    core::MaterialPath MaterialAssetPath;
    // The size of one repeat of the material's pictures.
    f32 TileSizeM = 2.0f;

    bool operator==(const TerrainLayer&) const = default;
};

// The look of the terrain that the entity's Collider has as its shape: what is drawn is always solid.
struct TerrainComponent {
    std::vector<TerrainLayer> Layers;
    bool CastShadows = true;

    bool operator==(const TerrainComponent&) const = default;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

void RegisterLandscapeTypes(world::World& TargetWorld);

}  // namespace plana::landscape

namespace plana::core {

template <>
struct FieldCodec<landscape::TerrainLayer> {
    static constexpr FieldKind Kind = FieldKind::Object;

    [[nodiscard]] static Json ToJson(const landscape::TerrainLayer& Value);
    [[nodiscard]] static Result<landscape::TerrainLayer> FromJson(const Json& Value);
};

}  // namespace plana::core
