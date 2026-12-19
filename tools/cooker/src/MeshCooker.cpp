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

// NOLINTNEXTLINE(readability-function-size): predates the limit; split it when you next change it.
core::Result<CookedMesh> CookMeshData(const RawMeshCookInput& Input, const core::Uuid& SourceHash, bool GenerateLods) {
    CookedMesh Result{};
    if (Input.Vertices.empty() || Input.Indices.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "Mesh has empty vertices or indices");
    }

    const bool HasExtra = (Input.VertexFlags & asset::MeshVertexFlags::HasExtraStream) != 0 &&
        Input.ExtraVertices.size() == Input.Vertices.size();
    const bool HasSkin = (Input.VertexFlags & asset::MeshVertexFlags::HasSkinning) != 0 &&
        Input.SkinVertices.size() == Input.Vertices.size();
    const auto MorphTargetCount = static_cast<u32>(Input.MorphTargetNames.size());
    const bool HasMorph = (Input.VertexFlags & asset::MeshVertexFlags::HasMorphTargets) != 0 && MorphTargetCount > 0u &&
        MorphTargetCount <= 512u &&
        Input.MorphDeltas.size() == static_cast<usize>(MorphTargetCount) * Input.Vertices.size();

    // Precompute a 16-byte deterministic hash per input vertex across all morph targets so
    // meshopt_generateVertexRemapMulti stays well within meshoptimizer's 256-byte stream cap even
    // on 50+ blendshape VRM/VRoid face meshes while preserving split morph seams.
    std::vector<core::Uuid> SourceVertexMorphHashes;
    if (HasMorph) {
        SourceVertexMorphHashes.resize(Input.Vertices.size());
        std::vector<asset::MorphDeltaVertexBinary> GatherSlice(MorphTargetCount);
        for (usize VIndex = 0; VIndex < Input.Vertices.size(); ++VIndex) {
            for (u32 TIndex = 0; TIndex < MorphTargetCount; ++TIndex) {
                GatherSlice[TIndex] = Input.MorphDeltas[static_cast<usize>(TIndex) * Input.Vertices.size() + VIndex];
            }
            const std::span<const u8> RawBytes = core::BytesOfArray(GatherSlice);
            SourceVertexMorphHashes[VIndex] = asset::ComputeContentHash128(RawBytes);
        }
    }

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

    std::vector<asset::PbrStaticVertex> MergedVertices;
    std::vector<asset::ExtraMeshVertex> MergedExtra;
    std::vector<asset::SkinnedVertexBinary> MergedSkin;
    std::vector<u32> MergedOriginalVertexIndices;
    std::vector<u32> MergedIndices;
    std::vector<asset::SubmeshBinaryDescription> CookedSubmeshes;
    CookedSubmeshes.reserve(SubmeshInputs.size());

    for (const RawSubmeshInput& Sub : SubmeshInputs) {
        if (Sub.IndexCount < 3 || (Sub.IndexCount % 3u) != 0u ||
            static_cast<usize>(Sub.FirstIndex) + Sub.IndexCount > Input.Indices.size()) {
            continue;
        }

        // Gather unindexed or local slice vertices so each submesh is self-contained for clean LOD
        // simplification and optimal vertex fetch locality.
        std::vector<asset::PbrStaticVertex> SubVertices;
        std::vector<asset::ExtraMeshVertex> SubExtra;
        std::vector<asset::SkinnedVertexBinary> SubSkin;
        std::vector<core::Uuid> SubMorphHash;
        std::vector<u32> SubOriginalIndex;
        SubVertices.reserve(Sub.IndexCount);
        if (HasExtra) {
            SubExtra.reserve(Sub.IndexCount);
        }
        if (HasSkin) {
            SubSkin.reserve(Sub.IndexCount);
        }
        if (HasMorph) {
            SubMorphHash.reserve(Sub.IndexCount);
            SubOriginalIndex.reserve(Sub.IndexCount);
        }

        for (u32 Offset = 0; Offset < Sub.IndexCount; ++Offset) {
            const u32 SourceVertexIndex = Input.Indices[Sub.FirstIndex + Offset];
            if (SourceVertexIndex >= Input.Vertices.size()) {
                return core::Fail(core::ErrorCode::InvalidData, "Mesh index out of vertex bounds");
            }
            SubVertices.push_back(Input.Vertices[SourceVertexIndex]);
            if (HasExtra) {
                SubExtra.push_back(Input.ExtraVertices[SourceVertexIndex]);
            }
            if (HasSkin) {
                SubSkin.push_back(Input.SkinVertices[SourceVertexIndex]);
            }
            if (HasMorph) {
                SubMorphHash.push_back(SourceVertexMorphHashes[SourceVertexIndex]);
                SubOriginalIndex.push_back(SourceVertexIndex);
            }
        }

        std::vector<u32> Remap(SubVertices.size());
        usize UniqueVertexCount = 0;
        if (HasExtra || HasSkin || HasMorph) {
            std::vector<meshopt_Stream> Streams;
            Streams.push_back(
                meshopt_Stream{
                    .data = SubVertices.data(),
                    .size = sizeof(asset::PbrStaticVertex),
                    .stride = sizeof(asset::PbrStaticVertex),
                }
            );
            if (HasExtra) {
                Streams.push_back(
                    meshopt_Stream{
                        .data = SubExtra.data(),
                        .size = sizeof(asset::ExtraMeshVertex),
                        .stride = sizeof(asset::ExtraMeshVertex),
                    }
                );
            }
            if (HasSkin) {
                Streams.push_back(
                    meshopt_Stream{
                        .data = SubSkin.data(),
                        .size = sizeof(asset::SkinnedVertexBinary),
                        .stride = sizeof(asset::SkinnedVertexBinary),
                    }
                );
            }
            if (HasMorph) {
                Streams.push_back(
                    meshopt_Stream{
                        .data = SubMorphHash.data(),
                        .size = sizeof(core::Uuid),
                        .stride = sizeof(core::Uuid),
                    }
                );
            }
            UniqueVertexCount = meshopt_generateVertexRemapMulti(
                Remap.data(),
                nullptr,
                SubVertices.size(),
                SubVertices.size(),
                Streams.data(),
                Streams.size()
            );
        } else {
            UniqueVertexCount = meshopt_generateVertexRemap(
                Remap.data(),
                nullptr,
                SubVertices.size(),
                SubVertices.data(),
                SubVertices.size(),
                sizeof(asset::PbrStaticVertex)
            );
        }

        std::vector<u32> Lod0Indices(SubVertices.size());
        meshopt_remapIndexBuffer(Lod0Indices.data(), nullptr, SubVertices.size(), Remap.data());

        std::vector<asset::PbrStaticVertex> UniqueVertices(UniqueVertexCount);
        meshopt_remapVertexBuffer(
            UniqueVertices.data(),
            SubVertices.data(),
            SubVertices.size(),
            sizeof(asset::PbrStaticVertex),
            Remap.data()
        );

        std::vector<asset::ExtraMeshVertex> UniqueExtra;
        if (HasExtra) {
            UniqueExtra.resize(UniqueVertexCount);
            meshopt_remapVertexBuffer(
                UniqueExtra.data(),
                SubExtra.data(),
                SubExtra.size(),
                sizeof(asset::ExtraMeshVertex),
                Remap.data()
            );
        }
        std::vector<asset::SkinnedVertexBinary> UniqueSkin;
        if (HasSkin) {
            UniqueSkin.resize(UniqueVertexCount);
            meshopt_remapVertexBuffer(
                UniqueSkin.data(),
                SubSkin.data(),
                SubSkin.size(),
                sizeof(asset::SkinnedVertexBinary),
                Remap.data()
            );
        }
        std::vector<u32> UniqueOriginalIndex;
        if (HasMorph) {
            UniqueOriginalIndex.resize(UniqueVertexCount);
            meshopt_remapVertexBuffer(
                UniqueOriginalIndex.data(),
                SubOriginalIndex.data(),
                SubOriginalIndex.size(),
                sizeof(u32),
                Remap.data()
            );
        }

        // Optimize LOD0 for GPU vertex cache & overdraw, then reorder vertex fetch across streams.
        meshopt_optimizeVertexCache(Lod0Indices.data(), Lod0Indices.data(), Lod0Indices.size(), UniqueVertexCount);
        meshopt_optimizeOverdraw(
            Lod0Indices.data(),
            Lod0Indices.data(),
            Lod0Indices.size(),
            UniqueVertices[0].Position.data(),
            UniqueVertexCount,
            sizeof(asset::PbrStaticVertex),
            1.05f
        );

        std::vector<u32> FetchRemap(UniqueVertexCount);
        const usize FinalVertexCount = meshopt_optimizeVertexFetchRemap(
            FetchRemap.data(),
            Lod0Indices.data(),
            Lod0Indices.size(),
            UniqueVertexCount
        );

        meshopt_remapIndexBuffer(Lod0Indices.data(), Lod0Indices.data(), Lod0Indices.size(), FetchRemap.data());

        std::vector<asset::PbrStaticVertex> OptimizedVertices(FinalVertexCount);
        meshopt_remapVertexBuffer(
            OptimizedVertices.data(),
            UniqueVertices.data(),
            UniqueVertexCount,
            sizeof(asset::PbrStaticVertex),
            FetchRemap.data()
        );

        std::vector<asset::ExtraMeshVertex> OptimizedExtra;
        if (HasExtra) {
            OptimizedExtra.resize(FinalVertexCount);
            meshopt_remapVertexBuffer(
                OptimizedExtra.data(),
                UniqueExtra.data(),
                UniqueVertexCount,
                sizeof(asset::ExtraMeshVertex),
                FetchRemap.data()
            );
        }
        std::vector<asset::SkinnedVertexBinary> OptimizedSkin;
        if (HasSkin) {
            OptimizedSkin.resize(FinalVertexCount);
            meshopt_remapVertexBuffer(
                OptimizedSkin.data(),
                UniqueSkin.data(),
                UniqueVertexCount,
                sizeof(asset::SkinnedVertexBinary),
                FetchRemap.data()
            );
        }
        std::vector<u32> OptimizedOriginalIndices;
        if (HasMorph) {
            OptimizedOriginalIndices.resize(FinalVertexCount);
            meshopt_remapVertexBuffer(
                OptimizedOriginalIndices.data(),
                UniqueOriginalIndex.data(),
                UniqueVertexCount,
                sizeof(u32),
                FetchRemap.data()
            );
        }

        asset::SubmeshBinaryDescription SubDescription{};
        SubDescription.BaseVertex = static_cast<u32>(MergedVertices.size());
        SubDescription.VertexCount = static_cast<u32>(FinalVertexCount);
        SubDescription.MaterialSlot = Sub.MaterialSlot;
        SubDescription.LodCount = 1;

        ComputeBoundsForIndices(
            OptimizedVertices,
            Lod0Indices,
            SubDescription.BoundsMin,
            SubDescription.BoundsMax,
            SubDescription.BoundingSphere
        );

        SubDescription.Lods[0] = asset::MeshLodSliceBinary{
            .FirstIndex = static_cast<u32>(MergedIndices.size()),
            .IndexCount = static_cast<u32>(Lod0Indices.size()),
            .ScreenError = 0.0f,
        };
        MergedIndices.insert(MergedIndices.end(), Lod0Indices.begin(), Lod0Indices.end());

        if (GenerateLods && Lod0Indices.size() >= 36u) {
            constexpr std::array<f32, 3> LodRatios = {0.5f, 0.25f, 0.125f};
            constexpr std::array<f32, 3> MaxErrors = {0.02f, 0.05f, 0.10f};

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
                    OptimizedVertices[0].Position.data(),
                    FinalVertexCount,
                    sizeof(asset::PbrStaticVertex),
                    TargetIndices,
                    MaxErrors[LodStep],
                    0u,
                    &LodError
                );

                if (SimplifiedCount < 3u ||
                    SimplifiedCount >= SubDescription.Lods[SubDescription.LodCount - 1].IndexCount) {
                    break;
                }
                Simplified.resize(SimplifiedCount);
                meshopt_optimizeVertexCache(Simplified.data(), Simplified.data(), SimplifiedCount, FinalVertexCount);

                SubDescription.Lods[SubDescription.LodCount] = asset::MeshLodSliceBinary{
                    .FirstIndex = static_cast<u32>(MergedIndices.size()),
                    .IndexCount = static_cast<u32>(SimplifiedCount),
                    .ScreenError = LodError,
                };
                ++SubDescription.LodCount;
                MergedIndices.insert(MergedIndices.end(), Simplified.begin(), Simplified.end());
            }
        }

        MergedVertices.insert(MergedVertices.end(), OptimizedVertices.begin(), OptimizedVertices.end());
        if (HasExtra) {
            MergedExtra.insert(MergedExtra.end(), OptimizedExtra.begin(), OptimizedExtra.end());
        }
        if (HasSkin) {
            MergedSkin.insert(MergedSkin.end(), OptimizedSkin.begin(), OptimizedSkin.end());
        }
        if (HasMorph) {
            MergedOriginalVertexIndices.insert(
                MergedOriginalVertexIndices.end(),
                OptimizedOriginalIndices.begin(),
                OptimizedOriginalIndices.end()
            );
        }
        CookedSubmeshes.push_back(SubDescription);
    }

    if (CookedSubmeshes.empty() || MergedVertices.empty() || MergedIndices.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "No valid submeshes produced during cooking");
    }

    // Gather remapped morph deltas into final target-major MRP0 layout.
    std::vector<asset::MorphTargetBinaryDescription> MorphTargetTable;
    std::string MorphNameBlob;
    std::vector<asset::MorphDeltaVertexBinary> MergedMorphDeltas;
    f32 MaxMorphRadiusPadding = 0.0f;
    if (HasMorph) {
        MorphTargetTable.resize(MorphTargetCount);
        for (u32 TIndex = 0; TIndex < MorphTargetCount; ++TIndex) {
            asset::MorphTargetBinaryDescription& Description = MorphTargetTable[TIndex];
            Description.NameOffset = static_cast<u32>(MorphNameBlob.size());
            Description.NameLength = static_cast<u32>(Input.MorphTargetNames[TIndex].size());
            MorphNameBlob.append(Input.MorphTargetNames[TIndex]);
            if (TIndex < Input.DefaultMorphWeights.size() && std::isfinite(Input.DefaultMorphWeights[TIndex])) {
                Description.DefaultWeight = Input.DefaultMorphWeights[TIndex];
            }
        }
        MergedMorphDeltas.resize(static_cast<usize>(MorphTargetCount) * MergedVertices.size());
        for (usize GlobalV = 0; GlobalV < MergedVertices.size(); ++GlobalV) {
            const u32 OriginalV = MergedOriginalVertexIndices[GlobalV];
            for (u32 TIndex = 0; TIndex < MorphTargetCount; ++TIndex) {
                const asset::MorphDeltaVertexBinary& Delta =
                    Input.MorphDeltas[static_cast<usize>(TIndex) * Input.Vertices.size() + OriginalV];
                MergedMorphDeltas[static_cast<usize>(TIndex) * MergedVertices.size() + GlobalV] = Delta;
                const f32 Magnitude = std::sqrt(
                    Delta.DeltaPosition[0] * Delta.DeltaPosition[0] + Delta.DeltaPosition[1] * Delta.DeltaPosition[1] +
                    Delta.DeltaPosition[2] * Delta.DeltaPosition[2]
                );
                MaxMorphRadiusPadding = std::max(MaxMorphRadiusPadding, Magnitude);
            }
        }
    }

    std::vector<u32> AllVertexSequence(MergedVertices.size());
    for (usize Index = 0; Index < MergedVertices.size(); ++Index) {
        AllVertexSequence[Index] = static_cast<u32>(Index);
    }

    u32 FinalVertexFlags = asset::MeshVertexFlags::None;
    if (HasExtra) {
        FinalVertexFlags |= Input.VertexFlags &
            (asset::MeshVertexFlags::HasExtraStream | asset::MeshVertexFlags::HasColor0 |
             asset::MeshVertexFlags::HasTextureCoordinate1 | asset::MeshVertexFlags::HasOutlineNormal);
    }
    if (HasSkin) {
        FinalVertexFlags |= asset::MeshVertexFlags::HasSkinning;
    }
    if (HasMorph) {
        FinalVertexFlags |= asset::MeshVertexFlags::HasMorphTargets;
    }

    Result.Header.TotalVertexCount = static_cast<u32>(MergedVertices.size());
    Result.Header.TotalIndexCount = static_cast<u32>(MergedIndices.size());
    Result.Header.SubmeshCount = static_cast<u32>(CookedSubmeshes.size());
    Result.Header.MaterialSlotCount = static_cast<u32>(Input.MaterialSlotPaths.size());
    Result.Header.VertexFlags = FinalVertexFlags;
    Result.Header.MorphTargetCount = HasMorph ? MorphTargetCount : 0u;
    ComputeBoundsForIndices(
        MergedVertices,
        AllVertexSequence,
        Result.Header.BoundsMin,
        Result.Header.BoundsMax,
        Result.Header.BoundingSphere
    );
    Result.Header.BoundingSphere[3] += MaxMorphRadiusPadding;
    for (asset::SubmeshBinaryDescription& Sub : CookedSubmeshes) {
        Sub.BoundingSphere[3] += MaxMorphRadiusPadding;
    }
    if (HasSkin) {
        // Conservative radius inflation around whole-mesh center so articulated limbs and
        // multi-submesh accessories never get falsely frustum/shadow culled.
        Result.Header.BoundingSphere[3] = Result.Header.BoundingSphere[3] * 1.45f + 0.45f;
        for (asset::SubmeshBinaryDescription& Sub : CookedSubmeshes) {
            Sub.BoundingSphere[0] = Result.Header.BoundingSphere[0];
            Sub.BoundingSphere[1] = Result.Header.BoundingSphere[1];
            Sub.BoundingSphere[2] = Result.Header.BoundingSphere[2];
            Sub.BoundingSphere[3] = std::max(Result.Header.BoundingSphere[3], Sub.BoundingSphere[3] * 1.45f + 0.45f);
        }
    }
    Result.Submeshes = CookedSubmeshes;

    std::string MaterialJsonString;
    if (!Input.MaterialSlotPaths.empty()) {
        const core::Json MaterialSlotArray = Input.MaterialSlotPaths;
        MaterialJsonString = core::ToCompactJsonText(MaterialSlotArray);
    }

    std::vector<asset::AssetChunkWriteInput> Chunks;
    Chunks.push_back(
        asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkMeshHeader,
            .Payload = core::BytesOf(Result.Header),
        }
    );
    Chunks.push_back(
        asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkSubmeshTable,
            .Payload = core::BytesOfArray(CookedSubmeshes),
        }
    );
    Chunks.push_back(
        asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkVertexBase,
            .Payload = core::BytesOfArray(MergedVertices),
        }
    );
    if (HasExtra) {
        Chunks.push_back(
            asset::AssetChunkWriteInput{
                .ChunkId = asset::ChunkVertexExtra,
                .Payload = core::BytesOfArray(MergedExtra),
            }
        );
    }
    if (HasSkin) {
        Chunks.push_back(
            asset::AssetChunkWriteInput{
                .ChunkId = asset::ChunkVertexSkin,
                .Payload = core::BytesOfArray(MergedSkin),
            }
        );
    }
    if (HasMorph) {
        Chunks.push_back(
            asset::AssetChunkWriteInput{
                .ChunkId = asset::ChunkMorphTargetTable,
                .Payload = core::BytesOfArray(MorphTargetTable),
            }
        );
        if (!MorphNameBlob.empty()) {
            Chunks.push_back(
                asset::AssetChunkWriteInput{
                    .ChunkId = asset::ChunkMorphTargetNames,
                    .Payload = core::TextBytes(MorphNameBlob),
                }
            );
        }
        Chunks.push_back(
            asset::AssetChunkWriteInput{
                .ChunkId = asset::ChunkVertexMorph,
                .Payload = core::BytesOfArray(MergedMorphDeltas),
            }
        );
    }
    Chunks.push_back(
        asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkIndexU32,
            .Payload = core::BytesOfArray(MergedIndices),
        }
    );
    if (!MaterialJsonString.empty()) {
        Chunks.push_back(
            asset::AssetChunkWriteInput{
                .ChunkId = asset::ChunkMaterialRefTable,
                .Payload = core::TextBytes(MaterialJsonString),
            }
        );
    }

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
