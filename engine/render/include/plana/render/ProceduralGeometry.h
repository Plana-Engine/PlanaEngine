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
    std::array<MeshSlice, RenderMeshKindCount> Slices{};

    [[nodiscard]] const MeshSlice& GetSlice(RenderMeshKind Kind) const noexcept {
        const auto Index = static_cast<usize>(Kind);
        return Slices[Index < Slices.size() ? Index : 0];
    }
};

[[nodiscard]] ProceduralGeometryAtlas BuildProceduralGeometryAtlas();

inline constexpr std::string_view BuiltinCheckerMaterialPath = "engine://materials/checker";
// The checker laid out by world position (one square per meter, times the instance's UV scale) instead of the mesh UV,
// so a floor keeps its square size whatever its Transform scale.
inline constexpr std::string_view BuiltinGridMaterialPath = "engine://materials/grid";

[[nodiscard]] std::optional<RenderMeshKind> FindBuiltinMesh(std::string_view MeshAssetPath) noexcept;

}  // namespace plana::render
