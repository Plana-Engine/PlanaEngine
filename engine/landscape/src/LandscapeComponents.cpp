#include "plana/landscape/LandscapeComponents.h"

#include <utility>

#include "plana/core/JsonObjectReader.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::landscape {

const core::TypeDescriptor& GroundCoverComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<GroundCoverComponent>(
            "Grass, flowers and pebbles: repeats the entity's Mesh over an area around it, on the terrain if there is "
            "one. For what nobody bumps into; trees, rocks and anything placed on purpose are entities of their own"
        )
            .Requires<world::MeshComponent>()
            .Field("SizeM", &GroundCoverComponent::SizeM)
            .Describe("Size of the area along the entity's X and Z, in meters")
            .AtLeast(0.0)
            .Field("SpacingM", &GroundCoverComponent::SpacingM)
            .Describe("Distance between neighboring copies on average; an area gets at most 1,000,000 copies")
            .AtLeast(0.01)
            .Field("Seed", &GroundCoverComponent::Seed)
            .Describe("Another number gives other places")
            .Field("MinScale", &GroundCoverComponent::MinScale)
            .Describe("Size of the smallest copies relative to the mesh")
            .AtLeast(0.0)
            .Field("MaxScale", &GroundCoverComponent::MaxScale)
            .Describe("Size of the largest copies relative to the mesh")
            .AtLeast(0.0)
            .Field("MaxTiltDeg", &GroundCoverComponent::MaxTiltDeg)
            .Describe("How far a copy may lean from upright")
            .Range(0.0, 90.0)
            .Field("FullDensityDistanceM", &GroundCoverComponent::FullDensityDistanceM)
            .Describe("Up to this distance from the camera every copy is drawn; further away they thin out")
            .AtLeast(0.0)
            .Field("ViewDistanceM", &GroundCoverComponent::ViewDistanceM)
            .Describe("From this distance from the camera on no copy is drawn")
            .AtLeast(0.0)
            .Field("SlopeAlignWeight", &GroundCoverComponent::SlopeAlignWeight)
            .Describe("0: copies stand upright on a slope, 1: at a right angle to it")
            .Range(0.0, 1.0)
            .Field("MaxSlopeDeg", &GroundCoverComponent::MaxSlopeDeg)
            .Describe("Nothing grows where the terrain is steeper")
            .Range(0.0, 90.0)
            .Field("LayerDensityScale", &GroundCoverComponent::LayerDensityScale)
            .Describe("Share of the density on each of the terrain's four layers, 0 to 1")
            .Range(0.0, 1.0)
            .Build();
    return Description;
}

const core::TypeDescriptor& TerrainComponent::DescribeType() {
    static const core::TypeDescriptor Description =
        core::TypeBuilder<TerrainComponent>(
            "The look of hills and plains, centered on the entity. Their form is the terrain of the entity's Collider, "
            "whose shape must be Terrain"
        )
            .Requires<physics::ColliderComponent>()
            .Field("Layers", &TerrainComponent::Layers)
            .Describe(
                "Up to four ground materials, in the order of the red, green, blue and alpha of the terrain's layers "
                "image: [{\"material_asset_path\": ..., \"tile_size_m\": 2}]. The alpha of a base color texture is the "
                "height that decides which material sticks out where two meet"
            )
            .Field("CastShadows", &TerrainComponent::CastShadows)
            .Describe("Hills cast shadows")
            .Build();
    return Description;
}

void RegisterLandscapeTypes(world::World& TargetWorld) {
    TargetWorld.RegisterComponent<GroundCoverComponent>();
    TargetWorld.RegisterComponent<TerrainComponent>();
}

}  // namespace plana::landscape

namespace plana::core {

Json FieldCodec<landscape::TerrainLayer>::ToJson(const landscape::TerrainLayer& Value) {
    return Json{
        {"material_asset_path", FieldCodec<MaterialPath>::ToJson(Value.MaterialAssetPath)},
        {"tile_size_m", Value.TileSizeM},
    };
}

Result<landscape::TerrainLayer> FieldCodec<landscape::TerrainLayer>::FromJson(const Json& Value) {
    if (!Value.IsObject()) {
        return Fail(
            ErrorCode::InvalidData,
            R"(expected a layer such as {"material_asset_path": "game://materials/grass", "tile_size_m": 2})"
        );
    }
    JsonObjectReader Reader(Value, "Terrain layer");
    landscape::TerrainLayer Parsed;
    Reader.ReadRequired("material_asset_path", Parsed.MaterialAssetPath);
    Reader.Read("tile_size_m", Parsed.TileSizeM);
    if (Result<void> Read = Reader.Finish(); !Read) {
        return Fail(std::move(Read).error());
    }
    if (Parsed.TileSizeM < landscape::MinTerrainLayerTileSizeM) {
        return Fail(ErrorCode::InvalidData, "Terrain layer: tile_size_m is above 0");
    }
    return Parsed;
}

}  // namespace plana::core
