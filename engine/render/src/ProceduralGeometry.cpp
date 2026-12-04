#include "plana/render/ProceduralGeometry.h"

#include <cmath>

namespace plana::render {

namespace {

void AppendQuadFace(
    std::vector<StaticMeshVertex>& Vertices,
    std::vector<u32>& Indices,
    const core::Vec3& Normal,
    const core::Vec3& Color,
    const core::Vec3& P0,
    const core::Vec3& P1,
    const core::Vec3& P2,
    const core::Vec3& P3
) {
    const auto LocalBase = static_cast<u32>(Vertices.size());
    Vertices.push_back({.Position = P0, .Normal = Normal, .Color = Color, .Uv = {0.0f, 0.0f}});
    Vertices.push_back({.Position = P1, .Normal = Normal, .Color = Color, .Uv = {1.0f, 0.0f}});
    Vertices.push_back({.Position = P2, .Normal = Normal, .Color = Color, .Uv = {1.0f, 1.0f}});
    Vertices.push_back({.Position = P3, .Normal = Normal, .Color = Color, .Uv = {0.0f, 1.0f}});
    Indices.insert(
        Indices.end(),
        {LocalBase + 0, LocalBase + 1, LocalBase + 2, LocalBase + 0, LocalBase + 2, LocalBase + 3}
    );
}

MeshSlice AppendDemoCube(std::vector<StaticMeshVertex>& OutVertices, std::vector<u32>& OutIndices) {
    const auto VertexOffset = static_cast<i32>(OutVertices.size());
    const auto FirstIndex = static_cast<u32>(OutIndices.size());

    std::vector<StaticMeshVertex> LocalVertices;
    std::vector<u32> LocalIndices;
    LocalVertices.reserve(24);
    LocalIndices.reserve(36);

    // Exact golden image reference cube ([-0.8, 0.8] with per-face distinct colors).
    AppendQuadFace(
        LocalVertices,
        LocalIndices,
        {0.0f, 0.0f, 1.0f},
        {0.95f, 0.35f, 0.32f},
        {-0.8f, -0.8f, 0.8f},
        {0.8f, -0.8f, 0.8f},
        {0.8f, 0.8f, 0.8f},
        {-0.8f, 0.8f, 0.8f}
    );
    AppendQuadFace(
        LocalVertices,
        LocalIndices,
        {0.0f, 0.0f, -1.0f},
        {0.22f, 0.78f, 0.85f},
        {0.8f, -0.8f, -0.8f},
        {-0.8f, -0.8f, -0.8f},
        {-0.8f, 0.8f, -0.8f},
        {0.8f, 0.8f, -0.8f}
    );
    AppendQuadFace(
        LocalVertices,
        LocalIndices,
        {1.0f, 0.0f, 0.0f},
        {0.30f, 0.86f, 0.48f},
        {0.8f, -0.8f, 0.8f},
        {0.8f, -0.8f, -0.8f},
        {0.8f, 0.8f, -0.8f},
        {0.8f, 0.8f, 0.8f}
    );
    AppendQuadFace(
        LocalVertices,
        LocalIndices,
        {-1.0f, 0.0f, 0.0f},
        {0.96f, 0.76f, 0.25f},
        {-0.8f, -0.8f, -0.8f},
        {-0.8f, -0.8f, 0.8f},
        {-0.8f, 0.8f, 0.8f},
        {-0.8f, 0.8f, -0.8f}
    );
    AppendQuadFace(
        LocalVertices,
        LocalIndices,
        {0.0f, 1.0f, 0.0f},
        {0.36f, 0.58f, 0.98f},
        {-0.8f, 0.8f, 0.8f},
        {0.8f, 0.8f, 0.8f},
        {0.8f, 0.8f, -0.8f},
        {-0.8f, 0.8f, -0.8f}
    );
    AppendQuadFace(
        LocalVertices,
        LocalIndices,
        {0.0f, -1.0f, 0.0f},
        {0.72f, 0.38f, 0.92f},
        {-0.8f, -0.8f, -0.8f},
        {0.8f, -0.8f, -0.8f},
        {0.8f, -0.8f, 0.8f},
        {-0.8f, -0.8f, 0.8f}
    );

    OutVertices.insert(OutVertices.end(), LocalVertices.begin(), LocalVertices.end());
    OutIndices.insert(OutIndices.end(), LocalIndices.begin(), LocalIndices.end());
    return MeshSlice{
        .FirstIndex = FirstIndex,
        .IndexCount = static_cast<u32>(LocalIndices.size()),
        .VertexOffset = VertexOffset,
    };
}

MeshSlice AppendUnitBox(std::vector<StaticMeshVertex>& OutVertices, std::vector<u32>& OutIndices) {
    const auto VertexOffset = static_cast<i32>(OutVertices.size());
    const auto FirstIndex = static_cast<u32>(OutIndices.size());

    std::vector<StaticMeshVertex> LocalVertices;
    std::vector<u32> LocalIndices;
    LocalVertices.reserve(24);
    LocalIndices.reserve(36);

    const core::Vec3 White{1.0f, 1.0f, 1.0f};
    constexpr f32 H = 0.5f;

    AppendQuadFace(
        LocalVertices,
        LocalIndices,
        {0.0f, 0.0f, 1.0f},
        White,
        {-H, -H, H},
        {H, -H, H},
        {H, H, H},
        {-H, H, H}
    );
    AppendQuadFace(
        LocalVertices,
        LocalIndices,
        {0.0f, 0.0f, -1.0f},
        White,
        {H, -H, -H},
        {-H, -H, -H},
        {-H, H, -H},
        {H, H, -H}
    );
    AppendQuadFace(
        LocalVertices,
        LocalIndices,
        {1.0f, 0.0f, 0.0f},
        White,
        {H, -H, H},
        {H, -H, -H},
        {H, H, -H},
        {H, H, H}
    );
    AppendQuadFace(
        LocalVertices,
        LocalIndices,
        {-1.0f, 0.0f, 0.0f},
        White,
        {-H, -H, -H},
        {-H, -H, H},
        {-H, H, H},
        {-H, H, -H}
    );
    AppendQuadFace(
        LocalVertices,
        LocalIndices,
        {0.0f, 1.0f, 0.0f},
        White,
        {-H, H, H},
        {H, H, H},
        {H, H, -H},
        {-H, H, -H}
    );
    AppendQuadFace(
        LocalVertices,
        LocalIndices,
        {0.0f, -1.0f, 0.0f},
        White,
        {-H, -H, -H},
        {H, -H, -H},
        {H, -H, H},
        {-H, -H, H}
    );

    OutVertices.insert(OutVertices.end(), LocalVertices.begin(), LocalVertices.end());
    OutIndices.insert(OutIndices.end(), LocalIndices.begin(), LocalIndices.end());
    return MeshSlice{
        .FirstIndex = FirstIndex,
        .IndexCount = static_cast<u32>(LocalIndices.size()),
        .VertexOffset = VertexOffset,
    };
}

MeshSlice AppendUnitSphere(std::vector<StaticMeshVertex>& OutVertices, std::vector<u32>& OutIndices) {
    const auto VertexOffset = static_cast<i32>(OutVertices.size());
    const auto FirstIndex = static_cast<u32>(OutIndices.size());

    constexpr u32 Stacks = 16;
    constexpr u32 Slices = 32;
    constexpr f32 Radius = 0.5f;
    const core::Vec3 White{1.0f, 1.0f, 1.0f};

    std::vector<StaticMeshVertex> LocalVertices;
    std::vector<u32> LocalIndices;
    LocalVertices.reserve(static_cast<usize>(Stacks + 1) * (Slices + 1));
    LocalIndices.reserve(static_cast<usize>(Stacks) * Slices * 6ULL);

    for (u32 Stack = 0; Stack <= Stacks; ++Stack) {
        const f32 V = static_cast<f32>(Stack) / static_cast<f32>(Stacks);
        const f32 Theta = V * glm::pi<f32>();
        const f32 SinTheta = std::sin(Theta);
        const f32 CosTheta = std::cos(Theta);

        for (u32 Slice = 0; Slice <= Slices; ++Slice) {
            const f32 U = static_cast<f32>(Slice) / static_cast<f32>(Slices);
            const f32 Phi = U * glm::two_pi<f32>();
            const f32 SinPhi = std::sin(Phi);
            const f32 CosPhi = std::cos(Phi);

            const core::Vec3 Normal{SinTheta * SinPhi, CosTheta, SinTheta * CosPhi};
            LocalVertices.push_back(
                StaticMeshVertex{
                    .Position = Normal * Radius,
                    .Normal = Normal,
                    .Color = White,
                    .Uv = {U, V},
                }
            );
        }
    }

    const u32 RingStride = Slices + 1;
    for (u32 Stack = 0; Stack < Stacks; ++Stack) {
        for (u32 Slice = 0; Slice < Slices; ++Slice) {
            const u32 I0 = Stack * RingStride + Slice;
            const u32 I1 = (Stack + 1) * RingStride + Slice;
            const u32 I2 = (Stack + 1) * RingStride + (Slice + 1);
            const u32 I3 = Stack * RingStride + (Slice + 1);

            // CCW outward winding in right-handed space: T_theta x T_phi = outward normal.
            LocalIndices.insert(LocalIndices.end(), {I0, I1, I2, I0, I2, I3});
        }
    }

    OutVertices.insert(OutVertices.end(), LocalVertices.begin(), LocalVertices.end());
    OutIndices.insert(OutIndices.end(), LocalIndices.begin(), LocalIndices.end());
    return MeshSlice{
        .FirstIndex = FirstIndex,
        .IndexCount = static_cast<u32>(LocalIndices.size()),
        .VertexOffset = VertexOffset,
    };
}

MeshSlice AppendUnitPlane(std::vector<StaticMeshVertex>& OutVertices, std::vector<u32>& OutIndices) {
    const auto VertexOffset = static_cast<i32>(OutVertices.size());
    const auto FirstIndex = static_cast<u32>(OutIndices.size());

    std::vector<StaticMeshVertex> LocalVertices;
    std::vector<u32> LocalIndices;
    AppendQuadFace(
        LocalVertices,
        LocalIndices,
        {0.0f, 1.0f, 0.0f},
        {1.0f, 1.0f, 1.0f},
        {-0.5f, 0.0f, 0.5f},
        {0.5f, 0.0f, 0.5f},
        {0.5f, 0.0f, -0.5f},
        {-0.5f, 0.0f, -0.5f}
    );

    OutVertices.insert(OutVertices.end(), LocalVertices.begin(), LocalVertices.end());
    OutIndices.insert(OutIndices.end(), LocalIndices.begin(), LocalIndices.end());
    return MeshSlice{
        .FirstIndex = FirstIndex,
        .IndexCount = static_cast<u32>(LocalIndices.size()),
        .VertexOffset = VertexOffset,
    };
}

}  // namespace

ProceduralGeometryAtlas BuildProceduralGeometryAtlas() {
    ProceduralGeometryAtlas Atlas{};
    Atlas.Vertices.reserve(640);
    Atlas.Indices.reserve(3200);

    Atlas.Slices[static_cast<usize>(RenderMeshKind::DemoCube)] = AppendDemoCube(Atlas.Vertices, Atlas.Indices);
    Atlas.Slices[static_cast<usize>(RenderMeshKind::Box)] = AppendUnitBox(Atlas.Vertices, Atlas.Indices);
    Atlas.Slices[static_cast<usize>(RenderMeshKind::Sphere)] = AppendUnitSphere(Atlas.Vertices, Atlas.Indices);
    Atlas.Slices[static_cast<usize>(RenderMeshKind::Plane)] = AppendUnitPlane(Atlas.Vertices, Atlas.Indices);

    return Atlas;
}

std::optional<RenderMeshKind> FindBuiltinMesh(std::string_view MeshAssetPath) noexcept {
    if (MeshAssetPath == BuiltinBoxMeshPath) {
        return RenderMeshKind::Box;
    }
    if (MeshAssetPath == BuiltinSphereMeshPath) {
        return RenderMeshKind::Sphere;
    }
    if (MeshAssetPath == BuiltinPlaneMeshPath) {
        return RenderMeshKind::Plane;
    }
    return std::nullopt;
}

}  // namespace plana::render
