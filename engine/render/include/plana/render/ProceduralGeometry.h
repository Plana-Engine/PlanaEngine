#pragma once

#include <array>
#include <optional>
#include <string_view>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/render/RenderScene.h"

namespace plana::render {

struct StaticMeshVertex {
    core::Vec3 Position{};
    core::Vec3 Normal{};
    core::Vec3 Color{};
    core::Vec2 Uv{};
};

struct MeshSlice {
    u32 FirstIndex = 0;
    u32 IndexCount = 0;
    i32 VertexOffset = 0;
};

struct ProceduralGeometryAtlas {
    std::vector<StaticMeshVertex> Vertices;
    std::vector<u32> Indices;
    std::array<MeshSlice, 4> Slices{};

    [[nodiscard]] const MeshSlice& GetSlice(RenderMeshKind Kind) const noexcept {
        const auto Index = static_cast<usize>(Kind);
        return Slices[Index < Slices.size() ? Index : 0];
    }
};

[[nodiscard]] ProceduralGeometryAtlas BuildProceduralGeometryAtlas();

// Built-in engine assets. They are keys, not files: StaticMeshComponent::MeshAssetPath names a primitive
// drawn from the procedural geometry atlas, and the checker key names the renderer's default checkerboard
// material. A primitive with no material override uses the default solid material.
inline constexpr std::string_view BuiltinBoxMeshPath = "engine://primitives/box";
inline constexpr std::string_view BuiltinSphereMeshPath = "engine://primitives/sphere";
inline constexpr std::string_view BuiltinPlaneMeshPath = "engine://primitives/plane";
inline constexpr std::string_view BuiltinCheckerMaterialPath = "engine://materials/checker";

// Primitive kind for a built-in mesh key; nullopt for any other mesh path.
[[nodiscard]] std::optional<RenderMeshKind> FindBuiltinMesh(std::string_view MeshAssetPath) noexcept;

}  // namespace plana::render
