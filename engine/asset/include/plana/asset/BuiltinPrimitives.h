#pragma once

#include <array>
#include <string_view>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::asset {

// Built-in primitive meshes. They are keys, not files: world::MeshComponent::MeshAssetPath names one and the
// renderer draws it from its procedural geometry atlas; ColliderComponent::MeshAssetPath names one for a
// ConvexHull or StaticTriangleMesh shape (the ramp and cone have no analytic collider shape).
//
// Every shape is centered on the origin, +Y up, in meters, and sized like the matching default collider:
//   box       1 x 1 x 1                                   Collider Box, HalfExtents 0.5
//   sphere    diameter 1                                  Collider Sphere, Radius 0.5
//   plane     1 x 1 at y = 0, facing +Y (one-sided)       Collider Box with a thin HalfExtents.y
//   capsule   radius 0.5, 1 m straight part, 2 m tall     Collider Capsule, Radius 0.5, HalfHeight 0.5
//   cylinder  radius 0.5, 1 m tall                        Collider Cylinder, Radius 0.5, HalfHeight 0.5
//   cone      base radius 0.5 at y = -0.5, tip at +0.5    Collider ConvexHull, MeshAssetPath = cone key
//   ramp      1 x 1 x 1 wedge, rising toward -Z (local    Collider ConvexHull, MeshAssetPath = ramp key
//             forward): 45-degree slope at scale 1
inline constexpr std::string_view BuiltinBoxMeshPath = "engine://primitives/box";
inline constexpr std::string_view BuiltinSphereMeshPath = "engine://primitives/sphere";
inline constexpr std::string_view BuiltinPlaneMeshPath = "engine://primitives/plane";
inline constexpr std::string_view BuiltinCapsuleMeshPath = "engine://primitives/capsule";
inline constexpr std::string_view BuiltinCylinderMeshPath = "engine://primitives/cylinder";
inline constexpr std::string_view BuiltinConeMeshPath = "engine://primitives/cone";
inline constexpr std::string_view BuiltinRampMeshPath = "engine://primitives/ramp";

inline constexpr std::array<std::string_view, 7> BuiltinPrimitiveMeshPaths = {
    BuiltinBoxMeshPath,
    BuiltinSphereMeshPath,
    BuiltinPlaneMeshPath,
    BuiltinCapsuleMeshPath,
    BuiltinCylinderMeshPath,
    BuiltinConeMeshPath,
    BuiltinRampMeshPath,
};

struct BuiltinPrimitiveVertex {
    core::Vec3 Position{};
    core::Vec3 Normal{};
    core::Vec2 Uv{};
};

// Triangle list, counter-clockwise seen from outside (cross(P1 - P0, P2 - P0) points along the outward normal).
struct BuiltinPrimitiveMesh {
    std::vector<BuiltinPrimitiveVertex> Vertices;
    std::vector<u32> Indices;
};

[[nodiscard]] bool IsBuiltinPrimitiveMeshPath(std::string_view MeshAssetPath) noexcept;

// Geometry of a built-in primitive key; an empty mesh (no vertices, no indices) for any other path.
[[nodiscard]] BuiltinPrimitiveMesh BuildBuiltinPrimitiveMesh(std::string_view MeshAssetPath);

}  // namespace plana::asset
