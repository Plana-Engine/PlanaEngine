#pragma once

#include <array>
#include <vector>

#include "plana/core/Math.h"
#include "plana/core/Types.h"
#include "plana/render/CameraView.h"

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
        const auto Idx = static_cast<usize>(Kind);
        return Slices[Idx < Slices.size() ? Idx : 0];
    }
};

[[nodiscard]] ProceduralGeometryAtlas BuildProceduralGeometryAtlas();

}  // namespace plana::render
