#include "plana/cooker/ClothCooker.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <numeric>
#include <optional>
#include <queue>
#include <ranges>
#include <set>
#include <utility>
#include <vector>

#include "plana/core/Math.h"

namespace plana::cooker {

namespace {

constexpr usize MinStrands = 3;
// A vertex with less of its weight on the strands is sewn on.
constexpr f32 SewnShare = 0.15f;
constexpr f32 TouchedShare = 0.02f;
constexpr f32 StrandShare = 0.3f;
constexpr f32 LiningDistanceM = 0.03f;
constexpr f32 TrimDistanceM = 0.06f;
// Thin steps, such as the thickness of a hem or of a pocket, are one place of the cloth.
constexpr f32 StepM = 0.02f;
// The waist, sewn to the cloth, lies on it instead of under it. Rounding alone must not decide that.
constexpr f32 TouchingM = 0.0005f;
constexpr f32 UnderlayDepthM = 0.08f;
constexpr f32 UnderlaySpacingM = 0.025f;
constexpr u32 NoVertex = std::numeric_limits<u32>::max();

using Triangle = std::array<u32, 3>;

// A point where mesh vertices meet.
struct Point {
    core::Vec3 PositionM{0.0f, 0.0f, 0.0f};
    core::Vec3 Normal{0.0f, 0.0f, 0.0f};
    asset::SkinnedVertexBinary Skin{};
    f32 HangingShare = 0.0f;
    i32 MainStrand = -1;
};

struct Surface {
    std::vector<Point> Points;
    std::vector<Triangle> Triangles;
    // Per mesh and vertex.
    std::vector<std::vector<u32>> PointOfVertex;
};

[[nodiscard]] core::Vec3 ToVec3(const std::array<f32, 3>& Xyz) noexcept {
    return core::Vec3{Xyz[0], Xyz[1], Xyz[2]};
}

[[nodiscard]] bool IsBelow(const asset::SkeletonAssetData& Skeleton, i32 Joint, i32 Ancestor) {
    while (Joint >= 0 && Joint != Ancestor) {
        Joint = Skeleton.Joints[static_cast<usize>(Joint)].ParentIndex;
    }
    return Joint >= 0 && Ancestor >= 0;
}

// A strand that points away from the body, such as a hood or a sleeve, does not hang.
[[nodiscard]] bool HangsDown(const asset::SkeletonAssetData& Skeleton, i32 First, i32 Last) {
    const auto IsChildOfLast = [Last](const asset::SkeletonJointDescription& Joint) {
        return Joint.ParentIndex == Last;
    };
    const auto Child = std::ranges::find_if(Skeleton.Joints, IsChildOfLast);
    const auto PlaceM = [](const asset::SkeletonJointDescription& Joint) {
        return core::Vec3{glm::inverse(Joint.InverseBindMatrix)[3]};
    };
    const asset::SkeletonJointDescription& End =
        Child != Skeleton.Joints.end() ? *Child : Skeleton.Joints[static_cast<usize>(Last)];
    const core::Vec3 AlongM = PlaceM(End) - PlaceM(Skeleton.Joints[static_cast<usize>(First)]);
    return glm::dot(AlongM, core::Axis::Up) < -0.6f * glm::length(AlongM);
}

// The strand of each joint, -1 for none. Hair and sleeves are left to the spring bones.
[[nodiscard]] std::vector<i32> ListStrands(
    const asset::SkeletonAssetData& Skeleton,
    const asset::HumanoidAvatarData& Avatar
) {
    std::vector<i32> StrandOfJoint(Skeleton.Joints.size(), -1);
    using enum asset::HumanoidBoneId;
    const auto IsHairOrSleeve = [&](i32 Joint) {
        return std::ranges::any_of(
            std::array{Neck, Head, LeftUpperArm, RightUpperArm},
            [&](asset::HumanoidBoneId Bone) {
                return IsBelow(Skeleton, Joint, Avatar.FindJointIndex(Bone));
            }
        );
    };
    i32 StrandCount = 0;
    for (const asset::SpringBoneSpringDescription& Spring : Avatar.SpringBones.Springs) {
        const i32 Root = Spring.Joints.empty() ? -1 : Spring.Joints.front().JointIndex;
        if (Root < 0 || IsHairOrSleeve(Root) || !HangsDown(Skeleton, Root, Spring.Joints.back().JointIndex)) {
            continue;
        }
        for (const asset::SpringBoneJointDescription& Joint : Spring.Joints) {
            StrandOfJoint[static_cast<usize>(Joint.JointIndex)] = StrandCount;
        }
        ++StrandCount;
    }
    return StrandOfJoint;
}

void MeasureHanging(const std::vector<i32>& StrandOfJoint, Point& InOut) {
    std::map<i32, f32> ShareOfStrand;
    for (usize Influence = 0; Influence < InOut.Skin.JointIndices.size(); ++Influence) {
        const usize Joint = InOut.Skin.JointIndices[Influence];
        if (Joint < StrandOfJoint.size() && StrandOfJoint[Joint] >= 0) {
            const f32 Share = static_cast<f32>(InOut.Skin.WeightsUnorm16[Influence]) / 65535.0f;
            ShareOfStrand[StrandOfJoint[Joint]] += Share;
            InOut.HangingShare += Share;
        }
    }
    f32 Most = StrandShare;
    for (const auto& [Strand, Share] : ShareOfStrand) {
        if (Share > Most) {
            Most = Share;
            InOut.MainStrand = Strand;
        }
    }
}

[[nodiscard]] Surface JoinMeshes(std::span<const ClothSourceMesh> Meshes, const std::vector<i32>& StrandOfJoint) {
    Surface Joined;
    std::map<std::array<i32, 3>, u32> PointAt;
    for (const ClothSourceMesh& Mesh : Meshes) {
        std::vector<u32>& PointOfVertex = Joined.PointOfVertex.emplace_back();
        for (usize Vertex = 0; Vertex < Mesh.Vertices.size(); ++Vertex) {
            const core::Vec3 PositionM = ToVec3(Mesh.Vertices[Vertex].Position);
            const auto Grid = [](f32 Meters) {
                return static_cast<i32>(std::lround(Meters * 1e5f));
            };
            const auto [Place, IsNew] = PointAt.try_emplace(
                {Grid(PositionM.x), Grid(PositionM.y), Grid(PositionM.z)},
                static_cast<u32>(Joined.Points.size())
            );
            if (IsNew) {
                Point& Added = Joined.Points.emplace_back(Point{.PositionM = PositionM, .Skin = Mesh.Skin[Vertex]});
                MeasureHanging(StrandOfJoint, Added);
            }
            Joined.Points[Place->second].Normal += ToVec3(Mesh.Vertices[Vertex].Normal);
            PointOfVertex.push_back(Place->second);
        }
        for (usize First = 0; First + 2 < Mesh.Indices.size(); First += 3) {
            const Triangle Corners{
                PointOfVertex[Mesh.Indices[First]],
                PointOfVertex[Mesh.Indices[First + 1]],
                PointOfVertex[Mesh.Indices[First + 2]],
            };
            if (Corners[0] != Corners[1] && Corners[1] != Corners[2] && Corners[0] != Corners[2]) {
                Joined.Triangles.push_back(Corners);
            }
        }
    }
    for (Point& Each : Joined.Points) {
        Each.Normal = core::SafeNormalize(Each.Normal, core::Axis::Up);
    }
    return Joined;
}

// The piece that each point belongs to, named by one of its points.
[[nodiscard]] std::vector<u32> FindPieces(const Surface& Joined) {
    std::vector<u32> Parent(Joined.Points.size());
    std::ranges::iota(Parent, 0u);
    const auto Root = [&Parent](u32 At) {
        while (Parent[At] != At) {
            Parent[At] = Parent[Parent[At]];
            At = Parent[At];
        }
        return At;
    };
    for (const Triangle& Corners : Joined.Triangles) {
        Parent[Root(Corners[1])] = Root(Corners[0]);
        Parent[Root(Corners[2])] = Root(Corners[0]);
    }
    for (u32 At = 0; At < Parent.size(); ++At) {
        Parent[At] = Root(At);
    }
    return Parent;
}

// The pieces that enough strands move.
[[nodiscard]] std::set<u32> FindClothPieces(const Surface& Joined, const std::vector<u32>& PieceOfPoint) {
    std::map<u32, std::set<i32>> StrandsOnPiece;
    for (usize At = 0; At < Joined.Points.size(); ++At) {
        if (Joined.Points[At].MainStrand >= 0) {
            StrandsOnPiece[PieceOfPoint[At]].insert(Joined.Points[At].MainStrand);
        }
    }
    std::set<u32> Found;
    for (const auto& [Piece, Seen] : StrandsOnPiece) {
        if (Seen.size() >= MinStrands) {
            Found.insert(Piece);
        }
    }
    return Found;
}

// Of two layers back to back, the one that faces the middle of the body only follows the other.
[[nodiscard]] std::vector<bool> FindLining(
    const Surface& Joined,
    std::span<const u32> Cloth,
    const core::Vec3& MiddleM
) {
    std::vector<bool> IsLining(Joined.Points.size(), false);
    for (const u32 At : Cloth) {
        const Point& Inside = Joined.Points[At];
        const core::Vec3 FromMiddle = (Inside.PositionM - MiddleM) * core::Vec3{1.0f, 0.0f, 1.0f};
        if (glm::dot(Inside.Normal, FromMiddle) >= 0.0f) {
            continue;
        }
        IsLining[At] = std::ranges::any_of(Cloth, [&](u32 Other) {
            const Point& Outside = Joined.Points[Other];
            return glm::distance(Outside.PositionM, Inside.PositionM) < LiningDistanceM &&
                glm::dot(Outside.Normal, Inside.Normal) < -0.4f;
        });
    }
    return IsLining;
}

[[nodiscard]] std::vector<f32> MeasureHangingLengths(
    std::span<const core::Vec3> PositionsM,
    std::span<const u32> Indices,
    const std::vector<bool>& IsSewn
) {
    std::vector<std::vector<u32>> Neighbors(PositionsM.size());
    for (usize First = 0; First < Indices.size(); First += 3) {
        for (usize Side = 0; Side < 3; ++Side) {
            const u32 From = Indices[First + Side];
            const u32 To = Indices[First + (Side + 1u) % 3u];
            Neighbors[From].push_back(To);
            Neighbors[To].push_back(From);
        }
    }
    constexpr f32 Unreached = std::numeric_limits<f32>::max();
    std::vector<f32> LengthsM(PositionsM.size(), Unreached);
    using Step = std::pair<f32, u32>;
    std::priority_queue<Step, std::vector<Step>, std::greater<>> Next;
    for (u32 At = 0; At < PositionsM.size(); ++At) {
        if (IsSewn[At]) {
            LengthsM[At] = 0.0f;
            Next.emplace(0.0f, At);
        }
    }
    while (!Next.empty()) {
        const auto [LengthM, At] = Next.top();
        Next.pop();
        if (LengthM > LengthsM[At]) {
            continue;
        }
        for (const u32 To : Neighbors[At]) {
            const f32 ThroughM = LengthM + glm::distance(PositionsM[At], PositionsM[To]);
            if (ThroughM < LengthsM[To]) {
                LengthsM[To] = ThroughM;
                Next.emplace(ThroughM, To);
            }
        }
    }
    // A part that nothing holds stays with the bones.
    std::ranges::replace(LengthsM, Unreached, 0.0f);
    return LengthsM;
}

// The weights of a triangle's corners at its point nearest to a place.
[[nodiscard]] core::Vec3 NearestCornerWeights(
    const core::Vec3& Place,
    const core::Vec3& A,
    const core::Vec3& B,
    const core::Vec3& C
) {
    const core::Vec3 Ab = B - A;
    const core::Vec3 Ac = C - A;
    const auto OnEdge = [&Place](const core::Vec3& From, const core::Vec3& To) {
        const core::Vec3 Along = To - From;
        return std::clamp(glm::dot(Place - From, Along) / std::max(glm::dot(Along, Along), 1e-12f), 0.0f, 1.0f);
    };
    const core::Vec3 Normal = glm::cross(Ab, Ac);
    const f32 AreaSquared = std::max(glm::dot(Normal, Normal), 1e-16f);
    const f32 WeightC = glm::dot(glm::cross(Ab, Place - A), Normal) / AreaSquared;
    const f32 WeightB = glm::dot(glm::cross(Place - A, Ac), Normal) / AreaSquared;
    if (WeightB >= 0.0f && WeightC >= 0.0f && WeightB + WeightC <= 1.0f) {
        return {1.0f - WeightB - WeightC, WeightB, WeightC};
    }
    const f32 OnAb = OnEdge(A, B);
    const f32 OnBc = OnEdge(B, C);
    const f32 OnCa = OnEdge(C, A);
    const std::array Candidates{
        core::Vec3{1.0f - OnAb, OnAb, 0.0f},
        core::Vec3{0.0f, 1.0f - OnBc, OnBc},
        core::Vec3{OnCa, 0.0f, 1.0f - OnCa},
    };
    return *std::ranges::min_element(Candidates, {}, [&](const core::Vec3& Weights) {
        return glm::distance(Place, A * Weights.x + B * Weights.y + C * Weights.z);
    });
}

[[nodiscard]] asset::SkinnedVertexBinary BindToTriangle(const Triangle& ClothJoints, const core::Vec3& Weights) {
    asset::SkinnedVertexBinary Skin{};
    u32 Left = 65535u;
    for (usize Corner = 0; Corner < 3; ++Corner) {
        const auto Share = static_cast<u32>(std::lround(Weights[static_cast<i32>(Corner)] * 65535.0f));
        const u32 Given = std::min(Share, Left);
        Skin.JointIndices[Corner] = static_cast<u16>(ClothJoints[Corner]);
        Skin.WeightsUnorm16[Corner] = static_cast<u16>(Given);
        Left -= Given;
    }
    const auto Heaviest = std::ranges::max_element(Skin.WeightsUnorm16);
    *Heaviest = static_cast<u16>(*Heaviest + Left);
    return Skin;
}

}  // namespace

ClothBinding BindToCloth(const asset::ClothAssetData& Cloth, const core::Vec3& PlaceM, u32 FirstClothJoint) {
    ClothBinding Nearest{.DistanceM = std::numeric_limits<f32>::max()};
    for (usize First = 0; First < Cloth.Indices.size(); First += 3) {
        const Triangle Corners{Cloth.Indices[First], Cloth.Indices[First + 1], Cloth.Indices[First + 2]};
        const core::Vec3 A = ToVec3(Cloth.Vertices[Corners[0]].PositionM);
        const core::Vec3 B = ToVec3(Cloth.Vertices[Corners[1]].PositionM);
        const core::Vec3 C = ToVec3(Cloth.Vertices[Corners[2]].PositionM);
        const core::Vec3 Weights = NearestCornerWeights(PlaceM, A, B, C);
        const f32 DistanceM = glm::distance(PlaceM, A * Weights.x + B * Weights.y + C * Weights.z);
        if (DistanceM < Nearest.DistanceM) {
            Nearest.DistanceM = DistanceM;
            Nearest.Skin = BindToTriangle(
                {FirstClothJoint + Corners[0], FirstClothJoint + Corners[1], FirstClothJoint + Corners[2]},
                Weights
            );
        }
    }
    return Nearest;
}

namespace {

// For each point the one that stands for it.
[[nodiscard]] std::vector<u32> MergeSteps(const Surface& Joined, std::span<const Triangle> Triangles) {
    std::vector<std::pair<f32, std::pair<u32, u32>>> Steps;
    for (const Triangle& Corners : Triangles) {
        for (usize Side = 0; Side < 3; ++Side) {
            const auto [First, Second] = std::minmax(Corners[Side], Corners[(Side + 1u) % 3u]);
            const f32 LengthM = glm::distance(Joined.Points[First].PositionM, Joined.Points[Second].PositionM);
            if (LengthM < StepM) {
                Steps.push_back({LengthM, {First, Second}});
            }
        }
    }
    std::ranges::sort(Steps);
    std::vector<u32> StandsFor(Joined.Points.size());
    std::ranges::iota(StandsFor, 0u);
    std::vector<bool> HasOthers(Joined.Points.size(), false);
    for (const auto& [LengthM, Ends] : Steps) {
        const auto [First, Second] = Ends;
        const bool KeepsFirst = Joined.Points[First].HangingShare <= Joined.Points[Second].HangingShare;
        const u32 Kept = KeepsFirst ? First : Second;
        const u32 Dropped = KeepsFirst ? Second : First;
        if (StandsFor[Kept] == Kept && StandsFor[Dropped] == Dropped && !HasOthers[Dropped]) {
            StandsFor[Dropped] = Kept;
            HasOthers[Kept] = true;
        }
    }
    return StandsFor;
}

[[nodiscard]] asset::ClothAssetData BuildCloth(
    const Surface& Joined,
    const std::vector<u32>& PieceOfPoint,
    const std::set<u32>& ClothPieces,
    const core::Vec3& MiddleM
) {
    std::vector<u32> HangingPoints;
    for (u32 At = 0; At < Joined.Points.size(); ++At) {
        if (ClothPieces.contains(PieceOfPoint[At]) && Joined.Points[At].HangingShare > TouchedShare) {
            HangingPoints.push_back(At);
        }
    }
    const std::vector<bool> IsLining = FindLining(Joined, HangingPoints, MiddleM);

    std::vector<Triangle> Triangles;
    std::ranges::copy_if(Joined.Triangles, std::back_inserter(Triangles), [&](const Triangle& Corners) {
        const bool Hangs = std::ranges::any_of(Corners, [&](u32 At) {
            return Joined.Points[At].HangingShare > TouchedShare;
        });
        const bool HasLining = std::ranges::any_of(Corners, [&](u32 At) {
            return IsLining[At];
        });
        return ClothPieces.contains(PieceOfPoint[Corners[0]]) && Hangs && !HasLining;
    });
    const std::vector<u32> StandsFor = MergeSteps(Joined, Triangles);

    asset::ClothAssetData Cloth;
    std::set<Triangle> Added;
    std::vector<u32> VertexOfPoint(Joined.Points.size(), NoVertex);
    std::vector<core::Vec3> PositionsM;
    std::vector<bool> IsSewn;
    for (const Triangle& Original : Triangles) {
        const Triangle Corners{StandsFor[Original[0]], StandsFor[Original[1]], StandsFor[Original[2]]};
        Triangle Sorted = Corners;
        std::ranges::sort(Sorted);
        if (Sorted[0] == Sorted[1] || Sorted[1] == Sorted[2] || !Added.insert(Sorted).second) {
            continue;
        }
        for (const u32 At : Corners) {
            if (VertexOfPoint[At] == NoVertex) {
                VertexOfPoint[At] = static_cast<u32>(Cloth.Vertices.size());
                const Point& Source = Joined.Points[At];
                Cloth.Vertices.push_back({
                    .PositionM = {Source.PositionM.x, Source.PositionM.y, Source.PositionM.z},
                    .Skin = Source.Skin,
                });
                PositionsM.push_back(Source.PositionM);
                IsSewn.push_back(Source.HangingShare < SewnShare);
            }
            Cloth.Indices.push_back(VertexOfPoint[At]);
        }
    }
    const std::vector<f32> LengthsM = MeasureHangingLengths(PositionsM, Cloth.Indices, IsSewn);
    for (usize Vertex = 0; Vertex < Cloth.Vertices.size(); ++Vertex) {
        Cloth.Vertices[Vertex].HangingLengthM = LengthsM[Vertex];
    }
    return Cloth;
}

// What the cloth covers: points a little inside it whose surface faces it.
[[nodiscard]] std::vector<asset::ClothUnderlayBinary> FindUnderlay(
    const Surface& Joined,
    const std::vector<std::optional<asset::SkinnedVertexBinary>>& SkinOfPoint,
    const asset::ClothAssetData& Cloth
) {
    const auto FindGapM = [&Cloth](const Point& Under) {
        f32 GapM = UnderlayDepthM;
        for (usize First = 0; First < Cloth.Indices.size(); First += 3) {
            const core::TrianglePlaneHit Hit = core::CrossTriangle(
                Under.PositionM,
                Under.Normal,
                ToVec3(Cloth.Vertices[Cloth.Indices[First]].PositionM),
                ToVec3(Cloth.Vertices[Cloth.Indices[First + 1]].PositionM),
                ToVec3(Cloth.Vertices[Cloth.Indices[First + 2]].PositionM)
            );
            if (Hit.IsInside() && Hit.Along > TouchingM) {
                GapM = std::min(GapM, Hit.Along);
            }
        }
        return GapM;
    };
    std::map<std::array<i32, 3>, asset::ClothUnderlayBinary> NearestInCell;
    for (usize At = 0; At < Joined.Points.size(); ++At) {
        const Point& Under = Joined.Points[At];
        const f32 GapM = SkinOfPoint[At] ? UnderlayDepthM : FindGapM(Under);
        if (GapM >= UnderlayDepthM) {
            continue;
        }
        const core::Vec3 Cell = glm::floor(Under.PositionM / UnderlaySpacingM);
        const auto [Place, IsNew] =
            NearestInCell.try_emplace({static_cast<i32>(Cell.x), static_cast<i32>(Cell.y), static_cast<i32>(Cell.z)});
        if (IsNew || GapM < Place->second.GapM) {
            Place->second = {
                .PositionM = {Under.PositionM.x, Under.PositionM.y, Under.PositionM.z},
                .GapM = GapM,
                .Normal = {Under.Normal.x, Under.Normal.y, Under.Normal.z},
                .Skin = Under.Skin,
            };
        }
    }
    const auto Underlay = std::views::values(NearestInCell);
    return {Underlay.begin(), Underlay.end()};
}

}  // namespace

asset::ClothAssetData CookCloth(
    const asset::SkeletonAssetData& Skeleton,
    const asset::HumanoidAvatarData& Avatar,
    std::span<const ClothSourceMesh> Meshes
) {
    const std::vector<i32> StrandOfJoint = ListStrands(Skeleton, Avatar);
    const i32 Hips = Avatar.FindJointIndex(asset::HumanoidBoneId::Hips);
    if (Hips < 0 || std::ranges::max(StrandOfJoint) + 1 < static_cast<i32>(MinStrands)) {
        return {};
    }
    const Surface Joined = JoinMeshes(Meshes, StrandOfJoint);
    const std::vector<u32> PieceOfPoint = FindPieces(Joined);
    const std::set<u32> ClothPieces = FindClothPieces(Joined, PieceOfPoint);
    if (ClothPieces.empty()) {
        return {};
    }
    const core::Mat4 HipsBind = glm::inverse(Skeleton.Joints[static_cast<usize>(Hips)].InverseBindMatrix);
    asset::ClothAssetData Cloth = BuildCloth(Joined, PieceOfPoint, ClothPieces, core::Vec3{HipsBind[3]});

    const auto FirstJoint = static_cast<u32>(Skeleton.Joints.size());
    std::vector<std::optional<asset::SkinnedVertexBinary>> SkinOfPoint(Joined.Points.size());
    for (usize At = 0; At < Joined.Points.size(); ++At) {
        if (Joined.Points[At].HangingShare <= TouchedShare) {
            continue;
        }
        const ClothBinding Nearest = BindToCloth(Cloth, Joined.Points[At].PositionM, FirstJoint);
        if (ClothPieces.contains(PieceOfPoint[At]) || Nearest.DistanceM < TrimDistanceM) {
            SkinOfPoint[At] = Nearest.Skin;
        }
    }
    Cloth.Underlay = FindUnderlay(Joined, SkinOfPoint, Cloth);
    for (usize Mesh = 0; Mesh < Meshes.size(); ++Mesh) {
        for (usize Vertex = 0; Vertex < Meshes[Mesh].Skin.size(); ++Vertex) {
            if (const auto& Skin = SkinOfPoint[Joined.PointOfVertex[Mesh][Vertex]]) {
                Meshes[Mesh].Skin[Vertex] = *Skin;
            }
        }
    }
    return Cloth;
}

}  // namespace plana::cooker
