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
#include <format>
#include <limits>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

#include "plana/asset/AssetFormat.h"
#include "plana/core/ByteIo.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Math.h"

// CookMeshData and the inverted-hull outline normals, declared in GltfCooker.h: mesh optimization, LODs, bounds
// and the Mesh .passet container, whatever the source format (the glTF mesh stage is GltfMeshCooker.cpp).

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
    const f32 LengthSquared = glm::dot(Normal, Normal);
    core::Vec3 N = (LengthSquared > 1e-12f && std::isfinite(LengthSquared)) ? (Normal / std::sqrt(LengthSquared))
                                                                            : core::Vec3{0.0f, 1.0f, 0.0f};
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
    const f32 Fold = std::max(-N.z, 0.0f);
    N.x += (N.x >= 0.0f) ? -Fold : Fold;
    N.y += (N.y >= 0.0f) ? -Fold : Fold;
    return glm::normalize(N);
}

void ComputeSmoothedOutlineNormals(RawMeshCookInput& MeshIn) {
    const usize VertexCount = MeshIn.Vertices.size();
    if (VertexCount == 0u || MeshIn.Indices.size() < 3u) {
        return;
    }

    // Weld vertices by quantized position so hard edges, UV seams, and split material borders
    // share one averaged normal (inverted-hull outlines stay closed instead of cracking open).
    struct QuantizedKey {
        i64 X = 0;
        i64 Y = 0;
        i64 Z = 0;
        constexpr bool operator==(const QuantizedKey&) const noexcept = default;
    };
    struct QuantizedKeyHash {
        usize operator()(const QuantizedKey& Key) const noexcept {
            // FNV-1a style mix over the three quantized coordinates (offset basis and prime of 64-bit FNV).
            u64 Hash = 14695981039346656037ULL;
            for (const i64 Part : {Key.X, Key.Y, Key.Z}) {
                Hash ^= static_cast<u64>(Part);
                Hash *= 1099511628211ULL;
            }
            return static_cast<usize>(Hash);
        }
    };
    constexpr f64 QuantScale = 1.0e5;
    const auto MakeKey = [](const std::array<f32, 3>& Position) {
        return QuantizedKey{
            .X = static_cast<i64>(std::llround(static_cast<f64>(Position[0]) * QuantScale)),
            .Y = static_cast<i64>(std::llround(static_cast<f64>(Position[1]) * QuantScale)),
            .Z = static_cast<i64>(std::llround(static_cast<f64>(Position[2]) * QuantScale)),
        };
    };

    std::unordered_map<QuantizedKey, u32, QuantizedKeyHash> WeldLookup;
    WeldLookup.reserve(VertexCount);
    std::vector<u32> WeldIndex(VertexCount, 0u);
    u32 WeldCount = 0u;
    for (usize VIndex = 0; VIndex < VertexCount; ++VIndex) {
        const auto [It, Inserted] = WeldLookup.try_emplace(MakeKey(MeshIn.Vertices[VIndex].Position), WeldCount);
        if (Inserted) {
            ++WeldCount;
        }
        WeldIndex[VIndex] = It->second;
    }

    std::vector<glm::dvec3> Accumulated(WeldCount, glm::dvec3{0.0});
    const auto PositionOf = [&MeshIn](u32 Index) {
        const auto& Position = MeshIn.Vertices[Index].Position;
        return glm::dvec3{Position[0], Position[1], Position[2]};
    };
    for (usize Triangle = 0; Triangle + 2u < MeshIn.Indices.size(); Triangle += 3u) {
        const std::array<u32, 3> Corner = {
            MeshIn.Indices[Triangle],
            MeshIn.Indices[Triangle + 1u],
            MeshIn.Indices[Triangle + 2u]
        };
        if (Corner[0] >= VertexCount || Corner[1] >= VertexCount || Corner[2] >= VertexCount) {
            continue;
        }
        const std::array<glm::dvec3, 3> Position = {
            PositionOf(Corner[0]),
            PositionOf(Corner[1]),
            PositionOf(Corner[2])
        };
        const glm::dvec3 FaceCross = glm::cross(Position[1] - Position[0], Position[2] - Position[0]);
        const f64 FaceLength = glm::length(FaceCross);
        if (!(FaceLength > 1e-14)) {
            continue;
        }
        const glm::dvec3 FaceNormal = FaceCross / FaceLength;
        for (usize CornerIndex = 0; CornerIndex < 3u; ++CornerIndex) {
            const glm::dvec3 EdgeA = Position[(CornerIndex + 1u) % 3u] - Position[CornerIndex];
            const glm::dvec3 EdgeB = Position[(CornerIndex + 2u) % 3u] - Position[CornerIndex];
            const f64 LengthA = glm::length(EdgeA);
            const f64 LengthB = glm::length(EdgeB);
            if (!(LengthA > 1e-12) || !(LengthB > 1e-12)) {
                continue;
            }
            const f64 CosAngle = std::clamp(glm::dot(EdgeA, EdgeB) / (LengthA * LengthB), -1.0, 1.0);
            Accumulated[WeldIndex[Corner[CornerIndex]]] += FaceNormal * std::acos(CosAngle);
        }
    }

    if (MeshIn.ExtraVertices.size() != VertexCount) {
        MeshIn.ExtraVertices.assign(VertexCount, asset::ExtraMeshVertex{});
    }
    for (usize VIndex = 0; VIndex < VertexCount; ++VIndex) {
        const glm::dvec3& Sum = Accumulated[WeldIndex[VIndex]];
        const auto& Fallback = MeshIn.Vertices[VIndex].Normal;
        const core::Vec3 Smoothed = (glm::dot(Sum, Sum) > 1e-20) ? core::Vec3{glm::normalize(Sum)}
                                                                 : core::Vec3{Fallback[0], Fallback[1], Fallback[2]};
        MeshIn.ExtraVertices[VIndex].CustomFlags = EncodeOctahedralNormal(Smoothed);
    }
    MeshIn.VertexFlags |= asset::MeshVertexFlags::HasExtraStream | asset::MeshVertexFlags::HasOutlineNormal;
}

namespace {

// Which optional vertex streams the input carries in full (a stream of the wrong length is dropped).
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

// Every vertex of the submesh, one per index (unindexed), so each submesh is self-contained for clean LOD
// simplification and vertex fetch locality.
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

// Fills Remap so vertices equal in every stream share one index; returns the number of unique vertices.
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

// The streams the cooked mesh keeps (all but MorphHash), each moved through Remap.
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

// All submeshes cooked so far: their vertices and indices back to back, and the submesh table.
struct MergedMesh {
    MeshVertexStreams Vertices;
    std::vector<u32> Indices;
    std::vector<asset::SubmeshBinaryDescription> Submeshes;
};

// Adds up to three simplified LODs (1/2, 1/4, 1/8 of the triangles) after LOD0, stopping when one fails to shrink.
void AppendSimplifiedLods(
    const std::vector<u32>& Lod0Indices,
    const std::vector<asset::PbrStaticVertex>& Vertices,
    asset::SubmeshBinaryDescription& SubDescription,
    std::vector<u32>& MergedIndices
) {
    constexpr std::array<f32, 3> LodRatios = {0.5f, 0.25f, 0.125f};
    constexpr std::array<f32, 3> MaxErrors = {0.02f, 0.05f, 0.10f};
    const usize VertexCount = Vertices.size();
    for (u32 LodStep = 0; LodStep < 3u; ++LodStep) {
        const usize TargetIndices = std::max<usize>(
            12u,
            (static_cast<usize>(static_cast<f32>(Lod0Indices.size()) * LodRatios[LodStep]) / 3u) * 3u
        );
        std::vector<u32> Simplified(Lod0Indices.size());
        f32 LodError = 0.0f;
        const usize SimplifiedCount = meshopt_simplify(
            Simplified.data(),
            Lod0Indices.data(),
            Lod0Indices.size(),
            Vertices[0].Position.data(),
            VertexCount,
            sizeof(asset::PbrStaticVertex),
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
            .ScreenError = LodError,
        };
        ++SubDescription.LodCount;
        MergedIndices.insert(MergedIndices.end(), Simplified.begin(), Simplified.end());
    }
}

// Welds, optimizes (vertex cache, overdraw, vertex fetch) and LODs one submesh, then appends it to Merged.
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

    std::vector<u32> Remap;
    const usize UniqueVertexCount = BuildUniqueVertexRemap(SubVertices, Layout, Remap);
    std::vector<u32> Lod0Indices(SubVertices.Base.size());
    meshopt_remapIndexBuffer(Lod0Indices.data(), nullptr, SubVertices.Base.size(), Remap.data());
    const MeshVertexStreams Unique = RemapKeptStreams(SubVertices, Layout, Remap, UniqueVertexCount);

    // Optimize LOD0 for GPU vertex cache & overdraw, then reorder vertex fetch across streams.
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
    std::vector<u32> FetchRemap(UniqueVertexCount);
    const usize FinalVertexCount =
        meshopt_optimizeVertexFetchRemap(FetchRemap.data(), Lod0Indices.data(), Lod0Indices.size(), UniqueVertexCount);
    meshopt_remapIndexBuffer(Lod0Indices.data(), Lod0Indices.data(), Lod0Indices.size(), FetchRemap.data());
    const MeshVertexStreams Optimized = RemapKeptStreams(Unique, Layout, FetchRemap, FinalVertexCount);

    asset::SubmeshBinaryDescription SubDescription{};
    SubDescription.BaseVertex = static_cast<u32>(Merged.Vertices.Base.size());
    SubDescription.VertexCount = static_cast<u32>(FinalVertexCount);
    SubDescription.MaterialSlot = Sub.MaterialSlot;
    SubDescription.LodCount = 1;
    ComputeBoundsForIndices(
        Optimized.Base,
        Lod0Indices,
        SubDescription.BoundsMin,
        SubDescription.BoundsMax,
        SubDescription.BoundingSphere
    );
    SubDescription.Lods[0] = asset::MeshLodSliceBinary{
        .FirstIndex = static_cast<u32>(Merged.Indices.size()),
        .IndexCount = static_cast<u32>(Lod0Indices.size()),
        .ScreenError = 0.0f,
    };
    Merged.Indices.insert(Merged.Indices.end(), Lod0Indices.begin(), Lod0Indices.end());
    if (GenerateLods && Lod0Indices.size() >= 36u) {
        AppendSimplifiedLods(Lod0Indices, Optimized.Base, SubDescription, Merged.Indices);
    }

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

// The morph target table, names and deltas in the cooked target-major layout, and how far any delta moves a vertex.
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

// The container chunks in their fixed order; the payloads point into the arguments, which must outlive the chunks.
[[nodiscard]] std::vector<asset::AssetChunkWriteInput> MakeMeshChunks(
    const CookedMesh& Result,
    const std::vector<asset::SubmeshBinaryDescription>& Submeshes,
    const MergedMesh& Merged,
    const MeshStreamLayout& Layout,
    const CookedMorphTargets& Morphs,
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
    if (!MaterialJsonString.empty()) {
        Add(asset::ChunkMaterialRefTable, core::TextBytes(MaterialJsonString));
    }
    return Chunks;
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

    std::vector<RawSubmeshInput> SubmeshInputs = Input.Submeshes;
    if (SubmeshInputs.empty()) {
        SubmeshInputs.push_back(
            RawSubmeshInput{
                .FirstIndex = 0,
                .IndexCount = static_cast<u32>(Input.Indices.size()),
                .MaterialSlot = 0,
            }
        );
    }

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

    u32 FinalVertexFlags = asset::MeshVertexFlags::None;
    if (Layout.HasExtra) {
        FinalVertexFlags |= Input.VertexFlags &
            (asset::MeshVertexFlags::HasExtraStream | asset::MeshVertexFlags::HasColor0 |
             asset::MeshVertexFlags::HasTextureCoordinate1 | asset::MeshVertexFlags::HasOutlineNormal);
    }
    if (Layout.HasSkin) {
        FinalVertexFlags |= asset::MeshVertexFlags::HasSkinning;
    }
    if (Layout.HasMorph) {
        FinalVertexFlags |= asset::MeshVertexFlags::HasMorphTargets;
    }

    Result.Header.TotalVertexCount = static_cast<u32>(Merged.Vertices.Base.size());
    Result.Header.TotalIndexCount = static_cast<u32>(Merged.Indices.size());
    Result.Header.SubmeshCount = static_cast<u32>(Merged.Submeshes.size());
    Result.Header.MaterialSlotCount = static_cast<u32>(Input.MaterialSlotPaths.size());
    Result.Header.VertexFlags = FinalVertexFlags;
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
        MakeMeshChunks(Result, CookedSubmeshes, Merged, Layout, Morphs, MaterialJsonString);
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
