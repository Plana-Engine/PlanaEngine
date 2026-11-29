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

#include <fastgltf/core.hpp>
#include <fastgltf/glm_element_traits.hpp>
#include <fastgltf/tools.hpp>
#include <fastgltf/types.hpp>

#if defined(_MSC_VER)
#pragma warning(pop)
#elif defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <map>
#include <nlohmann/json.hpp>
#include <unordered_map>

#include "plana/cooker/TextureCooker.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"

namespace plana::cooker {

namespace {

u32 PackRgba8Color(const core::Vec4& Color) noexcept {
    const auto ToByte = [](f32 Val) -> u32 {
        return static_cast<u32>(std::lround(std::clamp(Val, 0.0f, 1.0f) * 255.0f));
    };
    return (ToByte(Color.x) << 0u) | (ToByte(Color.y) << 8u) | (ToByte(Color.z) << 16u) |
           (ToByte(Color.w) << 24u);
}

void ComputeBoundsForIndices(std::span<const asset::PbrStaticVertex> Vertices,
                             std::span<const u32> Indices, std::array<f32, 3>& OutMin,
                             std::array<f32, 3>& OutMax, std::array<f32, 4>& OutSphere) noexcept {
    if (Vertices.empty() || Indices.empty()) {
        OutMin = {0.0f, 0.0f, 0.0f};
        OutMax = {0.0f, 0.0f, 0.0f};
        OutSphere = {0.0f, 0.0f, 0.0f, 0.01f};
        return;
    }

    core::Vec3 MinPt{std::numeric_limits<f32>::max()};
    core::Vec3 MaxPt{std::numeric_limits<f32>::lowest()};

    for (u32 Idx : Indices) {
        if (Idx >= Vertices.size()) {
            continue;
        }
        const auto& Pos = Vertices[Idx].Position;
        const core::Vec3 Pt{Pos[0], Pos[1], Pos[2]};
        MinPt = glm::min(MinPt, Pt);
        MaxPt = glm::max(MaxPt, Pt);
    }

    const core::Vec3 Center = (MinPt + MaxPt) * 0.5f;
    f32 MaxDistSq = 1e-6f;
    for (u32 Idx : Indices) {
        if (Idx >= Vertices.size()) {
            continue;
        }
        const auto& Pos = Vertices[Idx].Position;
        const core::Vec3 Diff = core::Vec3{Pos[0], Pos[1], Pos[2]} - Center;
        MaxDistSq = std::max(MaxDistSq, glm::dot(Diff, Diff));
    }

    OutMin = {MinPt.x, MinPt.y, MinPt.z};
    OutMax = {MaxPt.x, MaxPt.y, MaxPt.z};
    OutSphere = {Center.x, Center.y, Center.z, std::sqrt(MaxDistSq)};
}

void GenerateMissingNormalsAndTangents(std::vector<asset::PbrStaticVertex>& Vertices,
                                       std::span<const u32> Indices, bool MissingNormals,
                                       bool MissingTangents) {
    if (Vertices.empty() || Indices.size() < 3) {
        return;
    }

    if (MissingNormals) {
        std::vector<core::Vec3> AccumNormals(Vertices.size(), core::Vec3{0.0f});
        for (usize Tri = 0; Tri + 2 < Indices.size(); Tri += 3) {
            const u32 I0 = Indices[Tri + 0];
            const u32 I1 = Indices[Tri + 1];
            const u32 I2 = Indices[Tri + 2];
            if (I0 >= Vertices.size() || I1 >= Vertices.size() || I2 >= Vertices.size()) {
                continue;
            }
            const core::Vec3 P0{Vertices[I0].Position[0], Vertices[I0].Position[1],
                                Vertices[I0].Position[2]};
            const core::Vec3 P1{Vertices[I1].Position[0], Vertices[I1].Position[1],
                                Vertices[I1].Position[2]};
            const core::Vec3 P2{Vertices[I2].Position[0], Vertices[I2].Position[1],
                                Vertices[I2].Position[2]};
            const core::Vec3 FaceN = glm::cross(P1 - P0, P2 - P0);
            AccumNormals[I0] += FaceN;
            AccumNormals[I1] += FaceN;
            AccumNormals[I2] += FaceN;
        }
        for (usize Idx = 0; Idx < Vertices.size(); ++Idx) {
            const f32 LenSq = glm::dot(AccumNormals[Idx], AccumNormals[Idx]);
            const core::Vec3 Norm = LenSq > 1e-10f ? (AccumNormals[Idx] / std::sqrt(LenSq))
                                                   : core::Vec3{0.0f, 1.0f, 0.0f};
            Vertices[Idx].Normal = {Norm.x, Norm.y, Norm.z};
        }
    }

    if (MissingTangents) {
        std::vector<core::Vec3> Tan1(Vertices.size(), core::Vec3{0.0f});
        std::vector<core::Vec3> Tan2(Vertices.size(), core::Vec3{0.0f});

        for (usize Tri = 0; Tri + 2 < Indices.size(); Tri += 3) {
            const u32 I0 = Indices[Tri + 0];
            const u32 I1 = Indices[Tri + 1];
            const u32 I2 = Indices[Tri + 2];
            if (I0 >= Vertices.size() || I1 >= Vertices.size() || I2 >= Vertices.size()) {
                continue;
            }

            const core::Vec3 P0{Vertices[I0].Position[0], Vertices[I0].Position[1],
                                Vertices[I0].Position[2]};
            const core::Vec3 P1{Vertices[I1].Position[0], Vertices[I1].Position[1],
                                Vertices[I1].Position[2]};
            const core::Vec3 P2{Vertices[I2].Position[0], Vertices[I2].Position[1],
                                Vertices[I2].Position[2]};

            const core::Vec2 W0{Vertices[I0].Uv0[0], Vertices[I0].Uv0[1]};
            const core::Vec2 W1{Vertices[I1].Uv0[0], Vertices[I1].Uv0[1]};
            const core::Vec2 W2{Vertices[I2].Uv0[0], Vertices[I2].Uv0[1]};

            const core::Vec3 Edge1 = P1 - P0;
            const core::Vec3 Edge2 = P2 - P0;
            const core::Vec2 DeltaUv1 = W1 - W0;
            const core::Vec2 DeltaUv2 = W2 - W0;

            const f32 Det = DeltaUv1.x * DeltaUv2.y - DeltaUv2.x * DeltaUv1.y;
            if (std::abs(Det) < 1e-8f) {
                continue;
            }
            const f32 InvDet = 1.0f / Det;
            const core::Vec3 SDir = (Edge1 * DeltaUv2.y - Edge2 * DeltaUv1.y) * InvDet;
            const core::Vec3 TDir = (Edge2 * DeltaUv1.x - Edge1 * DeltaUv2.x) * InvDet;

            Tan1[I0] += SDir;
            Tan1[I1] += SDir;
            Tan1[I2] += SDir;

            Tan2[I0] += TDir;
            Tan2[I1] += TDir;
            Tan2[I2] += TDir;
        }

        for (usize Idx = 0; Idx < Vertices.size(); ++Idx) {
            const core::Vec3 Norm{Vertices[Idx].Normal[0], Vertices[Idx].Normal[1],
                                  Vertices[Idx].Normal[2]};
            const core::Vec3 RawT = Tan1[Idx];
            core::Vec3 OrthoT = RawT - Norm * glm::dot(Norm, RawT);
            const f32 LenSq = glm::dot(OrthoT, OrthoT);
            if (LenSq > 1e-8f) {
                OrthoT /= std::sqrt(LenSq);
                // glTF 2.0 UV (0,0) is top-left (+V points down), whereas OpenGL normal map +Y
                // bitangent points up (-dP/dv).
                const f32 Handedness =
                    (glm::dot(glm::cross(Norm, OrthoT), Tan2[Idx]) > 0.0f) ? -1.0f : 1.0f;
                Vertices[Idx].Tangent = {OrthoT.x, OrthoT.y, OrthoT.z, Handedness};
            } else {
                const core::Vec3 Axis = (std::abs(Norm.y) < 0.99f) ? core::Vec3{0.0f, 1.0f, 0.0f}
                                                                   : core::Vec3{1.0f, 0.0f, 0.0f};
                const core::Vec3 FallbackT = glm::normalize(glm::cross(Axis, Norm));
                Vertices[Idx].Tangent = {FallbackT.x, FallbackT.y, FallbackT.z, 1.0f};
            }
        }
    }
}

bool ExtractEncodedImageBytes(const fastgltf::Asset& GltfAsset, usize ImageIndex,
                              const std::filesystem::path& BaseDir, std::vector<u8>& OutBytes) {
    OutBytes.clear();
    if (ImageIndex >= GltfAsset.images.size()) {
        return false;
    }

    const fastgltf::Image& Img = GltfAsset.images[ImageIndex];
    return std::visit(
        [&](const auto& Source) -> bool {
            using SourceType = std::decay_t<decltype(Source)>;
            if constexpr (std::is_same_v<SourceType, fastgltf::sources::Array> ||
                          std::is_same_v<SourceType, fastgltf::sources::Vector> ||
                          std::is_same_v<SourceType, fastgltf::sources::ByteView>) {
                OutBytes.resize(Source.bytes.size());
                if (!Source.bytes.empty()) {
                    std::memcpy(OutBytes.data(), Source.bytes.data(), Source.bytes.size());
                }
                return !OutBytes.empty();
            } else if constexpr (std::is_same_v<SourceType, fastgltf::sources::BufferView>) {
                if (Source.bufferViewIndex >= GltfAsset.bufferViews.size()) {
                    return false;
                }
                const fastgltf::BufferView& View = GltfAsset.bufferViews[Source.bufferViewIndex];
                if (View.bufferIndex >= GltfAsset.buffers.size()) {
                    return false;
                }
                const fastgltf::Buffer& Buf = GltfAsset.buffers[View.bufferIndex];
                return std::visit(
                    [&](const auto& BufData) -> bool {
                        using BufSourceType = std::decay_t<decltype(BufData)>;
                        if constexpr (std::is_same_v<BufSourceType, fastgltf::sources::Array> ||
                                      std::is_same_v<BufSourceType, fastgltf::sources::Vector> ||
                                      std::is_same_v<BufSourceType, fastgltf::sources::ByteView>) {
                            if (View.byteOffset + View.byteLength > BufData.bytes.size()) {
                                return false;
                            }
                            OutBytes.resize(View.byteLength);
                            std::memcpy(OutBytes.data(), BufData.bytes.data() + View.byteOffset,
                                        View.byteLength);
                            return !OutBytes.empty();
                        } else {
                            return false;
                        }
                    },
                    Buf.data);
            } else if constexpr (std::is_same_v<SourceType, fastgltf::sources::URI>) {
                const std::filesystem::path RelUri = Source.uri->fspath();
                if (RelUri.empty() || RelUri.is_absolute() || RelUri.has_root_name() ||
                    RelUri.has_root_directory()) {
                    return false;
                }
                for (const auto& Part : RelUri) {
                    if (Part == "..") {
                        return false;
                    }
                }
                const std::filesystem::path Candidate = BaseDir / RelUri;
                std::ifstream File(Candidate, std::ios::binary | std::ios::ate);
                if (!File.is_open()) {
                    return false;
                }
                const std::streamsize Size = File.tellg();
                if (Size <= 0) {
                    return false;
                }
                OutBytes.resize(static_cast<usize>(Size));
                File.seekg(0, std::ios::beg);
                return static_cast<bool>(File.read(reinterpret_cast<char*>(OutBytes.data()), Size));
            } else {
                return false;
            }
        },
        Img.data);
}

std::filesystem::path Utf8ToPath(std::string_view Utf8) {
    const std::u8string_view U8View(reinterpret_cast<const char8_t*>(Utf8.data()), Utf8.size());
    return {U8View};
}

std::string PathToUtf8(const std::filesystem::path& Path) {
    const std::u8string U8Str = Path.generic_u8string();
    return {reinterpret_cast<const char*>(U8Str.data()), U8Str.size()};
}

std::atomic<u64> TempCookFileCounter{1};

bool WriteBinaryFileAtomic(const std::filesystem::path& TargetPath, std::span<const u8> Bytes) {
    std::error_code Ec;
    if (TargetPath.has_parent_path()) {
        std::filesystem::create_directories(TargetPath.parent_path(), Ec);
    }
    const u64 Seq = TempCookFileCounter.fetch_add(1, std::memory_order_relaxed);
    std::filesystem::path TempPath = TargetPath;
    TempPath += ".tmp." + std::to_string(Seq);
    {
        std::ofstream Out(TempPath, std::ios::binary | std::ios::trunc);
        if (!Out.is_open()) {
            return false;
        }
        if (!Bytes.empty()) {
            Out.write(reinterpret_cast<const char*>(Bytes.data()),
                      static_cast<std::streamsize>(Bytes.size()));
        }
        Out.flush();
        if (!Out.good()) {
            Out.close();
            std::filesystem::remove(TempPath, Ec);
            return false;
        }
    }
    std::filesystem::rename(TempPath, TargetPath, Ec);
    if (Ec) {
        std::filesystem::remove(TargetPath, Ec);
        Ec.clear();
        std::filesystem::rename(TempPath, TargetPath, Ec);
        if (Ec) {
            std::filesystem::remove(TempPath, Ec);
            return false;
        }
    }
    return true;
}

core::Mat4 NodeLocalMatrix(const fastgltf::Node& Node) {
    if (const auto* TrsPtr = std::get_if<fastgltf::TRS>(&Node.transform)) {
        const core::Vec3 Trans{TrsPtr->translation[0], TrsPtr->translation[1],
                               TrsPtr->translation[2]};
        const core::Quat RawRot{TrsPtr->rotation[3], TrsPtr->rotation[0], TrsPtr->rotation[1],
                                TrsPtr->rotation[2]};
        const f32 RotLenSq = glm::dot(RawRot, RawRot);
        const core::Quat Rot = (RotLenSq > 1e-8f) ? (RawRot / std::sqrt(RotLenSq))
                                                  : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
        const core::Vec3 Scl{TrsPtr->scale[0], TrsPtr->scale[1], TrsPtr->scale[2]};
        return glm::translate(core::Mat4{1.0f}, Trans) * glm::mat4_cast(Rot) *
               glm::scale(core::Mat4{1.0f}, Scl);
    }
    if (const auto* MatPtr = std::get_if<fastgltf::math::nmat4x4>(&Node.transform)) {
        core::Mat4 Result{1.0f};
        for (int Col = 0; Col < 4; ++Col) {
            for (int Row = 0; Row < 4; ++Row) {
                Result[Col][Row] = (*MatPtr)[static_cast<usize>(Col)][static_cast<usize>(Row)];
            }
        }
        return Result;
    }
    return core::Mat4{1.0f};
}

}  // namespace

MeshCookResult CookMeshData(const RawMeshCookInput& Input, const core::Uuid& SourceHash,
                            bool GenerateLods) {
    MeshCookResult Result{};
    if (Input.Vertices.empty() || Input.Indices.empty()) {
        Result.ErrorMessage = "Mesh has empty vertices or indices";
        return Result;
    }

    const bool HasExtra = (Input.VertexFlags & asset::MeshVertexFlags::HasExtraStream) != 0 &&
                          Input.ExtraVertices.size() == Input.Vertices.size();

    std::vector<RawSubmeshInput> SubmeshInputs = Input.Submeshes;
    if (SubmeshInputs.empty()) {
        SubmeshInputs.push_back(RawSubmeshInput{
            .FirstIndex = 0,
            .IndexCount = static_cast<u32>(Input.Indices.size()),
            .MaterialSlot = 0,
        });
    }

    std::vector<asset::PbrStaticVertex> MergedVertices;
    std::vector<asset::ExtraMeshVertex> MergedExtra;
    std::vector<u32> MergedIndices;
    std::vector<asset::SubmeshBinaryDesc> CookedSubmeshes;
    CookedSubmeshes.reserve(SubmeshInputs.size());

    for (const RawSubmeshInput& Sub : SubmeshInputs) {
        if (Sub.IndexCount < 3 || (Sub.IndexCount % 3u) != 0u ||
            static_cast<usize>(Sub.FirstIndex) + Sub.IndexCount > Input.Indices.size()) {
            continue;
        }

        // Gather unindexed or local slice vertices so each submesh is self-contained for clean LOD
        // simplification and optimal vertex fetch locality.
        std::vector<asset::PbrStaticVertex> SubVerts;
        std::vector<asset::ExtraMeshVertex> SubExtra;
        SubVerts.reserve(Sub.IndexCount);
        if (HasExtra) {
            SubExtra.reserve(Sub.IndexCount);
        }

        for (u32 Offset = 0; Offset < Sub.IndexCount; ++Offset) {
            const u32 SrcVtxIdx = Input.Indices[Sub.FirstIndex + Offset];
            if (SrcVtxIdx >= Input.Vertices.size()) {
                Result.ErrorMessage = "Mesh index out of vertex bounds";
                return Result;
            }
            SubVerts.push_back(Input.Vertices[SrcVtxIdx]);
            if (HasExtra) {
                SubExtra.push_back(Input.ExtraVertices[SrcVtxIdx]);
            }
        }

        std::vector<u32> Remap(SubVerts.size());
        usize UniqueVertCount = 0;
        if (HasExtra) {
            const std::array<meshopt_Stream, 2> Streams = {{
                {.data = SubVerts.data(),
                 .size = sizeof(asset::PbrStaticVertex),
                 .stride = sizeof(asset::PbrStaticVertex)},
                {.data = SubExtra.data(),
                 .size = sizeof(asset::ExtraMeshVertex),
                 .stride = sizeof(asset::ExtraMeshVertex)},
            }};
            UniqueVertCount =
                meshopt_generateVertexRemapMulti(Remap.data(), nullptr, SubVerts.size(),
                                                 SubVerts.size(), Streams.data(), Streams.size());
        } else {
            UniqueVertCount =
                meshopt_generateVertexRemap(Remap.data(), nullptr, SubVerts.size(), SubVerts.data(),
                                            SubVerts.size(), sizeof(asset::PbrStaticVertex));
        }

        std::vector<u32> Lod0Indices(SubVerts.size());
        meshopt_remapIndexBuffer(Lod0Indices.data(), nullptr, SubVerts.size(), Remap.data());

        std::vector<asset::PbrStaticVertex> UniqueVerts(UniqueVertCount);
        meshopt_remapVertexBuffer(UniqueVerts.data(), SubVerts.data(), SubVerts.size(),
                                  sizeof(asset::PbrStaticVertex), Remap.data());

        std::vector<asset::ExtraMeshVertex> UniqueExtra;
        if (HasExtra) {
            UniqueExtra.resize(UniqueVertCount);
            meshopt_remapVertexBuffer(UniqueExtra.data(), SubExtra.data(), SubExtra.size(),
                                      sizeof(asset::ExtraMeshVertex), Remap.data());
        }

        // Optimize LOD0 for GPU vertex cache & overdraw, then reorder vertex fetch across streams.
        meshopt_optimizeVertexCache(Lod0Indices.data(), Lod0Indices.data(), Lod0Indices.size(),
                                    UniqueVertCount);
        meshopt_optimizeOverdraw(Lod0Indices.data(), Lod0Indices.data(), Lod0Indices.size(),
                                 UniqueVerts[0].Position.data(), UniqueVertCount,
                                 sizeof(asset::PbrStaticVertex), 1.05f);

        std::vector<u32> FetchRemap(UniqueVertCount);
        const usize FinalVertCount = meshopt_optimizeVertexFetchRemap(
            FetchRemap.data(), Lod0Indices.data(), Lod0Indices.size(), UniqueVertCount);

        meshopt_remapIndexBuffer(Lod0Indices.data(), Lod0Indices.data(), Lod0Indices.size(),
                                 FetchRemap.data());

        std::vector<asset::PbrStaticVertex> OptVerts(FinalVertCount);
        meshopt_remapVertexBuffer(OptVerts.data(), UniqueVerts.data(), UniqueVertCount,
                                  sizeof(asset::PbrStaticVertex), FetchRemap.data());

        std::vector<asset::ExtraMeshVertex> OptExtra;
        if (HasExtra) {
            OptExtra.resize(FinalVertCount);
            meshopt_remapVertexBuffer(OptExtra.data(), UniqueExtra.data(), UniqueVertCount,
                                      sizeof(asset::ExtraMeshVertex), FetchRemap.data());
        }

        asset::SubmeshBinaryDesc SubDesc{};
        SubDesc.BaseVertex = static_cast<u32>(MergedVertices.size());
        SubDesc.VertexCount = static_cast<u32>(FinalVertCount);
        SubDesc.MaterialSlot = Sub.MaterialSlot;
        SubDesc.LodCount = 1;

        ComputeBoundsForIndices(OptVerts, Lod0Indices, SubDesc.BoundsMin, SubDesc.BoundsMax,
                                SubDesc.BoundingSphere);

        SubDesc.Lods[0] = asset::MeshLodSliceBinary{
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
                    (static_cast<usize>(static_cast<f32>(Lod0Indices.size()) * LodRatios[LodStep]) /
                     3u) *
                        3u);
                std::vector<u32> Simplified(Lod0Indices.size());
                f32 LodError = 0.0f;
                const usize SimplifiedCount = meshopt_simplify(
                    Simplified.data(), Lod0Indices.data(), Lod0Indices.size(),
                    OptVerts[0].Position.data(), FinalVertCount, sizeof(asset::PbrStaticVertex),
                    TargetIndices, MaxErrors[LodStep], 0u, &LodError);

                if (SimplifiedCount < 3u ||
                    SimplifiedCount >= SubDesc.Lods[SubDesc.LodCount - 1].IndexCount) {
                    break;
                }
                Simplified.resize(SimplifiedCount);
                meshopt_optimizeVertexCache(Simplified.data(), Simplified.data(), SimplifiedCount,
                                            FinalVertCount);

                SubDesc.Lods[SubDesc.LodCount] = asset::MeshLodSliceBinary{
                    .FirstIndex = static_cast<u32>(MergedIndices.size()),
                    .IndexCount = static_cast<u32>(SimplifiedCount),
                    .ScreenError = LodError,
                };
                ++SubDesc.LodCount;
                MergedIndices.insert(MergedIndices.end(), Simplified.begin(), Simplified.end());
            }
        }

        MergedVertices.insert(MergedVertices.end(), OptVerts.begin(), OptVerts.end());
        if (HasExtra) {
            MergedExtra.insert(MergedExtra.end(), OptExtra.begin(), OptExtra.end());
        }
        CookedSubmeshes.push_back(SubDesc);
    }

    if (CookedSubmeshes.empty() || MergedVertices.empty() || MergedIndices.empty()) {
        Result.ErrorMessage = "No valid submeshes produced during cooking";
        return Result;
    }

    // Compute whole-mesh bounds across all vertices.
    std::vector<u32> AllVertSeq(MergedVertices.size());
    for (usize Idx = 0; Idx < MergedVertices.size(); ++Idx) {
        AllVertSeq[Idx] = static_cast<u32>(Idx);
    }

    Result.Header.TotalVertexCount = static_cast<u32>(MergedVertices.size());
    Result.Header.TotalIndexCount = static_cast<u32>(MergedIndices.size());
    Result.Header.SubmeshCount = static_cast<u32>(CookedSubmeshes.size());
    Result.Header.MaterialSlotCount = static_cast<u32>(Input.MaterialSlotPaths.size());
    Result.Header.VertexFlags = HasExtra ? Input.VertexFlags : asset::MeshVertexFlags::None;
    ComputeBoundsForIndices(MergedVertices, AllVertSeq, Result.Header.BoundsMin,
                            Result.Header.BoundsMax, Result.Header.BoundingSphere);
    Result.Submeshes = CookedSubmeshes;

    std::string MatJsonStr;
    if (!Input.MaterialSlotPaths.empty()) {
        const nlohmann::json MatArray = Input.MaterialSlotPaths;
        MatJsonStr = MatArray.dump();
    }

    std::vector<asset::AssetChunkWriteInput> Chunks;
    Chunks.push_back(asset::AssetChunkWriteInput{
        .ChunkId = asset::ChunkMeshHeader,
        .Payload = std::span<const u8>(reinterpret_cast<const u8*>(&Result.Header),
                                       sizeof(asset::MeshHeaderBinaryDesc)),
    });
    Chunks.push_back(asset::AssetChunkWriteInput{
        .ChunkId = asset::ChunkSubmeshTable,
        .Payload = std::span<const u8>(reinterpret_cast<const u8*>(CookedSubmeshes.data()),
                                       CookedSubmeshes.size() * sizeof(asset::SubmeshBinaryDesc)),
    });
    Chunks.push_back(asset::AssetChunkWriteInput{
        .ChunkId = asset::ChunkVertexBase,
        .Payload = std::span<const u8>(reinterpret_cast<const u8*>(MergedVertices.data()),
                                       MergedVertices.size() * sizeof(asset::PbrStaticVertex)),
    });
    if (HasExtra) {
        Chunks.push_back(asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkVertexExtra,
            .Payload = std::span<const u8>(reinterpret_cast<const u8*>(MergedExtra.data()),
                                           MergedExtra.size() * sizeof(asset::ExtraMeshVertex)),
        });
    }
    Chunks.push_back(asset::AssetChunkWriteInput{
        .ChunkId = asset::ChunkIndexU32,
        .Payload = std::span<const u8>(reinterpret_cast<const u8*>(MergedIndices.data()),
                                       MergedIndices.size() * sizeof(u32)),
    });
    if (!MatJsonStr.empty()) {
        Chunks.push_back(asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkMaterialRefTable,
            .Payload = std::span<const u8>(reinterpret_cast<const u8*>(MatJsonStr.data()),
                                           MatJsonStr.size()),
        });
    }

    if (!asset::SerializeAssetContainer(asset::AssetKind::Mesh, SourceHash, Chunks,
                                        Result.ContainerBytes, &Result.ContentHash)) {
        Result.ErrorMessage = "SerializeAssetContainer failed for mesh";
        return Result;
    }

    Result.Success = true;
    return Result;
}

MaterialCookResult CookMaterialData(const asset::MaterialAssetData& Material,
                                    const core::Uuid& SourceHash) {
    MaterialCookResult Result{};

    nlohmann::json MetaJson{
        {"albedo_path", Material.AlbedoTexturePath},
        {"normal_path", Material.NormalTexturePath},
        {"orm_path", Material.OrmTexturePath},
        {"emissive_path", Material.EmissiveTexturePath},
        {"custom_path", Material.CustomTexturePath},
    };
    const std::string MetaText = MetaJson.dump();

    const std::array<asset::AssetChunkWriteInput, 2> Chunks = {{
        {
            .ChunkId = asset::ChunkMaterialHeader,
            .Payload = std::span<const u8>(reinterpret_cast<const u8*>(&Material.Desc),
                                           sizeof(asset::MaterialBinaryDesc)),
        },
        {
            .ChunkId = asset::ChunkJsonMetadata,
            .Payload =
                std::span<const u8>(reinterpret_cast<const u8*>(MetaText.data()), MetaText.size()),
        },
    }};

    if (!asset::SerializeAssetContainer(asset::AssetKind::Material, SourceHash, Chunks,
                                        Result.ContainerBytes, &Result.ContentHash)) {
        Result.ErrorMessage = "SerializeAssetContainer failed for material";
        return Result;
    }

    Result.Success = true;
    return Result;
}

GltfCookSummary CookGltfFile(std::string_view InputGltfPhysicalPath,
                             std::string_view OutputCookedPhysicalDir,
                             const GltfCookOptions& Options) {
    GltfCookSummary Summary{};

    std::error_code Ec;
    const std::filesystem::path GltfPath = Utf8ToPath(InputGltfPhysicalPath);
    if (!std::filesystem::exists(GltfPath, Ec)) {
        Summary.ErrorMessage = "Input glTF file does not exist: " + PathToUtf8(GltfPath);
        return Summary;
    }

    const std::filesystem::path OutputDir = Utf8ToPath(OutputCookedPhysicalDir);
    std::filesystem::create_directories(OutputDir, Ec);

    auto DataBuffer = fastgltf::GltfDataBuffer::FromPath(GltfPath);
    if (DataBuffer.error() != fastgltf::Error::None) {
        Summary.ErrorMessage = "fastgltf GltfDataBuffer::FromPath failed";
        return Summary;
    }

    constexpr auto EnabledExtensions = fastgltf::Extensions::KHR_materials_unlit |
                                       fastgltf::Extensions::KHR_mesh_quantization |
                                       fastgltf::Extensions::KHR_materials_emissive_strength |
                                       fastgltf::Extensions::KHR_texture_transform;

    constexpr auto LoadOptions = fastgltf::Options::LoadExternalBuffers |
                                 fastgltf::Options::LoadExternalImages |
                                 fastgltf::Options::GenerateMeshIndices;

    const std::filesystem::path BaseDir =
        (GltfPath.has_parent_path() && !GltfPath.parent_path().empty())
            ? GltfPath.parent_path()
            : std::filesystem::path(".");

    fastgltf::Parser Parser(EnabledExtensions);
    auto AssetExpected = Parser.loadGltf(DataBuffer.get(), BaseDir, LoadOptions);
    if (AssetExpected.error() != fastgltf::Error::None) {
        Summary.ErrorMessage = "fastgltf Parser::loadGltf failed: " +
                               std::string(fastgltf::getErrorMessage(AssetExpected.error()));
        return Summary;
    }

    const fastgltf::Asset& Gltf = AssetExpected.get();
    const std::string Stem = PathToUtf8(GltfPath.stem());
    std::string Prefix = Options.LogicalPrefix.empty() ? ("models/" + Stem) : Options.LogicalPrefix;
    std::ranges::replace(Prefix, '\\', '/');
    while (!Prefix.empty() && Prefix.back() == '/') {
        Prefix.pop_back();
    }

    // Load existing manifest if present for deterministic merging & incremental skip check.
    const std::filesystem::path ManifestFile = OutputDir / "asset_manifest.json";
    Summary.ManifestPath = PathToUtf8(ManifestFile);
    nlohmann::json ManifestJson{
        {"schema_version", 1},
        {"assets", nlohmann::json::object()},
        {"models", nlohmann::json::object()},
    };
    if (std::filesystem::exists(ManifestFile, Ec)) {
        std::ifstream ExistingStream(ManifestFile);
        if (ExistingStream.is_open()) {
            const nlohmann::json Existing = nlohmann::json::parse(ExistingStream, nullptr, false);
            if (Existing.is_object()) {
                if (Existing.contains("assets") && Existing["assets"].is_object()) {
                    ManifestJson["assets"] = Existing["assets"];
                }
                if (Existing.contains("models") && Existing["models"].is_object()) {
                    ManifestJson["models"] = Existing["models"];
                }
            }
        }
    }

    auto SaveCookedContainer = [&](const std::string& LogicalKey, asset::AssetKind Kind,
                                   const core::Uuid& ContentHash,
                                   std::span<const u8> ContainerBytes) -> bool {
        const std::string FileName = ContentHash.ToString() + ".passet";
        const std::string CookedRel = "cooked/" + FileName;
        const std::filesystem::path PhysicalOut = OutputDir / FileName;

        bool Skipped = false;
        if (!Options.ForceRecook && std::filesystem::exists(PhysicalOut, Ec) &&
            std::filesystem::file_size(PhysicalOut, Ec) == ContainerBytes.size()) {
            Skipped = true;
            ++Summary.SkippedUpToDateCount;
        } else {
            if (!WriteBinaryFileAtomic(PhysicalOut, ContainerBytes)) {
                Summary.ErrorMessage =
                    "Failed writing cooked file: " + PhysicalOut.generic_string();
                return false;
            }
        }

        Summary.Artifacts.push_back(CookedArtifactRecord{
            .LogicalKey = LogicalKey,
            .CookedRelativePath = CookedRel,
            .ContentHash = ContentHash,
            .Kind = Kind,
            .SkippedUpToDate = Skipped,
        });

        ManifestJson["assets"][LogicalKey] = {
            {"cooked_path", CookedRel},
            {"content_hash", ContentHash.ToString()},
            {"kind", asset::AssetKindToString(Kind)},
        };
        return true;
    };

    // Decode raw glTF images on demand and cache decoded RGBA8 pixels.
    std::unordered_map<usize, DecodedImageRgba> DecodedImages;
    auto GetDecodedGltfTextureImage = [&](usize GltfTextureIndex) -> const DecodedImageRgba* {
        if (GltfTextureIndex >= Gltf.textures.size() ||
            !Gltf.textures[GltfTextureIndex].imageIndex.has_value()) {
            return nullptr;
        }
        const usize ImgIdx = *Gltf.textures[GltfTextureIndex].imageIndex;
        if (const auto Found = DecodedImages.find(ImgIdx); Found != DecodedImages.end()) {
            return &Found->second;
        }
        std::vector<u8> Encoded;
        if (!ExtractEncodedImageBytes(Gltf, ImgIdx, BaseDir, Encoded)) {
            return nullptr;
        }
        DecodedImageRgba Decoded{};
        std::string Err;
        if (!DecodeImageBytes(Encoded, Decoded, Err)) {
            return nullptr;
        }
        auto [InsertedIt, Inserted] = DecodedImages.emplace(ImgIdx, std::move(Decoded));
        (void)Inserted;
        return &InsertedIt->second;
    };

    std::map<std::pair<usize, u8>, std::pair<std::string, core::Uuid>> CookedTexCache;
    auto CookSingleTextureSlot = [&](usize GltfTextureIndex, TextureSemantic Semantic,
                                     std::string_view RoleSuffix, std::string& OutLogicalPath,
                                     core::Uuid& OutHash) -> bool {
        const auto Key = std::make_pair(GltfTextureIndex, static_cast<u8>(Semantic));
        if (const auto Found = CookedTexCache.find(Key); Found != CookedTexCache.end()) {
            OutLogicalPath = Found->second.first;
            OutHash = Found->second.second;
            return true;
        }

        const DecodedImageRgba* Decoded = GetDecodedGltfTextureImage(GltfTextureIndex);
        if (Decoded == nullptr) {
            return false;
        }

        const std::string LogicalTex =
            std::format("{}/tex_{}_{}", Prefix, GltfTextureIndex, RoleSuffix);
        const core::Uuid SrcHash = core::Uuid::FromName(LogicalTex);
        const TextureCookResult TexRes =
            CookDecodedTexture(*Decoded, Semantic, SrcHash, Options.GenerateMipmaps);
        if (!TexRes.Success) {
            return false;
        }
        if (!SaveCookedContainer(LogicalTex, asset::AssetKind::Texture, TexRes.ContentHash,
                                 TexRes.ContainerBytes)) {
            return false;
        }
        ++Summary.TexturesCooked;
        CookedTexCache[Key] = {LogicalTex, TexRes.ContentHash};
        OutLogicalPath = LogicalTex;
        OutHash = TexRes.ContentHash;
        return true;
    };

    // 1. Cook all glTF Materials (+ default material fallback if empty).
    std::vector<std::string> CookedMaterialPaths;
    CookedMaterialPaths.reserve(std::max<usize>(1u, Gltf.materials.size()));

    for (usize MatIdx = 0; MatIdx < Gltf.materials.size(); ++MatIdx) {
        const fastgltf::Material& SrcMat = Gltf.materials[MatIdx];
        asset::MaterialAssetData MatData{};
        MatData.LogicalPath = std::format("{}/mat_{}", Prefix, MatIdx);

        MatData.Desc.BaseColorFactor = {
            SrcMat.pbrData.baseColorFactor[0],
            SrcMat.pbrData.baseColorFactor[1],
            SrcMat.pbrData.baseColorFactor[2],
            SrcMat.pbrData.baseColorFactor[3],
        };
        MatData.Desc.MetallicFactor = SrcMat.pbrData.metallicFactor;
        MatData.Desc.RoughnessFactor = SrcMat.pbrData.roughnessFactor;
        MatData.Desc.EmissiveFactor = {
            SrcMat.emissiveFactor[0] * SrcMat.emissiveStrength,
            SrcMat.emissiveFactor[1] * SrcMat.emissiveStrength,
            SrcMat.emissiveFactor[2] * SrcMat.emissiveStrength,
        };
        MatData.Desc.AlphaCutoff = SrcMat.alphaCutoff;
        MatData.Desc.DoubleSided = SrcMat.doubleSided ? 1u : 0u;
        MatData.Desc.ShadingModel =
            SrcMat.unlit ? asset::ShadingModelId::Unlit : asset::ShadingModelId::LitPbr;

        switch (SrcMat.alphaMode) {
            case fastgltf::AlphaMode::Mask:
                MatData.Desc.AlphaMode = asset::MaterialAlphaMode::Mask;
                break;
            case fastgltf::AlphaMode::Blend:
                MatData.Desc.AlphaMode = asset::MaterialAlphaMode::Blend;
                break;
            case fastgltf::AlphaMode::Opaque:
            default:
                MatData.Desc.AlphaMode = asset::MaterialAlphaMode::Opaque;
                break;
        }

        if (SrcMat.pbrData.baseColorTexture.has_value()) {
            core::Uuid TexHash{};
            if (CookSingleTextureSlot(SrcMat.pbrData.baseColorTexture->textureIndex,
                                      TextureSemantic::BaseColorSrgb, "albedo",
                                      MatData.AlbedoTexturePath, TexHash)) {
                MatData.Desc.AlbedoTextureHash = {TexHash.High, TexHash.Low};
            }
        }

        if (SrcMat.normalTexture.has_value()) {
            MatData.Desc.NormalScale = SrcMat.normalTexture->scale;
            core::Uuid TexHash{};
            if (CookSingleTextureSlot(SrcMat.normalTexture->textureIndex,
                                      TextureSemantic::NormalMapLinear, "normal",
                                      MatData.NormalTexturePath, TexHash)) {
                MatData.Desc.NormalTextureHash = {TexHash.High, TexHash.Low};
            }
        }

        if (SrcMat.emissiveTexture.has_value()) {
            core::Uuid TexHash{};
            if (CookSingleTextureSlot(SrcMat.emissiveTexture->textureIndex,
                                      TextureSemantic::EmissiveSrgb, "emissive",
                                      MatData.EmissiveTexturePath, TexHash)) {
                MatData.Desc.EmissiveTextureHash = {TexHash.High, TexHash.Low};
            }
        }

        // Combine Occlusion + MetallicRoughness into unified linear ORM texture when either exists.
        const bool HasMr = SrcMat.pbrData.metallicRoughnessTexture.has_value();
        const bool HasOcc = static_cast<bool>(SrcMat.occlusionTexture);
        if (HasOcc) {
            MatData.Desc.OcclusionStrength = SrcMat.occlusionTexture->strength;
        }
        if (HasMr || HasOcc) {
            const DecodedImageRgba* MrImg =
                HasMr ? GetDecodedGltfTextureImage(
                            SrcMat.pbrData.metallicRoughnessTexture->textureIndex)
                      : nullptr;
            const DecodedImageRgba* OccImg =
                HasOcc ? GetDecodedGltfTextureImage(SrcMat.occlusionTexture->textureIndex)
                       : nullptr;
            if (MrImg != nullptr || OccImg != nullptr) {
                const DecodedImageRgba CombinedOrm = CombineOrmImages(OccImg, MrImg);
                const std::string OrmLogical = std::format("{}/orm_mat_{}", Prefix, MatIdx);
                const TextureCookResult OrmRes =
                    CookDecodedTexture(CombinedOrm, TextureSemantic::LinearData,
                                       core::Uuid::FromName(OrmLogical), Options.GenerateMipmaps);
                if (OrmRes.Success) {
                    if (!SaveCookedContainer(OrmLogical, asset::AssetKind::Texture,
                                             OrmRes.ContentHash, OrmRes.ContainerBytes)) {
                        return Summary;
                    }
                    ++Summary.TexturesCooked;
                    MatData.OrmTexturePath = OrmLogical;
                    MatData.Desc.OrmTextureHash = {OrmRes.ContentHash.High, OrmRes.ContentHash.Low};
                }
            }
        }

        const MaterialCookResult CookedMat =
            CookMaterialData(MatData, core::Uuid::FromName(MatData.LogicalPath));
        if (!CookedMat.Success) {
            Summary.ErrorMessage = CookedMat.ErrorMessage;
            return Summary;
        }
        if (!SaveCookedContainer(MatData.LogicalPath, asset::AssetKind::Material,
                                 CookedMat.ContentHash, CookedMat.ContainerBytes)) {
            return Summary;
        }
        ++Summary.MaterialsCooked;
        CookedMaterialPaths.push_back(MatData.LogicalPath);
    }

    std::string DefaultMaterialPath;
    auto EnsureDefaultMaterialPath = [&]() -> const std::string& {
        if (!DefaultMaterialPath.empty()) {
            return DefaultMaterialPath;
        }
        asset::MaterialAssetData DefaultMat{};
        DefaultMat.LogicalPath = Prefix + "/mat_default";
        const MaterialCookResult CookedMat =
            CookMaterialData(DefaultMat, core::Uuid::FromName(DefaultMat.LogicalPath));
        if (CookedMat.Success &&
            SaveCookedContainer(DefaultMat.LogicalPath, asset::AssetKind::Material,
                                CookedMat.ContentHash, CookedMat.ContainerBytes)) {
            ++Summary.MaterialsCooked;
            DefaultMaterialPath = DefaultMat.LogicalPath;
        }
        return DefaultMaterialPath;
    };

    if (CookedMaterialPaths.empty()) {
        const std::string& FallbackMat = EnsureDefaultMaterialPath();
        if (FallbackMat.empty()) {
            return Summary;
        }
        CookedMaterialPaths.push_back(FallbackMat);
    }

    // 2. Cook all glTF Meshes (preserving optional COLOR_0 and TEXCOORD_1 streams).
    std::vector<std::string> CookedMeshPaths(Gltf.meshes.size());
    for (usize MeshIdx = 0; MeshIdx < Gltf.meshes.size(); ++MeshIdx) {
        const fastgltf::Mesh& SrcMesh = Gltf.meshes[MeshIdx];
        RawMeshCookInput MeshIn{};
        bool AnyHasColor0 = false;
        bool AnyHasUv1 = false;

        // First scan whether any primitive in this mesh supplies COLOR_0 or TEXCOORD_1.
        for (const fastgltf::Primitive& Prim : SrcMesh.primitives) {
            if (Prim.type != fastgltf::PrimitiveType::Triangles) {
                continue;
            }
            if (Prim.findAttribute("COLOR_0") != Prim.attributes.cend()) {
                AnyHasColor0 = true;
            }
            if (Prim.findAttribute("TEXCOORD_1") != Prim.attributes.cend()) {
                AnyHasUv1 = true;
            }
        }
        const bool UseExtraStream = AnyHasColor0 || AnyHasUv1;
        if (UseExtraStream) {
            MeshIn.VertexFlags |= asset::MeshVertexFlags::HasExtraStream;
            if (AnyHasColor0) {
                MeshIn.VertexFlags |= asset::MeshVertexFlags::HasColor0;
            }
            if (AnyHasUv1) {
                MeshIn.VertexFlags |= asset::MeshVertexFlags::HasTexCoord1;
            }
        }

        for (const fastgltf::Primitive& Prim : SrcMesh.primitives) {
            if (Prim.type != fastgltf::PrimitiveType::Triangles) {
                continue;
            }
            const auto PosAttr = Prim.findAttribute("POSITION");
            if (PosAttr == Prim.attributes.cend() || !Prim.indicesAccessor.has_value() ||
                PosAttr->accessorIndex >= Gltf.accessors.size() ||
                *Prim.indicesAccessor >= Gltf.accessors.size()) {
                continue;
            }

            const fastgltf::Accessor& PosAcc = Gltf.accessors[PosAttr->accessorIndex];
            const fastgltf::Accessor& IdxAcc = Gltf.accessors[*Prim.indicesAccessor];
            if (PosAcc.count == 0 || PosAcc.type != fastgltf::AccessorType::Vec3 ||
                IdxAcc.count < 3 || (IdxAcc.count % 3u) != 0u ||
                IdxAcc.type != fastgltf::AccessorType::Scalar) {
                continue;
            }

            std::vector<asset::PbrStaticVertex> PrimVerts(PosAcc.count);
            std::vector<asset::ExtraMeshVertex> PrimExtra;
            if (UseExtraStream) {
                PrimExtra.resize(PosAcc.count);
            }

            fastgltf::iterateAccessorWithIndex<glm::vec3>(
                Gltf, PosAcc, [&](glm::vec3 Val, std::size_t VtxIndex) {
                    PrimVerts[VtxIndex].Position = {Val.x, Val.y, Val.z};
                });

            bool HasNormals = false;
            if (const auto NormAttr = Prim.findAttribute("NORMAL");
                NormAttr != Prim.attributes.cend() &&
                NormAttr->accessorIndex < Gltf.accessors.size()) {
                const fastgltf::Accessor& NormAcc = Gltf.accessors[NormAttr->accessorIndex];
                if (NormAcc.count == PosAcc.count && NormAcc.type == fastgltf::AccessorType::Vec3) {
                    HasNormals = true;
                    fastgltf::iterateAccessorWithIndex<glm::vec3>(
                        Gltf, NormAcc, [&](glm::vec3 Val, std::size_t VtxIndex) {
                            PrimVerts[VtxIndex].Normal = {Val.x, Val.y, Val.z};
                        });
                }
            }

            bool HasTangents = false;
            if (const auto TanAttr = Prim.findAttribute("TANGENT");
                TanAttr != Prim.attributes.cend() &&
                TanAttr->accessorIndex < Gltf.accessors.size()) {
                const fastgltf::Accessor& TanAcc = Gltf.accessors[TanAttr->accessorIndex];
                if (TanAcc.count == PosAcc.count && TanAcc.type == fastgltf::AccessorType::Vec4) {
                    HasTangents = true;
                    fastgltf::iterateAccessorWithIndex<glm::vec4>(
                        Gltf, TanAcc, [&](glm::vec4 Val, std::size_t VtxIndex) {
                            PrimVerts[VtxIndex].Tangent = {Val.x, Val.y, Val.z, Val.w};
                        });
                }
            }

            if (const auto Uv0Attr = Prim.findAttribute("TEXCOORD_0");
                Uv0Attr != Prim.attributes.cend() &&
                Uv0Attr->accessorIndex < Gltf.accessors.size()) {
                const fastgltf::Accessor& Uv0Acc = Gltf.accessors[Uv0Attr->accessorIndex];
                if (Uv0Acc.count == PosAcc.count && Uv0Acc.type == fastgltf::AccessorType::Vec2) {
                    fastgltf::iterateAccessorWithIndex<glm::vec2>(
                        Gltf, Uv0Acc, [&](glm::vec2 Val, std::size_t VtxIndex) {
                            PrimVerts[VtxIndex].Uv0 = {Val.x, Val.y};
                        });
                }
            }

            if (UseExtraStream) {
                if (const auto ColAttr = Prim.findAttribute("COLOR_0");
                    ColAttr != Prim.attributes.cend() &&
                    ColAttr->accessorIndex < Gltf.accessors.size()) {
                    const fastgltf::Accessor& ColAcc = Gltf.accessors[ColAttr->accessorIndex];
                    if (ColAcc.count == PosAcc.count) {
                        if (ColAcc.type == fastgltf::AccessorType::Vec4) {
                            fastgltf::iterateAccessorWithIndex<glm::vec4>(
                                Gltf, ColAcc, [&](glm::vec4 Val, std::size_t VtxIndex) {
                                    PrimExtra[VtxIndex].Color0Rgba8 = PackRgba8Color(Val);
                                });
                        } else if (ColAcc.type == fastgltf::AccessorType::Vec3) {
                            fastgltf::iterateAccessorWithIndex<glm::vec3>(
                                Gltf, ColAcc, [&](glm::vec3 Val, std::size_t VtxIndex) {
                                    PrimExtra[VtxIndex].Color0Rgba8 =
                                        PackRgba8Color(core::Vec4{Val.x, Val.y, Val.z, 1.0f});
                                });
                        }
                    }
                }

                if (const auto Uv1Attr = Prim.findAttribute("TEXCOORD_1");
                    Uv1Attr != Prim.attributes.cend() &&
                    Uv1Attr->accessorIndex < Gltf.accessors.size()) {
                    const fastgltf::Accessor& Uv1Acc = Gltf.accessors[Uv1Attr->accessorIndex];
                    if (Uv1Acc.count == PosAcc.count &&
                        Uv1Acc.type == fastgltf::AccessorType::Vec2) {
                        fastgltf::iterateAccessorWithIndex<glm::vec2>(
                            Gltf, Uv1Acc, [&](glm::vec2 Val, std::size_t VtxIndex) {
                                PrimExtra[VtxIndex].Uv1 = {Val.x, Val.y};
                            });
                    }
                }
            }

            std::vector<u32> PrimIndices(IdxAcc.count);
            fastgltf::iterateAccessorWithIndex<u32>(
                Gltf, IdxAcc, [&](u32 Val, std::size_t IdxPos) { PrimIndices[IdxPos] = Val; });

            GenerateMissingNormalsAndTangents(PrimVerts, PrimIndices, !HasNormals, !HasTangents);

            std::string MatPath;
            if (Prim.materialIndex.has_value() &&
                *Prim.materialIndex < CookedMaterialPaths.size()) {
                MatPath = CookedMaterialPaths[*Prim.materialIndex];
            } else {
                MatPath = EnsureDefaultMaterialPath();
                if (MatPath.empty()) {
                    return Summary;
                }
            }

            u32 LocalMatSlot = 0;
            const auto ExistingSlot = std::ranges::find(MeshIn.MaterialSlotPaths, MatPath);
            if (ExistingSlot != MeshIn.MaterialSlotPaths.end()) {
                LocalMatSlot =
                    static_cast<u32>(std::distance(MeshIn.MaterialSlotPaths.begin(), ExistingSlot));
            } else {
                LocalMatSlot = static_cast<u32>(MeshIn.MaterialSlotPaths.size());
                MeshIn.MaterialSlotPaths.push_back(MatPath);
            }

            const auto BaseVertexOffset = static_cast<u32>(MeshIn.Vertices.size());
            const auto FirstIndex = static_cast<u32>(MeshIn.Indices.size());
            MeshIn.Vertices.insert(MeshIn.Vertices.end(), PrimVerts.begin(), PrimVerts.end());
            if (UseExtraStream) {
                MeshIn.ExtraVertices.insert(MeshIn.ExtraVertices.end(), PrimExtra.begin(),
                                            PrimExtra.end());
            }
            for (u32 LocalIdx : PrimIndices) {
                MeshIn.Indices.push_back(BaseVertexOffset + LocalIdx);
            }

            MeshIn.Submeshes.push_back(RawSubmeshInput{
                .FirstIndex = FirstIndex,
                .IndexCount = static_cast<u32>(PrimIndices.size()),
                .MaterialSlot = LocalMatSlot,
            });
        }

        if (MeshIn.Vertices.empty() || MeshIn.Indices.empty()) {
            continue;
        }

        const std::string LogicalMesh = std::format("{}/mesh_{}", Prefix, MeshIdx);
        const MeshCookResult MeshRes =
            CookMeshData(MeshIn, core::Uuid::FromName(LogicalMesh), Options.GenerateLods);
        if (!MeshRes.Success) {
            Summary.ErrorMessage = MeshRes.ErrorMessage;
            return Summary;
        }
        if (!SaveCookedContainer(LogicalMesh, asset::AssetKind::Mesh, MeshRes.ContentHash,
                                 MeshRes.ContainerBytes)) {
            return Summary;
        }
        ++Summary.MeshesCooked;
        CookedMeshPaths[MeshIdx] = LogicalMesh;
    }

    // 3. Traverse scene hierarchy to build CookedModelEntry prefab metadata (with cycle guard).
    Summary.ModelPrefab.SourceLogicalPath = Prefix;
    std::vector<u8> ActiveAncestors(Gltf.nodes.size(), 0u);
    auto VisitNodeRecursive = [&](auto&& Self, usize NodeIdx, const core::Mat4& ParentTransform,
                                  u32 Depth) -> void {
        if (NodeIdx >= Gltf.nodes.size() || Depth > 256u || ActiveAncestors[NodeIdx] != 0u) {
            return;
        }
        ActiveAncestors[NodeIdx] = 1u;
        const fastgltf::Node& Node = Gltf.nodes[NodeIdx];
        const core::Mat4 WorldMat = ParentTransform * NodeLocalMatrix(Node);

        if (Node.meshIndex.has_value() && *Node.meshIndex < CookedMeshPaths.size() &&
            !CookedMeshPaths[*Node.meshIndex].empty()) {
            asset::CookedModelNodeDesc NodeDesc{};
            NodeDesc.Name = Node.name.empty() ? ("node_" + std::to_string(NodeIdx)) : Node.name;
            NodeDesc.LocalToModel = WorldMat;
            NodeDesc.MeshLogicalPath = CookedMeshPaths[*Node.meshIndex];
            Summary.ModelPrefab.Nodes.push_back(std::move(NodeDesc));
        }

        for (usize ChildIdx : Node.children) {
            Self(Self, ChildIdx, WorldMat, Depth + 1u);
        }
        ActiveAncestors[NodeIdx] = 0u;
    };

    if (!Gltf.scenes.empty()) {
        const usize SceneIdx = Gltf.defaultScene.value_or(0);
        const fastgltf::Scene& Scene = Gltf.scenes[std::min(SceneIdx, Gltf.scenes.size() - 1u)];
        for (usize RootNodeIdx : Scene.nodeIndices) {
            VisitNodeRecursive(VisitNodeRecursive, RootNodeIdx, core::Mat4{1.0f}, 0u);
        }
    } else {
        std::vector<u8> HasParent(Gltf.nodes.size(), 0u);
        for (const fastgltf::Node& Node : Gltf.nodes) {
            for (usize ChildIdx : Node.children) {
                if (ChildIdx < HasParent.size()) {
                    HasParent[ChildIdx] = 1u;
                }
            }
        }
        for (usize NodeIdx = 0; NodeIdx < Gltf.nodes.size(); ++NodeIdx) {
            if (HasParent[NodeIdx] == 0u) {
                VisitNodeRecursive(VisitNodeRecursive, NodeIdx, core::Mat4{1.0f}, 0u);
            }
        }
    }

    // Alias primary mesh directly under Prefix if single-mesh model for convenient scene authoring.
    if (Summary.ModelPrefab.Nodes.size() == 1 &&
        !Summary.ModelPrefab.Nodes[0].MeshLogicalPath.empty()) {
        const std::string& PrimaryMeshKey = Summary.ModelPrefab.Nodes[0].MeshLogicalPath;
        if (ManifestJson["assets"].contains(PrimaryMeshKey)) {
            ManifestJson["assets"][Prefix] = ManifestJson["assets"][PrimaryMeshKey];
        }
    }

    nlohmann::json NodesJson = nlohmann::json::array();
    for (const asset::CookedModelNodeDesc& Node : Summary.ModelPrefab.Nodes) {
        nlohmann::json MatArr = nlohmann::json::array();
        for (int Col = 0; Col < 4; ++Col) {
            for (int Row = 0; Row < 4; ++Row) {
                MatArr.push_back(Node.LocalToModel[Col][Row]);
            }
        }
        NodesJson.push_back({
            {"name", Node.Name},
            {"mesh", Node.MeshLogicalPath},
            {"matrix", std::move(MatArr)},
        });
    }
    ManifestJson["models"][Prefix] = {
        {"nodes", std::move(NodesJson)},
    };

    const std::string ManifestDump = ManifestJson.dump(2) + "\n";
    const std::span<const u8> ManifestBytes(reinterpret_cast<const u8*>(ManifestDump.data()),
                                            ManifestDump.size());
    if (!WriteBinaryFileAtomic(ManifestFile, ManifestBytes)) {
        Summary.ErrorMessage = "Failed writing asset_manifest.json";
        return Summary;
    }

    Summary.Success = true;
    return Summary;
}

}  // namespace plana::cooker
