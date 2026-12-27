#pragma once

#include <array>
#include <string_view>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"

namespace plana::asset {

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

inline constexpr std::string_view BuiltinCheckerMaterialPath = "engine://materials/checker";
inline constexpr std::string_view BuiltinGridMaterialPath = "engine://materials/grid";

inline constexpr std::array<std::string_view, 2> BuiltinMaterialPaths = {
    BuiltinCheckerMaterialPath,
    BuiltinGridMaterialPath,
};

struct BuiltinPrimitiveVertex {
    core::Vec3 Position{};
    core::Vec3 Normal{};
    core::Vec2 Uv{};
};

struct BuiltinPrimitiveMesh {
    std::vector<BuiltinPrimitiveVertex> Vertices;
    std::vector<u32> Indices;
};

[[nodiscard]] bool IsBuiltinPrimitiveMeshPath(std::string_view MeshAssetPath) noexcept;

// A mesh or material that the engine makes itself: no file has this path.
[[nodiscard]] bool IsBuiltinAssetPath(std::string_view AssetPath) noexcept;

[[nodiscard]] BuiltinPrimitiveMesh BuildBuiltinPrimitiveMesh(std::string_view MeshAssetPath);

}  // namespace plana::asset
