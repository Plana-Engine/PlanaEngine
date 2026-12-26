#include <algorithm>
#include <array>
#include <map>
#include <ranges>
#include <utility>
#include <vector>

#include "plana/cooker/ClothCooker.h"
#include "plana/core/Math.h"

namespace plana::cooker {

namespace {

constexpr f32 LongestSideM = 0.016f;
constexpr u32 MostRounds = 3;

template <usize Count>
[[nodiscard]] std::array<f32, Count> Halfway(const std::array<f32, Count>& A, const std::array<f32, Count>& B) {
    std::array<f32, Count> Middle{};
    for (usize Axis = 0; Axis < Count; ++Axis) {
        Middle[Axis] = (A[Axis] + B[Axis]) * 0.5f;
    }
    return Middle;
}

[[nodiscard]] core::Vec3 ToVec3(const std::array<f32, 3>& Xyz) noexcept {
    return core::Vec3{Xyz[0], Xyz[1], Xyz[2]};
}

[[nodiscard]] std::array<f32, 3> HalfwayDirection(const std::array<f32, 3>& A, const std::array<f32, 3>& B) {
    const core::Vec3 Middle = core::SafeNormalize(ToVec3(A) + ToVec3(B), ToVec3(A));
    return {Middle.x, Middle.y, Middle.z};
}

[[nodiscard]] u32 HalfwayColor(u32 A, u32 B) {
    return (A & B) + (((A ^ B) & 0xFEFEFEFEu) >> 1u);
}

class ClothSplitter {
public:
    ClothSplitter(const asset::ClothAssetData& InCloth, u32 InFirstClothJoint, RawMeshCookInput& InOutMesh)
        : Cloth(InCloth)
        , FirstClothJoint(InFirstClothJoint)
        , Mesh(InOutMesh)
        , Morphs(InOutMesh.MorphTargetNames.size()) {
        for (usize Target = 0; Target < Morphs.size(); ++Target) {
            const auto Deltas =
                std::span(Mesh.MorphDeltas).subspan(Target * Mesh.Vertices.size(), Mesh.Vertices.size());
            Morphs[Target].assign(Deltas.begin(), Deltas.end());
        }
    }

    void Run() {
        for (u32 Round = 0; Round < MostRounds; ++Round) {
            SplitOnce();
        }
        Mesh.MorphDeltas.clear();
        for (const std::vector<asset::MorphDeltaVertexBinary>& Deltas : Morphs) {
            Mesh.MorphDeltas.insert(Mesh.MorphDeltas.end(), Deltas.begin(), Deltas.end());
        }
    }

private:
    [[nodiscard]] bool FollowsCloth(u32 Vertex) const {
        return std::ranges::any_of(Mesh.SkinVertices[Vertex].JointIndices, [this](u32 Joint) {
            return Joint >= FirstClothJoint;
        });
    }

    // Both triangles of a side decide the same, so no gap opens between them.
    [[nodiscard]] bool IsSplit(u32 A, u32 B) const {
        const f32 LengthM = glm::distance(ToVec3(Mesh.Vertices[A].Position), ToVec3(Mesh.Vertices[B].Position));
        return LengthM > LongestSideM && (FollowsCloth(A) || FollowsCloth(B));
    }

    [[nodiscard]] u32 MiddleOf(u32 A, u32 B) {
        const auto [Made, IsNew] = Middles.try_emplace(std::minmax(A, B), static_cast<u32>(Mesh.Vertices.size()));
        if (!IsNew) {
            return Made->second;
        }
        const asset::PbrStaticVertex From = Mesh.Vertices[A];
        const asset::PbrStaticVertex To = Mesh.Vertices[B];
        const std::array<f32, 3> Along = HalfwayDirection(
            {From.Tangent[0], From.Tangent[1], From.Tangent[2]},
            {To.Tangent[0], To.Tangent[1], To.Tangent[2]}
        );
        const asset::PbrStaticVertex& Middle = Mesh.Vertices.emplace_back(
            asset::PbrStaticVertex{
                .Position = Halfway(From.Position, To.Position),
                .Normal = HalfwayDirection(From.Normal, To.Normal),
                .Tangent = {Along[0], Along[1], Along[2], From.Tangent[3]},
                .Uv0 = Halfway(From.Uv0, To.Uv0),
            }
        );
        Mesh.SkinVertices.push_back(BindToCloth(Cloth, ToVec3(Middle.Position), FirstClothJoint).Skin);
        if (!Mesh.ExtraVertices.empty()) {
            const asset::ExtraMeshVertex FromExtra = Mesh.ExtraVertices[A];
            const asset::ExtraMeshVertex ToExtra = Mesh.ExtraVertices[B];
            Mesh.ExtraVertices.push_back({
                .Color0Rgba8 = HalfwayColor(FromExtra.Color0Rgba8, ToExtra.Color0Rgba8),
                .Uv1 = Halfway(FromExtra.Uv1, ToExtra.Uv1),
            });
        }
        for (std::vector<asset::MorphDeltaVertexBinary>& Deltas : Morphs) {
            const asset::MorphDeltaVertexBinary FromDelta = Deltas[A];
            const asset::MorphDeltaVertexBinary ToDelta = Deltas[B];
            Deltas.push_back({
                .DeltaPosition = Halfway(FromDelta.DeltaPosition, ToDelta.DeltaPosition),
                .DeltaNormal = Halfway(FromDelta.DeltaNormal, ToDelta.DeltaNormal),
            });
        }
        return Made->second;
    }

    void SplitTriangle(std::array<u32, 3> Corners, std::vector<u32>& Out) {
        std::array Splits{
            IsSplit(Corners[0], Corners[1]),
            IsSplit(Corners[1], Corners[2]),
            IsSplit(Corners[2], Corners[0]),
        };
        const std::ptrdiff_t Count = std::ranges::count(Splits, true);
        // Turned until the first side is split and, of two, the third side is not.
        while (Count > 0 && Count < 3 && (!Splits[0] || Splits[2])) {
            std::ranges::rotate(Corners, Corners.begin() + 1);
            std::ranges::rotate(Splits, Splits.begin() + 1);
        }
        const auto [A, B, C] = Corners;
        if (Count == 0) {
            Out.insert(Out.end(), Corners.begin(), Corners.end());
            return;
        }
        const u32 Ab = MiddleOf(A, B);
        if (Count == 1) {
            Out.insert(Out.end(), {A, Ab, C, Ab, B, C});
            return;
        }
        const u32 Bc = MiddleOf(B, C);
        if (Count == 2) {
            Out.insert(Out.end(), {Ab, B, Bc, A, Ab, Bc, A, Bc, C});
            return;
        }
        const u32 Ca = MiddleOf(C, A);
        Out.insert(Out.end(), {A, Ab, Ca, Ab, B, Bc, Ca, Bc, C, Ab, Bc, Ca});
    }

    void SplitOnce() {
        Middles.clear();
        std::vector<u32> Indices;
        Indices.reserve(Mesh.Indices.size());
        for (RawSubmeshInput& Submesh : Mesh.Submeshes) {
            const auto First = static_cast<u32>(Indices.size());
            for (u32 At = Submesh.FirstIndex; At + 2u < Submesh.FirstIndex + Submesh.IndexCount; At += 3u) {
                SplitTriangle({Mesh.Indices[At], Mesh.Indices[At + 1u], Mesh.Indices[At + 2u]}, Indices);
            }
            Submesh.FirstIndex = First;
            Submesh.IndexCount = static_cast<u32>(Indices.size()) - First;
        }
        Mesh.Indices = std::move(Indices);
    }

    const asset::ClothAssetData& Cloth;
    u32 FirstClothJoint = 0;
    RawMeshCookInput& Mesh;
    std::vector<std::vector<asset::MorphDeltaVertexBinary>> Morphs;
    std::map<std::pair<u32, u32>, u32> Middles;
};

}  // namespace

void SplitAlongCloth(const asset::ClothAssetData& Cloth, u32 FirstClothJoint, RawMeshCookInput& InOutMesh) {
    if (Cloth.IsEmpty()) {
        return;
    }
    ClothSplitter(Cloth, FirstClothJoint, InOutMesh).Run();
    if ((InOutMesh.VertexFlags & asset::MeshVertexFlags::HasOutlineNormal) != 0u) {
        ComputeSmoothedOutlineNormals(InOutMesh);
    }
}

}  // namespace plana::cooker
