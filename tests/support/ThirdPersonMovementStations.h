#pragma once

#include <array>
#include <string_view>

#include "plana/asset/BuiltinPrimitives.h"
#include "plana/core/Math.h"
#include "plana/physics/PhysicsComponents.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::test {

struct MovementStationPiece {
    std::string_view Name;
    core::WorldPosition64 Position;
    core::Vec3 SizeM{1.0f};
    bool IsRamp = false;
    f32 YawDeg = 0.0f;
};

// Ledges, drops and steep ground that the movement tests use and the sample level does not have.
inline constexpr std::array MovementStationPieces{
    MovementStationPiece{.Name = "TallPlatform", .Position = {0.0, 1.2, -12.0}, .SizeM = {3.0f, 2.4f, 4.0f}},
    MovementStationPiece{
        .Name = "StairRamp",
        .Position = {-7.0, 0.6, -10.3485},
        .SizeM = {3.0f, 1.2f, 3.297f},
        .IsRamp = true,
        .YawDeg = 180.0f
    },
    MovementStationPiece{.Name = "Ledge30Cm", .Position = {-23.0, 0.15, -7.0}, .SizeM = {1.6f, 0.3f, 2.0f}},
    MovementStationPiece{.Name = "Ledge45Cm", .Position = {-25.0, 0.225, -7.0}, .SizeM = {1.6f, 0.45f, 2.0f}},
    MovementStationPiece{.Name = "Ledge60Cm", .Position = {-27.0, 0.3, -7.0}, .SizeM = {1.6f, 0.6f, 2.0f}},
    MovementStationPiece{.Name = "Drop3MPlatform", .Position = {-37.0, 1.5, -9.0}, .SizeM = {2.4f, 3.0f, 2.0f}},
    MovementStationPiece{
        .Name = "Steep50DegSlope",
        .Position = {-25.0, 1.0, -12.8391},
        .SizeM = {4.0f, 2.0f, 1.6782f},
        .IsRamp = true
    },
    MovementStationPiece{.Name = "SteepSlopeBlock", .Position = {-25.0, 1.0, -14.6782}, .SizeM = {4.0f, 2.0f, 2.0f}},
};

inline void SpawnMovementStations(world::World& World) {
    for (const MovementStationPiece& Piece : MovementStationPieces) {
        const core::MeshPath Mesh =
            Piece.IsRamp ? core::MeshPath(asset::BuiltinRampMeshPath) : core::MeshPath(asset::BuiltinBoxMeshPath);
        const world::EntityId Entity = World.Spawn(Piece.Name);
        World.AddOrReplace<world::TransformComponent>(
            Entity,
            world::TransformComponent{
                .Position = Piece.Position,
                .Rotation = glm::angleAxis(glm::radians(Piece.YawDeg), core::Axis::Up),
                .Scale = Piece.SizeM,
            }
        );
        World.AddOrReplace<world::MeshComponent>(Entity).MeshAssetPath = Mesh;
        auto& Material = World.AddOrReplace<world::MaterialOverrideComponent>(Entity);
        Material.TintColor = Piece.IsRamp ? core::Vec4{0.22f, 0.5f, 0.92f, 1.0f} : core::Vec4{0.8f, 0.79f, 0.77f, 1.0f};
        auto& Collider = World.AddOrReplace<physics::ColliderComponent>(Entity);
        Collider.Surface = physics::SurfaceType::Concrete;
        if (Piece.IsRamp) {
            Collider.Shape = physics::ColliderShapeKind::ConvexHull;
            Collider.MeshAssetPath = Mesh;
        }
    }
}

}  // namespace plana::test
