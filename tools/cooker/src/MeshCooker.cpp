#include "plana/cooker/GltfCooker.h"

#if defined(_MSC_VER)
#pragma warning(push, 0)
#elif defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wall"
#pragma clang diagnostic ignored "-Wextra"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wall"
#pragma GCC diagnostic ignored "-Wextra"
#endif

#include <meshoptimizer.h>

#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <format>
#include <limits>
#include <ranges>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "plana/asset/AssetFormat.h"
#include "plana/core/ByteIo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"

namespace plana::cooker {

namespace {

void ComputeBoundsForIndices(
    std::span<const asset::PbrStaticVertex> Vertices,
    std::span<const u32> Indices,
    std::array<f32, 3>& OutMin,
    std::array<f32, 3>& OutMax,
    std::array<f32, 4>& OutSphere
) noexcept {
    if (Vertices.empty() || Indices.empty()) {
        OutMin = {0.0f, 0.0f, 0.0f};
        OutMax = {0.0f, 0.0f, 0.0f};
        OutSphere = {0.0f, 0.0f, 0.0f, 0.01f};
        return;
    }

    core::Vec3 MinPoint{std::numeric_limits<f32>::max()};
    core::Vec3 MaxPoint{std::numeric_limits<f32>::lowest()};

    for (u32 Index : Indices) {
        if (Index >= Vertices.size()) {
            continue;
        }
        const auto& Position = Vertices[Index].Position;
        const core::Vec3 Point{Position[0], Position[1], Position[2]};
        MinPoint = glm::min(MinPoint, Point);
        MaxPoint = glm::max(MaxPoint, Point);
    }

    const core::Vec3 Center = (MinPoint + MaxPoint) * 0.5f;
    f32 MaxDistanceSquared = 1e-6f;
    for (u32 Index : Indices) {
        if (Index >= Vertices.size()) {
            continue;
        }
        const auto& Position = Vertices[Index].Position;
        const core::Vec3 Diff = core::Vec3{Position[0], Position[1], Position[2]} - Center;
        MaxDistanceSquared = std::max(MaxDistanceSquared, glm::dot(Diff, Diff));
    }

    OutMin = {MinPoint.x, MinPoint.y, MinPoint.z};
    OutMax = {MaxPoint.x, MaxPoint.y, MaxPoint.z};
    OutSphere = {Center.x, Center.y, Center.z, std::sqrt(MaxDistanceSquared)};
}

}  // namespace

u32 EncodeOctahedralNormal(const core::Vec3& Normal) noexcept {
    core::Vec3 N = core::SafeNormalize(Normal, core::Axis::Up);
    const f32 AbsoluteSum = std::abs(N.x) + std::abs(N.y) + std::abs(N.z);
    N /= std::max(AbsoluteSum, 1e-8f);
    core::Vec2 Oct{N.x, N.y};
    if (N.z < 0.0f) {
        const f32 SignX = (Oct.x >= 0.0f) ? 1.0f : -1.0f;
        const f32 SignY = (Oct.y >= 0.0f) ? 1.0f : -1.0f;
        Oct = core::Vec2{(1.0f - std::abs(N.y)) * SignX, (1.0f - std::abs(N.x)) * SignY};
    }
    const auto ToUnorm16 = [](f32 Value) -> u32 {
        const f32 Scaled = std::clamp(Value * 0.5f + 0.5f, 0.0f, 1.0f) * 65535.0f;
        return static_cast<u32>(std::lround(Scaled)) & 0xFFFFu;
    };
    return ToUnorm16(Oct.x) | (ToUnorm16(Oct.y) << 16u);
}

core::Vec3 DecodeOctahedralNormal(u32 Packed) noexcept {
    const f32 OctX = (static_cast<f32>(Packed & 0xFFFFu) / 65535.0f) * 2.0f - 1.0f;
    const f32 OctY = (static_cast<f32>((Packed >> 16u) & 0xFFFFu) / 65535.0f) * 2.0f - 1.0f;
    core::Vec3 N{OctX, OctY, 1.0f - std::abs(OctX) - std::abs(OctY)};
    const f32 Fold = std::max(std::abs(OctX) + std::abs(OctY) - 1.0f, 0.0f);
    N.x += (N.x >= 0.0f) ? -Fold : Fold;
    N.y += (N.y >= 0.0f) ? -Fold : Fold;
    return glm::normalize(N);
}

namespace {

// A position in hundredths of a millimeter.
using WeldPosition = std::array<i64, 3>;

struct WeldPositionHash {
    [[nodiscard]] usize operator()(const WeldPosition& Position) const noexcept {
        // FNV-1a style mix over the three quantized coordinates (offset basis and prime of 64-bit FNV).
        u64 Hash = 14695981039346656037ULL;
        for (const i64 Part : Position) {
            Hash ^= static_cast<u64>(Part);
            Hash *= 1099511628211ULL;
        }
        return static_cast<usize>(Hash);
    }
};

// The welded vertex of each vertex.
struct WeldedVertices {
    std::vector<u32> WeldOfVertex;
    u32 WeldCount = 0;
};

[[nodiscard]] WeldedVertices WeldByPosition(std::span<const asset::PbrStaticVertex> Vertices) {
    constexpr f64 StepsPerMeter = 1.0e5;
    const auto Quantize = [](f32 Coordinate) {
        return static_cast<i64>(std::llround(static_cast<f64>(Coordinate) * StepsPerMeter));
    };
    WeldedVertices Welded;
    Welded.WeldOfVertex.reserve(Vertices.size());
    std::unordered_map<WeldPosition, u32, WeldPositionHash> WeldAt;
    WeldAt.reserve(Vertices.size());
    for (const asset::PbrStaticVertex& Vertex : Vertices) {
        const WeldPosition Position = {
            Quantize(Vertex.Position[0]),
            Quantize(Vertex.Position[1]),
            Quantize(Vertex.Position[2])
        };
        const auto [Weld, IsNew] = WeldAt.try_emplace(Position, Welded.WeldCount);
        Welded.WeldCount += IsNew ? 1u : 0u;
        Welded.WeldOfVertex.push_back(Weld->second);
    }
    return Welded;
}

// The angle between two edges of a triangle; zero when an edge has no length.
[[nodiscard]] f64 CornerAngle(const glm::dvec3& EdgeA, const glm::dvec3& EdgeB) {
    const f64 LengthA = glm::length(EdgeA);
    const f64 LengthB = glm::length(EdgeB);
    if (!(LengthA > 1e-12) || !(LengthB > 1e-12)) {
        return 0.0;
    }
    return std::acos(std::clamp(glm::dot(EdgeA, EdgeB) / (LengthA * LengthB), -1.0, 1.0));
}

// For each welded vertex, the sum of its triangles' unit normals, weighted by the angle of the triangle there.
[[nodiscard]] std::vector<glm::dvec3> SumWeldedNormals(const RawMeshCookInput& Mesh, const WeldedVertices& Welded) {
    const auto PositionOf = [&Mesh](u32 Vertex) {
        const auto& Position = Mesh.Vertices[Vertex].Position;
        return glm::dvec3{Position[0], Position[1], Position[2]};
    };
    std::vector<glm::dvec3> Sums(Welded.WeldCount, glm::dvec3{0.0});
    for (usize First = 0; First + 2u < Mesh.Indices.size(); First += 3u) {
        const std::array<u32, 3> Corners{Mesh.Indices[First], Mesh.Indices[First + 1u], Mesh.Indices[First + 2u]};
        if (std::ranges::max(Corners) >= Mesh.Vertices.size()) {
            continue;
        }
        const std::array<glm::dvec3, 3> Positions{
            PositionOf(Corners[0]),
            PositionOf(Corners[1]),
            PositionOf(Corners[2])
        };
        const glm::dvec3 FaceCross = glm::cross(Positions[1] - Positions[0], Positions[2] - Positions[0]);
        const f64 FaceLength = glm::length(FaceCross);
        if (!(FaceLength > 1e-14)) {
            continue;
        }
        const glm::dvec3 FaceNormal = FaceCross / FaceLength;
        for (usize Corner = 0; Corner < 3u; ++Corner) {
            const f64 Angle = CornerAngle(
                Positions[(Corner + 1u) % 3u] - Positions[Corner],
                Positions[(Corner + 2u) % 3u] - Positions[Corner]
            );
            Sums[Welded.WeldOfVertex[Corners[Corner]]] += FaceNormal * Angle;
        }
    }
    return Sums;
}

}  // namespace

void ComputeSmoothedOutlineNormals(RawMeshCookInput& MeshIn) {
    const usize VertexCount = MeshIn.Vertices.size();
    if (VertexCount == 0u || MeshIn.Indices.size() < 3u) {
        return;
    }
    // Hard edges, UV seams and split material borders share one averaged normal, so inverted-hull outlines stay
    // closed instead of cracking open.
    const WeldedVertices Welded = WeldByPosition(MeshIn.Vertices);
    const std::vector<glm::dvec3> NormalSums = SumWeldedNormals(MeshIn, Welded);

    if (MeshIn.ExtraVertices.size() != VertexCount) {
        MeshIn.ExtraVertices.assign(VertexCount, asset::ExtraMeshVertex{});
    }
    for (usize VIndex = 0; VIndex < VertexCount; ++VIndex) {
        const glm::dvec3& Sum = NormalSums[Welded.WeldOfVertex[VIndex]];
        const auto& Fallback = MeshIn.Vertices[VIndex].Normal;
        const core::Vec3 Smoothed = (glm::dot(Sum, Sum) > 1e-20) ? core::Vec3{glm::normalize(Sum)}
                                                                 : core::Vec3{Fallback[0], Fallback[1], Fallback[2]};
        MeshIn.ExtraVertices[VIndex].OutlineNormalOctahedral = EncodeOctahedralNormal(Smoothed);
    }
    MeshIn.VertexFlags |= asset::MeshVertexFlags::HasExtraStream | asset::MeshVertexFlags::HasOutlineNormal;
}

namespace {

struct MeshStreamLayout {
    bool HasExtra = false;
    bool HasSkin = false;
    bool HasMorph = false;
    u32 MorphTargetCount = 0;
};

[[nodiscard]] MeshStreamLayout ReadStreamLayout(const RawMeshCookInput& Input) {
    MeshStreamLayout Layout;
    Layout.HasExtra = (Input.VertexFlags & asset::MeshVertexFlags::HasExtraStream) != 0 &&
        Input.ExtraVertices.size() == Input.Vertices.size();
    Layout.HasSkin = (Input.VertexFlags & asset::MeshVertexFlags::HasSkinning) != 0 &&
        Input.SkinVertices.size() == Input.Vertices.size();
    Layout.MorphTargetCount = static_cast<u32>(Input.MorphTargetNames.size());
    Layout.HasMorph = (Input.VertexFlags & asset::MeshVertexFlags::HasMorphTargets) != 0 &&
        Layout.MorphTargetCount > 0u && Layout.MorphTargetCount <= 512u &&
        Input.MorphDeltas.size() == static_cast<usize>(Layout.MorphTargetCount) * Input.Vertices.size();
    return Layout;
}

// A 16-byte deterministic hash per input vertex across all morph targets, so meshopt_generateVertexRemapMulti stays
// well within meshoptimizer's 256-byte stream cap even on 50+ blendshape VRM/VRoid face meshes while preserving split
// morph seams.
[[nodiscard]] std::vector<core::Uuid> HashMorphDeltasPerVertex(const RawMeshCookInput& Input, u32 MorphTargetCount) {
    std::vector<core::Uuid> Hashes(Input.Vertices.size());
    std::vector<asset::MorphDeltaVertexBinary> GatherSlice(MorphTargetCount);
    for (usize VIndex = 0; VIndex < Input.Vertices.size(); ++VIndex) {
        for (u32 TIndex = 0; TIndex < MorphTargetCount; ++TIndex) {
            GatherSlice[TIndex] = Input.MorphDeltas[static_cast<usize>(TIndex) * Input.Vertices.size() + VIndex];
        }
        const std::span<const u8> RawBytes = core::BytesOfArray(GatherSlice);
        Hashes[VIndex] = asset::ComputeContentHash128(RawBytes);
    }
    return Hashes;
}

// Index-aligned vertex streams; the optional ones are empty when the layout lacks them. OriginalIndex is each vertex's
// input vertex (morph meshes only, to find its morph deltas); MorphHash only feeds the vertex remap.
struct MeshVertexStreams {
    std::vector<asset::PbrStaticVertex> Base;
    std::vector<asset::ExtraMeshVertex> Extra;
    std::vector<asset::SkinnedVertexBinary> Skin;
    std::vector<core::Uuid> MorphHash;
    std::vector<u32> OriginalIndex;
};

[[nodiscard]] core::Result<MeshVertexStreams> GatherSubmeshVertices(
    const RawMeshCookInput& Input,
    const MeshStreamLayout& Layout,
    const RawSubmeshInput& Sub,
    const std::vector<core::Uuid>& SourceVertexMorphHashes
) {
    MeshVertexStreams Streams;
    Streams.Base.reserve(Sub.IndexCount);
    if (Layout.HasExtra) {
        Streams.Extra.reserve(Sub.IndexCount);
    }
    if (Layout.HasSkin) {
        Streams.Skin.reserve(Sub.IndexCount);
    }
    if (Layout.HasMorph) {
        Streams.MorphHash.reserve(Sub.IndexCount);
        Streams.OriginalIndex.reserve(Sub.IndexCount);
    }
    for (u32 Offset = 0; Offset < Sub.IndexCount; ++Offset) {
        const u32 SourceVertexIndex = Input.Indices[Sub.FirstIndex + Offset];
        if (SourceVertexIndex >= Input.Vertices.size()) {
            return core::Fail(core::ErrorCode::InvalidData, "Mesh index out of vertex bounds");
        }
        Streams.Base.push_back(Input.Vertices[SourceVertexIndex]);
        if (Layout.HasExtra) {
            Streams.Extra.push_back(Input.ExtraVertices[SourceVertexIndex]);
        }
        if (Layout.HasSkin) {
            Streams.Skin.push_back(Input.SkinVertices[SourceVertexIndex]);
        }
        if (Layout.HasMorph) {
            Streams.MorphHash.push_back(SourceVertexMorphHashes[SourceVertexIndex]);
            Streams.OriginalIndex.push_back(SourceVertexIndex);
        }
    }
    return Streams;
}

// Tangents as glTF 2.0 asks for (MikkTSpace), which is what normal maps are baked with. Corners holds three vertices
// per triangle and SourceVertices the vertex each came from: corners of one vertex keep one tangent unless its
// triangles mirror the texture or turn it by more than 5 degrees, because every further tangent costs a vertex.
void GenerateTangents(std::vector<asset::PbrStaticVertex>& Corners, std::span<const u32> SourceVertices) {
    const f32 MinSharedCosine = std::cos(glm::radians(5.0f));
    std::vector<core::Vec4> Tangents(Corners.size());
    constexpr usize Stride = sizeof(asset::PbrStaticVertex);
    meshopt_generateTangents(
        &Tangents[0].x,
        nullptr,
        Corners.size(),
        Corners[0].Position.data(),
        Corners.size(),
        Stride,
        Corners[0].Normal.data(),
        Stride,
        Corners[0].Uv0.data(),
        Stride,
        meshopt_TangentCompatible | meshopt_TangentZeroFallback
    );
    std::unordered_map<u32, std::vector<core::Vec4>> TangentsOfVertex;
    for (const auto& [Vertex, Source, Made] : std::views::zip(Corners, SourceVertices, Tangents)) {
        core::Vec3 Direction{Made};
        if (Direction == core::Vec3{0.0f}) {
            const core::Vec3 Normal = glm::make_vec3(Vertex.Normal.data());
            const core::Vec3 Across = std::abs(Normal.y) < 0.99f ? core::Axis::Up : core::Axis::Right;
            Direction = core::SafeNormalize(glm::cross(Across, Normal), core::Axis::Right);
        }
        // glTF's V points down the image, a normal map's Y up.
        const core::Vec4 Tangent{Direction, -Made.w};
        std::vector<core::Vec4>& Kept = TangentsOfVertex[Source];
        auto Shared = std::ranges::find_if(Kept, [&](const core::Vec4& Other) {
            return Other.w == Tangent.w && glm::dot(core::Vec3{Other}, Direction) >= MinSharedCosine;
        });
        if (Shared == Kept.end()) {
            Shared = Kept.insert(Kept.end(), Tangent);
        }
        Vertex.Tangent = {Shared->x, Shared->y, Shared->z, Shared->w};
    }
}

[[nodiscard]] usize BuildUniqueVertexRemap(
    MeshVertexStreams& Streams,
    const MeshStreamLayout& Layout,
    std::vector<u32>& Remap
) {
    const usize VertexCount = Streams.Base.size();
    Remap.resize(VertexCount);
    if (!Layout.HasExtra && !Layout.HasSkin && !Layout.HasMorph) {
        return meshopt_generateVertexRemap(
            Remap.data(),
            nullptr,
            VertexCount,
            Streams.Base.data(),
            VertexCount,
            sizeof(asset::PbrStaticVertex)
        );
    }
    std::vector<meshopt_Stream> RemapStreams;
    RemapStreams.push_back(
        meshopt_Stream{
            .data = Streams.Base.data(),
            .size = sizeof(asset::PbrStaticVertex),
            .stride = sizeof(asset::PbrStaticVertex),
        }
    );
    if (Layout.HasExtra) {
        RemapStreams.push_back(
            meshopt_Stream{
                .data = Streams.Extra.data(),
                .size = sizeof(asset::ExtraMeshVertex),
                .stride = sizeof(asset::ExtraMeshVertex),
            }
        );
    }
    if (Layout.HasSkin) {
        RemapStreams.push_back(
            meshopt_Stream{
                .data = Streams.Skin.data(),
                .size = sizeof(asset::SkinnedVertexBinary),
                .stride = sizeof(asset::SkinnedVertexBinary),
            }
        );
    }
    if (Layout.HasMorph) {
        RemapStreams.push_back(
            meshopt_Stream{
                .data = Streams.MorphHash.data(),
                .size = sizeof(core::Uuid),
                .stride = sizeof(core::Uuid),
            }
        );
    }
    return meshopt_generateVertexRemapMulti(
        Remap.data(),
        nullptr,
        VertexCount,
        VertexCount,
        RemapStreams.data(),
        RemapStreams.size()
    );
}

template <typename VertexType>
[[nodiscard]] std::vector<VertexType> RemapStream(
    const std::vector<VertexType>& Source,
    const std::vector<u32>& Remap,
    usize NewVertexCount
) {
    std::vector<VertexType> Remapped(NewVertexCount);
    meshopt_remapVertexBuffer(Remapped.data(), Source.data(), Source.size(), sizeof(VertexType), Remap.data());
    return Remapped;
}

[[nodiscard]] MeshVertexStreams RemapKeptStreams(
    const MeshVertexStreams& Source,
    const MeshStreamLayout& Layout,
    const std::vector<u32>& Remap,
    usize NewVertexCount
) {
    MeshVertexStreams Remapped;
    Remapped.Base = RemapStream(Source.Base, Remap, NewVertexCount);
    if (Layout.HasExtra) {
        Remapped.Extra = RemapStream(Source.Extra, Remap, NewVertexCount);
    }
    if (Layout.HasSkin) {
        Remapped.Skin = RemapStream(Source.Skin, Remap, NewVertexCount);
    }
    if (Layout.HasMorph) {
        Remapped.OriginalIndex = RemapStream(Source.OriginalIndex, Remap, NewVertexCount);
    }
    return Remapped;
}

// The coarsest level's vertices come first, so a far character is deformed by its first vertices alone.
[[nodiscard]] std::vector<u32> MakeCoarsestFirstVertexRemap(
    const asset::SubmeshBinaryDescription& Submesh,
    std::span<const u32> MergedIndices,
    usize VertexCount
) {
    std::vector<u32> CoarsestFirst;
    for (u32 Lod = Submesh.LodCount; Lod-- > 0u;) {
        const auto Indices = MergedIndices.subspan(Submesh.Lods[Lod].FirstIndex, Submesh.Lods[Lod].IndexCount);
        CoarsestFirst.insert(CoarsestFirst.end(), Indices.begin(), Indices.end());
    }
    std::vector<u32> Remap(VertexCount);
    meshopt_optimizeVertexFetchRemap(Remap.data(), CoarsestFirst.data(), CoarsestFirst.size(), VertexCount);
    return Remap;
}

struct MergedMesh {
    MeshVertexStreams Vertices;
    std::vector<u32> Indices;
    std::vector<asset::SubmeshBinaryDescription> Submeshes;
};

// One flag per vertex: 1 when a morph target moves it. A level is simplified at rest, so its error says nothing about
// a vertex that moves; such a vertex stays in every level.
[[nodiscard]] std::vector<u8> FindMorphedVertices(
    const RawMeshCookInput& Input,
    const MeshStreamLayout& Layout,
    const MeshVertexStreams& Vertices
) {
    std::vector<u8> Moved(Vertices.Base.size(), 0u);
    const u32 TargetCount = Layout.HasMorph ? Layout.MorphTargetCount : 0u;
    for (usize Index = 0; Index < Moved.size(); ++Index) {
        for (u32 Target = 0; Target < TargetCount; ++Target) {
            const usize Delta = static_cast<usize>(Target) * Input.Vertices.size() + Vertices.OriginalIndex[Index];
            if (Input.MorphDeltas[Delta].DeltaPosition != std::array<f32, 3>{}) {
                Moved[Index] = 1u;
            }
        }
    }
    return Moved;
}

[[nodiscard]] f32 LongestUvRange(const std::vector<asset::PbrStaticVertex>& Vertices) {
    f32 Longest = 0.0f;
    for (usize Axis = 0; Axis < 2u; ++Axis) {
        const auto [Low, High] = std::ranges::minmax(Vertices | std::views::transform([Axis](const auto& Vertex) {
                                                         return Vertex.Uv0[Axis];
                                                     }));
        Longest = std::max(Longest, High - Low);
    }
    return Longest;
}

void AppendSimplifiedLods(
    const std::vector<u32>& Lod0Indices,
    const std::vector<asset::PbrStaticVertex>& Vertices,
    const std::vector<u8>& Kept,
    asset::SubmeshBinaryDescription& SubDescription,
    std::vector<u32>& MergedIndices
) {
    constexpr std::array<f32, 3> LodRatios = {0.5f, 0.25f, 0.125f};
    constexpr std::array<f32, 3> MaxErrors = {0.02f, 0.05f, 0.10f};
    const usize VertexCount = Vertices.size();
    // The error also counts normals that turn and texture coordinates that shift. It is relative to the longest side of
    // the mesh, so a shift by the whole range of the coordinates counts as much as one by that side.
    constexpr f32 NormalWeight = 0.5f;
    // A flat color often puts every vertex on one texel. No shift shows there, and a weight would only blow up rounding
    // errors until they stop the simplifier.
    constexpr f32 OneTexelUv = 1.0f / 8192.0f;
    const f32 UvRange = LongestUvRange(Vertices);
    const f32 UvWeight = UvRange > OneTexelUv ? 1.0f / UvRange : 0.0f;
    const std::array<f32, 9> AttributeWeights =
        {NormalWeight, NormalWeight, NormalWeight, 0.0f, 0.0f, 0.0f, 0.0f, UvWeight, UvWeight};
    static_assert(
        offsetof(asset::PbrStaticVertex, Uv0) + sizeof(asset::PbrStaticVertex::Uv0) -
            offsetof(asset::PbrStaticVertex, Normal) ==
        sizeof(AttributeWeights)
    );
    for (u32 LodStep = 0; LodStep < 3u; ++LodStep) {
        const usize TargetIndices = std::max<usize>(
            12u,
            (static_cast<usize>(static_cast<f32>(Lod0Indices.size()) * LodRatios[LodStep]) / 3u) * 3u
        );
        std::vector<u32> Simplified(Lod0Indices.size());
        f32 LodError = 0.0f;
        const usize SimplifiedCount = meshopt_simplifyWithAttributes(
            Simplified.data(),
            Lod0Indices.data(),
            Lod0Indices.size(),
            Vertices[0].Position.data(),
            VertexCount,
            sizeof(asset::PbrStaticVertex),
            Vertices[0].Normal.data(),
            sizeof(asset::PbrStaticVertex),
            AttributeWeights.data(),
            AttributeWeights.size(),
            Kept.data(),
            TargetIndices,
            MaxErrors[LodStep],
            0u,
            &LodError
        );

        if (SimplifiedCount < 3u || SimplifiedCount >= SubDescription.Lods[SubDescription.LodCount - 1].IndexCount) {
            break;
        }
        Simplified.resize(SimplifiedCount);
        meshopt_optimizeVertexCache(Simplified.data(), Simplified.data(), SimplifiedCount, VertexCount);

        SubDescription.Lods[SubDescription.LodCount] = asset::MeshLodSliceBinary{
            .FirstIndex = static_cast<u32>(MergedIndices.size()),
            .IndexCount = static_cast<u32>(SimplifiedCount),
            .SimplifyErrorRelative = LodError,
        };
        ++SubDescription.LodCount;
        MergedIndices.insert(MergedIndices.end(), Simplified.begin(), Simplified.end());
    }
}

[[nodiscard]] core::Result<void> CookSubmesh(
    const RawMeshCookInput& Input,
    const MeshStreamLayout& Layout,
    const RawSubmeshInput& Sub,
    const std::vector<core::Uuid>& SourceVertexMorphHashes,
    bool GenerateLods,
    MergedMesh& Merged
) {
    core::Result<MeshVertexStreams> Gathered = GatherSubmeshVertices(Input, Layout, Sub, SourceVertexMorphHashes);
    if (!Gathered) {
        return core::Fail(std::move(Gathered).error());
    }
    MeshVertexStreams& SubVertices = *Gathered;
    if (Sub.NeedsTangents) {
        GenerateTangents(SubVertices.Base, std::span(Input.Indices).subspan(Sub.FirstIndex, Sub.IndexCount));
    }

    std::vector<u32> Remap;
    const usize UniqueVertexCount = BuildUniqueVertexRemap(SubVertices, Layout, Remap);
    std::vector<u32> Lod0Indices(SubVertices.Base.size());
    meshopt_remapIndexBuffer(Lod0Indices.data(), nullptr, SubVertices.Base.size(), Remap.data());
    const MeshVertexStreams Unique = RemapKeptStreams(SubVertices, Layout, Remap, UniqueVertexCount);

    meshopt_optimizeVertexCache(Lod0Indices.data(), Lod0Indices.data(), Lod0Indices.size(), UniqueVertexCount);
    meshopt_optimizeOverdraw(
        Lod0Indices.data(),
        Lod0Indices.data(),
        Lod0Indices.size(),
        Unique.Base[0].Position.data(),
        UniqueVertexCount,
        sizeof(asset::PbrStaticVertex),
        1.05f
    );

    asset::SubmeshBinaryDescription SubDescription{};
    SubDescription.BaseVertex = static_cast<u32>(Merged.Vertices.Base.size());
    SubDescription.VertexCount = static_cast<u32>(UniqueVertexCount);
    SubDescription.MaterialSlot = Sub.MaterialSlot;
    SubDescription.LodCount = 1;
    ComputeBoundsForIndices(
        Unique.Base,
        Lod0Indices,
        SubDescription.BoundsMin,
        SubDescription.BoundsMax,
        SubDescription.BoundingSphere
    );
    SubDescription.Lods[0] = asset::MeshLodSliceBinary{
        .FirstIndex = static_cast<u32>(Merged.Indices.size()),
        .IndexCount = static_cast<u32>(Lod0Indices.size()),
        .SimplifyErrorRelative = 0.0f,
    };
    Merged.Indices.insert(Merged.Indices.end(), Lod0Indices.begin(), Lod0Indices.end());
    if (GenerateLods && Lod0Indices.size() >= 36u) {
        AppendSimplifiedLods(
            Lod0Indices,
            Unique.Base,
            FindMorphedVertices(Input, Layout, Unique),
            SubDescription,
            Merged.Indices
        );
    }

    const std::vector<u32> FetchRemap = MakeCoarsestFirstVertexRemap(SubDescription, Merged.Indices, UniqueVertexCount);
    const std::span<u32> Indices = std::span(Merged.Indices).subspan(SubDescription.Lods[0].FirstIndex);
    meshopt_remapIndexBuffer(Indices.data(), Indices.data(), Indices.size(), FetchRemap.data());
    const MeshVertexStreams Optimized = RemapKeptStreams(Unique, Layout, FetchRemap, UniqueVertexCount);

    MeshVertexStreams& Into = Merged.Vertices;
    Into.Base.insert(Into.Base.end(), Optimized.Base.begin(), Optimized.Base.end());
    if (Layout.HasExtra) {
        Into.Extra.insert(Into.Extra.end(), Optimized.Extra.begin(), Optimized.Extra.end());
    }
    if (Layout.HasSkin) {
        Into.Skin.insert(Into.Skin.end(), Optimized.Skin.begin(), Optimized.Skin.end());
    }
    if (Layout.HasMorph) {
        Into.OriginalIndex
            .insert(Into.OriginalIndex.end(), Optimized.OriginalIndex.begin(), Optimized.OriginalIndex.end());
    }
    Merged.Submeshes.push_back(SubDescription);
    return {};
}

struct CookedMorphTargets {
    std::vector<asset::MorphTargetBinaryDescription> Table;
    std::string NameBlob;
    std::vector<asset::MorphDeltaVertexBinary> Deltas;
    f32 MaxRadiusPadding = 0.0f;
};

[[nodiscard]] CookedMorphTargets GatherMorphTargets(
    const RawMeshCookInput& Input,
    u32 MorphTargetCount,
    const MeshVertexStreams& MergedVertices
) {
    CookedMorphTargets Morphs;
    Morphs.Table.resize(MorphTargetCount);
    for (u32 TIndex = 0; TIndex < MorphTargetCount; ++TIndex) {
        asset::MorphTargetBinaryDescription& Description = Morphs.Table[TIndex];
        Description.NameOffset = static_cast<u32>(Morphs.NameBlob.size());
        Description.NameLength = static_cast<u32>(Input.MorphTargetNames[TIndex].size());
        Morphs.NameBlob.append(Input.MorphTargetNames[TIndex]);
        if (TIndex < Input.DefaultMorphWeights.size() && std::isfinite(Input.DefaultMorphWeights[TIndex])) {
            Description.DefaultWeight = Input.DefaultMorphWeights[TIndex];
        }
    }
    const usize VertexCount = MergedVertices.Base.size();
    Morphs.Deltas.resize(static_cast<usize>(MorphTargetCount) * VertexCount);
    for (usize GlobalV = 0; GlobalV < VertexCount; ++GlobalV) {
        const u32 OriginalV = MergedVertices.OriginalIndex[GlobalV];
        for (u32 TIndex = 0; TIndex < MorphTargetCount; ++TIndex) {
            const asset::MorphDeltaVertexBinary& Delta =
                Input.MorphDeltas[static_cast<usize>(TIndex) * Input.Vertices.size() + OriginalV];
            Morphs.Deltas[static_cast<usize>(TIndex) * VertexCount + GlobalV] = Delta;
            const f32 Magnitude = std::sqrt(
                Delta.DeltaPosition[0] * Delta.DeltaPosition[0] + Delta.DeltaPosition[1] * Delta.DeltaPosition[1] +
                Delta.DeltaPosition[2] * Delta.DeltaPosition[2]
            );
            Morphs.MaxRadiusPadding = std::max(Morphs.MaxRadiusPadding, Magnitude);
        }
    }
    return Morphs;
}

// The mesh and submesh bounds: grown by the largest morph delta, and much looser for skinned meshes, whose limbs move.
void ComputeCookedBounds(
    const MergedMesh& Merged,
    bool HasSkin,
    f32 MaxMorphRadiusPadding,
    asset::MeshHeaderBinaryDescription& Header,
    std::vector<asset::SubmeshBinaryDescription>& Submeshes
) {
    std::vector<u32> AllVertexSequence(Merged.Vertices.Base.size());
    for (usize Index = 0; Index < AllVertexSequence.size(); ++Index) {
        AllVertexSequence[Index] = static_cast<u32>(Index);
    }
    ComputeBoundsForIndices(
        Merged.Vertices.Base,
        AllVertexSequence,
        Header.BoundsMin,
        Header.BoundsMax,
        Header.BoundingSphere
    );
    Header.BoundingSphere[3] += MaxMorphRadiusPadding;
    for (asset::SubmeshBinaryDescription& Sub : Submeshes) {
        Sub.BoundingSphere[3] += MaxMorphRadiusPadding;
    }
    if (HasSkin) {
        // Conservative radius inflation around whole-mesh center so articulated limbs and
        // multi-submesh accessories never get falsely frustum/shadow culled.
        Header.BoundingSphere[3] = Header.BoundingSphere[3] * 1.45f + 0.45f;
        for (asset::SubmeshBinaryDescription& Sub : Submeshes) {
            Sub.BoundingSphere[0] = Header.BoundingSphere[0];
            Sub.BoundingSphere[1] = Header.BoundingSphere[1];
            Sub.BoundingSphere[2] = Header.BoundingSphere[2];
            Sub.BoundingSphere[3] = std::max(Header.BoundingSphere[3], Sub.BoundingSphere[3] * 1.45f + 0.45f);
        }
    }
}

[[nodiscard]] std::vector<asset::AssetChunkWriteInput> MakeMeshChunks(
    const CookedMesh& Result,
    const std::vector<asset::SubmeshBinaryDescription>& Submeshes,
    const MergedMesh& Merged,
    const MeshStreamLayout& Layout,
    const CookedMorphTargets& Morphs,
    const asset::MeshEmissionBinary& Emission,
    const std::string& MaterialJsonString
) {
    std::vector<asset::AssetChunkWriteInput> Chunks;
    const auto Add = [&Chunks](u32 ChunkId, std::span<const u8> Payload) {
        Chunks.push_back(asset::AssetChunkWriteInput{.ChunkId = ChunkId, .Payload = Payload});
    };
    Add(asset::ChunkMeshHeader, core::BytesOf(Result.Header));
    Add(asset::ChunkSubmeshTable, core::BytesOfArray(Submeshes));
    Add(asset::ChunkVertexBase, core::BytesOfArray(Merged.Vertices.Base));
    if (Layout.HasExtra) {
        Add(asset::ChunkVertexExtra, core::BytesOfArray(Merged.Vertices.Extra));
    }
    if (Layout.HasSkin) {
        Add(asset::ChunkVertexSkin, core::BytesOfArray(Merged.Vertices.Skin));
    }
    if (Layout.HasMorph) {
        Add(asset::ChunkMorphTargetTable, core::BytesOfArray(Morphs.Table));
        if (!Morphs.NameBlob.empty()) {
            Add(asset::ChunkMorphTargetNames, core::TextBytes(Morphs.NameBlob));
        }
        Add(asset::ChunkVertexMorph, core::BytesOfArray(Morphs.Deltas));
    }
    Add(asset::ChunkIndexU32, core::BytesOfArray(Merged.Indices));
    if (Emission.AreaM2 > 0.0f) {
        Add(asset::ChunkMeshEmission, core::BytesOf(Emission));
    }
    if (!MaterialJsonString.empty()) {
        Add(asset::ChunkMaterialRefTable, core::TextBytes(MaterialJsonString));
    }
    return Chunks;
}

// The flags of the streams that the cooked mesh really has.
[[nodiscard]] u32 FindCookedVertexFlags(const RawMeshCookInput& Input, const MeshStreamLayout& Layout) {
    u32 Flags = asset::MeshVertexFlags::None;
    if (Layout.HasExtra) {
        Flags |= Input.VertexFlags &
            (asset::MeshVertexFlags::HasExtraStream | asset::MeshVertexFlags::HasColor0 |
             asset::MeshVertexFlags::HasTextureCoordinate1 | asset::MeshVertexFlags::HasOutlineNormal);
    }
    if (Layout.HasSkin) {
        Flags |= asset::MeshVertexFlags::HasSkinning;
    }
    if (Layout.HasMorph) {
        Flags |= asset::MeshVertexFlags::HasMorphTargets;
    }
    return Flags;
}

}  // namespace

core::Result<CookedMesh> CookMeshData(const RawMeshCookInput& Input, const core::Uuid& SourceHash, bool GenerateLods) {
    CookedMesh Result{};
    if (Input.Vertices.empty() || Input.Indices.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "Mesh has empty vertices or indices");
    }

    const MeshStreamLayout Layout = ReadStreamLayout(Input);
    const std::vector<core::Uuid> SourceVertexMorphHashes =
        Layout.HasMorph ? HashMorphDeltasPerVertex(Input, Layout.MorphTargetCount) : std::vector<core::Uuid>{};

    const RawSubmeshInput WholeMesh{
        .FirstIndex = 0,
        .IndexCount = static_cast<u32>(Input.Indices.size()),
        .MaterialSlot = 0,
    };
    const std::span<const RawSubmeshInput> SubmeshInputs = Input.Submeshes.empty()
        ? std::span<const RawSubmeshInput>(&WholeMesh, 1u)
        : std::span<const RawSubmeshInput>(Input.Submeshes);

    MergedMesh Merged;
    Merged.Submeshes.reserve(SubmeshInputs.size());
    for (const RawSubmeshInput& Sub : SubmeshInputs) {
        if (Sub.IndexCount < 3 || (Sub.IndexCount % 3u) != 0u ||
            static_cast<usize>(Sub.FirstIndex) + Sub.IndexCount > Input.Indices.size()) {
            continue;
        }
        if (core::Result<void> Cooked = CookSubmesh(Input, Layout, Sub, SourceVertexMorphHashes, GenerateLods, Merged);
            !Cooked) {
            return core::Fail(std::move(Cooked).error());
        }
    }
    if (Merged.Submeshes.empty() || Merged.Vertices.Base.empty() || Merged.Indices.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "No valid submeshes produced during cooking");
    }

    const CookedMorphTargets Morphs =
        Layout.HasMorph ? GatherMorphTargets(Input, Layout.MorphTargetCount, Merged.Vertices) : CookedMorphTargets{};

    Result.Header.TotalVertexCount = static_cast<u32>(Merged.Vertices.Base.size());
    Result.Header.TotalIndexCount = static_cast<u32>(Merged.Indices.size());
    Result.Header.SubmeshCount = static_cast<u32>(Merged.Submeshes.size());
    Result.Header.VertexFlags = FindCookedVertexFlags(Input, Layout);
    Result.Header.MorphTargetCount = Layout.HasMorph ? Layout.MorphTargetCount : 0u;
    std::vector<asset::SubmeshBinaryDescription> CookedSubmeshes = Merged.Submeshes;
    ComputeCookedBounds(Merged, Layout.HasSkin, Morphs.MaxRadiusPadding, Result.Header, CookedSubmeshes);
    Result.Submeshes = CookedSubmeshes;

    std::string MaterialJsonString;
    if (!Input.MaterialSlotPaths.empty()) {
        const core::Json MaterialSlotArray = Input.MaterialSlotPaths;
        MaterialJsonString = core::ToCompactJsonText(MaterialSlotArray);
    }

    const std::vector<asset::AssetChunkWriteInput> Chunks =
        MakeMeshChunks(Result, CookedSubmeshes, Merged, Layout, Morphs, Input.Emission, MaterialJsonString);
    core::Result<asset::SerializedAssetContainer> Container =
        asset::SerializeAssetContainer(asset::AssetKind::Mesh, SourceHash, Chunks);
    if (!Container) {
        return core::Fail(Container.error().WithContext("mesh container"));
    }
    Result.ContainerBytes = std::move(Container->Bytes);
    Result.ContentHash = Container->ContentHash;

    return Result;
}

}  // namespace plana::cooker
