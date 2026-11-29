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

asset::SkinnedVertexBinary PackSkinWeights(const glm::uvec4& Joints,
                                           const glm::vec4& RawWeights) noexcept {
    asset::SkinnedVertexBinary Out{};
    Out.JointIndices = {
        static_cast<u16>(std::min(Joints.x, 65535u)),
        static_cast<u16>(std::min(Joints.y, 65535u)),
        static_cast<u16>(std::min(Joints.z, 65535u)),
        static_cast<u16>(std::min(Joints.w, 65535u)),
    };

    const std::array<f64, 4> Clean{
        std::isfinite(RawWeights.x) ? std::max(0.0, static_cast<f64>(RawWeights.x)) : 0.0,
        std::isfinite(RawWeights.y) ? std::max(0.0, static_cast<f64>(RawWeights.y)) : 0.0,
        std::isfinite(RawWeights.z) ? std::max(0.0, static_cast<f64>(RawWeights.z)) : 0.0,
        std::isfinite(RawWeights.w) ? std::max(0.0, static_cast<f64>(RawWeights.w)) : 0.0,
    };
    const f64 Sum = Clean[0] + Clean[1] + Clean[2] + Clean[3];
    if (!std::isfinite(Sum) || Sum <= 1e-6) {
        Out.JointIndices = {0u, 0u, 0u, 0u};
        Out.WeightsUnorm16 = {65535u, 0u, 0u, 0u};
        return Out;
    }

    u32 QuantizedSum = 0;
    usize MaxIdx = 0;
    for (usize Idx = 0; Idx < 4u; ++Idx) {
        if (Clean[Idx] > Clean[MaxIdx]) {
            MaxIdx = Idx;
        }
        const auto Quant =
            static_cast<u16>(std::clamp(std::lround((Clean[Idx] / Sum) * 65535.0), 0L, 65535L));
        Out.WeightsUnorm16[Idx] = Quant;
        QuantizedSum += Quant;
    }

    const i32 Diff = 65535 - static_cast<i32>(QuantizedSum);
    const i32 Adjusted = std::clamp(static_cast<i32>(Out.WeightsUnorm16[MaxIdx]) + Diff, 0, 65535);
    Out.WeightsUnorm16[MaxIdx] = static_cast<u16>(Adjusted);
    for (usize Idx = 0; Idx < 4u; ++Idx) {
        if (Out.WeightsUnorm16[Idx] == 0u) {
            Out.JointIndices[Idx] = 0u;
        }
    }
    return Out;
}

std::string SanitizeClipIdentifier(std::string_view RawName, usize FallbackIndex) {
    std::string Out;
    Out.reserve(RawName.size());
    for (char Ch : RawName) {
        if ((Ch >= 'a' && Ch <= 'z') || (Ch >= 'A' && Ch <= 'Z') || (Ch >= '0' && Ch <= '9') ||
            Ch == '_' || Ch == '-') {
            Out.push_back(Ch);
        } else if (Ch == ' ' || Ch == '.') {
            Out.push_back('_');
        }
    }
    if (Out.empty()) {
        return std::format("clip_{}", FallbackIndex);
    }
    return Out;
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
    const bool HasSkin = (Input.VertexFlags & asset::MeshVertexFlags::HasSkinning) != 0 &&
                         Input.SkinVertices.size() == Input.Vertices.size();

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
    std::vector<asset::SkinnedVertexBinary> MergedSkin;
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
        std::vector<asset::SkinnedVertexBinary> SubSkin;
        SubVerts.reserve(Sub.IndexCount);
        if (HasExtra) {
            SubExtra.reserve(Sub.IndexCount);
        }
        if (HasSkin) {
            SubSkin.reserve(Sub.IndexCount);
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
            if (HasSkin) {
                SubSkin.push_back(Input.SkinVertices[SrcVtxIdx]);
            }
        }

        std::vector<u32> Remap(SubVerts.size());
        usize UniqueVertCount = 0;
        if (HasExtra || HasSkin) {
            std::vector<meshopt_Stream> Streams;
            Streams.push_back(meshopt_Stream{
                .data = SubVerts.data(),
                .size = sizeof(asset::PbrStaticVertex),
                .stride = sizeof(asset::PbrStaticVertex),
            });
            if (HasExtra) {
                Streams.push_back(meshopt_Stream{
                    .data = SubExtra.data(),
                    .size = sizeof(asset::ExtraMeshVertex),
                    .stride = sizeof(asset::ExtraMeshVertex),
                });
            }
            if (HasSkin) {
                Streams.push_back(meshopt_Stream{
                    .data = SubSkin.data(),
                    .size = sizeof(asset::SkinnedVertexBinary),
                    .stride = sizeof(asset::SkinnedVertexBinary),
                });
            }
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
        std::vector<asset::SkinnedVertexBinary> UniqueSkin;
        if (HasSkin) {
            UniqueSkin.resize(UniqueVertCount);
            meshopt_remapVertexBuffer(UniqueSkin.data(), SubSkin.data(), SubSkin.size(),
                                      sizeof(asset::SkinnedVertexBinary), Remap.data());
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
        std::vector<asset::SkinnedVertexBinary> OptSkin;
        if (HasSkin) {
            OptSkin.resize(FinalVertCount);
            meshopt_remapVertexBuffer(OptSkin.data(), UniqueSkin.data(), UniqueVertCount,
                                      sizeof(asset::SkinnedVertexBinary), FetchRemap.data());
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
        if (HasSkin) {
            MergedSkin.insert(MergedSkin.end(), OptSkin.begin(), OptSkin.end());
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

    u32 FinalVertexFlags = asset::MeshVertexFlags::None;
    if (HasExtra) {
        FinalVertexFlags |= Input.VertexFlags & (asset::MeshVertexFlags::HasExtraStream |
                                                 asset::MeshVertexFlags::HasColor0 |
                                                 asset::MeshVertexFlags::HasTexCoord1);
    }
    if (HasSkin) {
        FinalVertexFlags |= asset::MeshVertexFlags::HasSkinning;
    }

    Result.Header.TotalVertexCount = static_cast<u32>(MergedVertices.size());
    Result.Header.TotalIndexCount = static_cast<u32>(MergedIndices.size());
    Result.Header.SubmeshCount = static_cast<u32>(CookedSubmeshes.size());
    Result.Header.MaterialSlotCount = static_cast<u32>(Input.MaterialSlotPaths.size());
    Result.Header.VertexFlags = FinalVertexFlags;
    ComputeBoundsForIndices(MergedVertices, AllVertSeq, Result.Header.BoundsMin,
                            Result.Header.BoundsMax, Result.Header.BoundingSphere);
    if (HasSkin) {
        // Conservative radius inflation around whole-mesh center so articulated limbs and
        // multi-submesh accessories never get falsely frustum/shadow culled.
        Result.Header.BoundingSphere[3] = Result.Header.BoundingSphere[3] * 1.45f + 0.45f;
        for (asset::SubmeshBinaryDesc& Sub : CookedSubmeshes) {
            Sub.BoundingSphere[0] = Result.Header.BoundingSphere[0];
            Sub.BoundingSphere[1] = Result.Header.BoundingSphere[1];
            Sub.BoundingSphere[2] = Result.Header.BoundingSphere[2];
            Sub.BoundingSphere[3] =
                std::max(Result.Header.BoundingSphere[3], Sub.BoundingSphere[3] * 1.45f + 0.45f);
        }
    }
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
    if (HasSkin) {
        Chunks.push_back(asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkVertexSkin,
            .Payload = std::span<const u8>(reinterpret_cast<const u8*>(MergedSkin.data()),
                                           MergedSkin.size() * sizeof(asset::SkinnedVertexBinary)),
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

SkeletonCookResult CookSkeletonData(const asset::SkeletonAssetData& Skeleton,
                                    const core::Uuid& SourceHash) {
    SkeletonCookResult Result{};
    if (Skeleton.Joints.empty() || Skeleton.Joints.size() > 1024u) {
        Result.ErrorMessage = "Skeleton must have 1..1024 joints";
        return Result;
    }

    asset::SkeletonHeaderBinaryDesc Hdr{};
    Hdr.JointCount = static_cast<u32>(Skeleton.Joints.size());
    Hdr.RootJointIndex = std::min(Skeleton.RootJointIndex, Hdr.JointCount - 1u);

    std::vector<asset::SkeletonJointBinaryDesc> JointBins(Hdr.JointCount);
    std::string NameBlob;

    for (u32 Idx = 0; Idx < Hdr.JointCount; ++Idx) {
        const asset::SkeletonJointDesc& Src = Skeleton.Joints[Idx];
        asset::SkeletonJointBinaryDesc& Dst = JointBins[Idx];
        Dst.ParentIndex = Src.ParentIndex;
        Dst.NameOffset = static_cast<u32>(NameBlob.size());
        Dst.NameLength = static_cast<u32>(Src.Name.size());
        NameBlob.append(Src.Name);

        Dst.BindTranslation = {Src.BindTranslation.x, Src.BindTranslation.y, Src.BindTranslation.z};
        Dst.BindRotationXyzw = {Src.BindRotation.x, Src.BindRotation.y, Src.BindRotation.z,
                                Src.BindRotation.w};
        Dst.BindScale = {Src.BindScale.x, Src.BindScale.y, Src.BindScale.z};
        for (usize Col = 0; Col < 4u; ++Col) {
            for (usize Row = 0; Row < 4u; ++Row) {
                Dst.InverseBindColMajor[Col * 4u + Row] =
                    Src.InverseBindMatrix[static_cast<int>(Col)][static_cast<int>(Row)];
            }
        }
    }

    std::vector<asset::AssetChunkWriteInput> Chunks;
    Chunks.push_back(asset::AssetChunkWriteInput{
        .ChunkId = asset::ChunkSkeletonHeader,
        .Payload = std::span<const u8>(reinterpret_cast<const u8*>(&Hdr), sizeof(Hdr)),
    });
    Chunks.push_back(asset::AssetChunkWriteInput{
        .ChunkId = asset::ChunkSkeletonJoints,
        .Payload = std::span<const u8>(reinterpret_cast<const u8*>(JointBins.data()),
                                       JointBins.size() * sizeof(asset::SkeletonJointBinaryDesc)),
    });
    if (!NameBlob.empty()) {
        Chunks.push_back(asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkSkeletonNames,
            .Payload =
                std::span<const u8>(reinterpret_cast<const u8*>(NameBlob.data()), NameBlob.size()),
        });
    }

    if (!asset::SerializeAssetContainer(asset::AssetKind::Skeleton, SourceHash, Chunks,
                                        Result.ContainerBytes, &Result.ContentHash)) {
        Result.ErrorMessage = "SerializeAssetContainer failed for skeleton";
        return Result;
    }
    Result.Success = true;
    return Result;
}

AnimationCookResult CookAnimationData(const asset::AnimationAssetData& Animation,
                                      const core::Uuid& SourceHash) {
    AnimationCookResult Result{};
    if (Animation.Channels.empty() || Animation.KeyframeTimes.empty() ||
        Animation.KeyframeValues.empty()) {
        Result.ErrorMessage = "Animation clip has empty channels or keyframes";
        return Result;
    }

    asset::AnimationHeaderBinaryDesc Hdr{};
    Hdr.DurationSeconds = std::max(0.0f, Animation.DurationSeconds);
    Hdr.ChannelCount = static_cast<u32>(Animation.Channels.size());
    Hdr.TotalTimeFloatCount = static_cast<u32>(Animation.KeyframeTimes.size());
    Hdr.TotalValueFloatCount = static_cast<u32>(Animation.KeyframeValues.size());

    const nlohmann::json MetaJson{{"clip_name", Animation.ClipName}};
    const std::string MetaText = MetaJson.dump();

    const std::array<asset::AssetChunkWriteInput, 5> Chunks = {{
        {
            .ChunkId = asset::ChunkAnimationHeader,
            .Payload = std::span<const u8>(reinterpret_cast<const u8*>(&Hdr), sizeof(Hdr)),
        },
        {
            .ChunkId = asset::ChunkAnimationChannels,
            .Payload = std::span<const u8>(
                reinterpret_cast<const u8*>(Animation.Channels.data()),
                Animation.Channels.size() * sizeof(asset::AnimationChannelBinaryDesc)),
        },
        {
            .ChunkId = asset::ChunkAnimationTimes,
            .Payload =
                std::span<const u8>(reinterpret_cast<const u8*>(Animation.KeyframeTimes.data()),
                                    Animation.KeyframeTimes.size() * sizeof(f32)),
        },
        {
            .ChunkId = asset::ChunkAnimationValues,
            .Payload =
                std::span<const u8>(reinterpret_cast<const u8*>(Animation.KeyframeValues.data()),
                                    Animation.KeyframeValues.size() * sizeof(f32)),
        },
        {
            .ChunkId = asset::ChunkJsonMetadata,
            .Payload =
                std::span<const u8>(reinterpret_cast<const u8*>(MetaText.data()), MetaText.size()),
        },
    }};

    if (!asset::SerializeAssetContainer(asset::AssetKind::Animation, SourceHash, Chunks,
                                        Result.ContainerBytes, &Result.ContentHash)) {
        Result.ErrorMessage = "SerializeAssetContainer failed for animation";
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

    constexpr auto LoadOptions =
        fastgltf::Options::LoadExternalBuffers | fastgltf::Options::LoadExternalImages |
        fastgltf::Options::GenerateMeshIndices | fastgltf::Options::DecomposeNodeMatrices;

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

    // 2. Cook all glTF Meshes (preserving optional COLOR_0, TEXCOORD_1, and JOINTS_0/WEIGHTS_0).
    std::vector<std::string> CookedMeshPaths(Gltf.meshes.size());
    for (usize MeshIdx = 0; MeshIdx < Gltf.meshes.size(); ++MeshIdx) {
        const fastgltf::Mesh& SrcMesh = Gltf.meshes[MeshIdx];
        RawMeshCookInput MeshIn{};
        bool AnyHasColor0 = false;
        bool AnyHasUv1 = false;
        bool AnyHasSkin = false;

        // First scan whether any primitive in this mesh supplies COLOR_0, TEXCOORD_1, or skinning.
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
            if (Prim.findAttribute("JOINTS_0") != Prim.attributes.cend() &&
                Prim.findAttribute("WEIGHTS_0") != Prim.attributes.cend()) {
                AnyHasSkin = true;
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
        if (AnyHasSkin) {
            MeshIn.VertexFlags |= asset::MeshVertexFlags::HasSkinning;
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
            std::vector<asset::SkinnedVertexBinary> PrimSkin;
            if (UseExtraStream) {
                PrimExtra.resize(PosAcc.count);
            }
            if (AnyHasSkin) {
                PrimSkin.resize(PosAcc.count);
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

            if (AnyHasSkin) {
                const auto JointsAttr = Prim.findAttribute("JOINTS_0");
                const auto WeightsAttr = Prim.findAttribute("WEIGHTS_0");
                if (JointsAttr != Prim.attributes.cend() && WeightsAttr != Prim.attributes.cend() &&
                    JointsAttr->accessorIndex < Gltf.accessors.size() &&
                    WeightsAttr->accessorIndex < Gltf.accessors.size()) {
                    const fastgltf::Accessor& JAcc = Gltf.accessors[JointsAttr->accessorIndex];
                    const fastgltf::Accessor& WAcc = Gltf.accessors[WeightsAttr->accessorIndex];
                    if (JAcc.count == PosAcc.count && WAcc.count == PosAcc.count &&
                        JAcc.type == fastgltf::AccessorType::Vec4 &&
                        WAcc.type == fastgltf::AccessorType::Vec4) {
                        std::vector<glm::uvec4> RawJoints(PosAcc.count, glm::uvec4{0u});
                        std::vector<glm::vec4> RawWeights(PosAcc.count,
                                                          glm::vec4{1.0f, 0.0f, 0.0f, 0.0f});
                        fastgltf::iterateAccessorWithIndex<glm::uvec4>(
                            Gltf, JAcc, [&](glm::uvec4 Val, std::size_t VtxIndex) {
                                RawJoints[VtxIndex] = Val;
                            });
                        fastgltf::iterateAccessorWithIndex<glm::vec4>(
                            Gltf, WAcc, [&](glm::vec4 Val, std::size_t VtxIndex) {
                                RawWeights[VtxIndex] = Val;
                            });
                        for (usize VtxIndex = 0; VtxIndex < PosAcc.count; ++VtxIndex) {
                            PrimSkin[VtxIndex] =
                                PackSkinWeights(RawJoints[VtxIndex], RawWeights[VtxIndex]);
                        }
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
            if (AnyHasSkin) {
                MeshIn.SkinVertices.insert(MeshIn.SkinVertices.end(), PrimSkin.begin(),
                                           PrimSkin.end());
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

    // 3. Cook all glTF Skins (Skeletons) & Animations.
    std::vector<i32> NodeParentIndices(Gltf.nodes.size(), -1);
    for (usize ParentIdx = 0; ParentIdx < Gltf.nodes.size(); ++ParentIdx) {
        for (usize ChildIdx : Gltf.nodes[ParentIdx].children) {
            if (ChildIdx < NodeParentIndices.size()) {
                NodeParentIndices[ChildIdx] = static_cast<i32>(ParentIdx);
            }
        }
    }

    const auto ExtractNodeLocalMatrix = [](const fastgltf::Node& Node) -> core::Mat4 {
        if (const auto* Trs = std::get_if<fastgltf::TRS>(&Node.transform)) {
            const core::Vec3 T{Trs->translation[0], Trs->translation[1], Trs->translation[2]};
            const core::Quat RawQ{Trs->rotation[3], Trs->rotation[0], Trs->rotation[1],
                                  Trs->rotation[2]};
            const f32 QLenSq = glm::dot(RawQ, RawQ);
            const core::Quat R =
                (QLenSq > 1e-8f) ? glm::normalize(RawQ) : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
            const core::Vec3 S{Trs->scale[0], Trs->scale[1], Trs->scale[2]};
            return glm::translate(core::Mat4{1.0f}, T) * glm::mat4_cast(R) *
                   glm::scale(core::Mat4{1.0f}, S);
        }
        if (const auto* RawMat = std::get_if<fastgltf::math::fmat4x4>(&Node.transform)) {
            core::Mat4 Out{1.0f};
            for (usize Col = 0; Col < 4u; ++Col) {
                for (usize Row = 0; Row < 4u; ++Row) {
                    Out[static_cast<int>(Col)][static_cast<int>(Row)] = (*RawMat)[Col][Row];
                }
            }
            return Out;
        }
        return core::Mat4{1.0f};
    };

    const auto DecomposeTrs = [](const core::Mat4& Mat, core::Vec3& OutT, core::Quat& OutR,
                                 core::Vec3& OutS) {
        OutT = core::Vec3{Mat[3]};
        core::Vec3 Col0{Mat[0]};
        core::Vec3 Col1{Mat[1]};
        core::Vec3 Col2{Mat[2]};
        f32 Sx = glm::length(Col0);
        const f32 Sy = glm::length(Col1);
        const f32 Sz = glm::length(Col2);
        if (Sx <= 1e-6f || Sy <= 1e-6f || Sz <= 1e-6f) {
            OutR = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
            OutS = core::Vec3{1.0f, 1.0f, 1.0f};
            return;
        }
        core::Mat3 Rot3{Col0 / Sx, Col1 / Sy, Col2 / Sz};
        if (glm::determinant(Rot3) < 0.0f) {
            Sx = -Sx;
            Rot3[0] = -Rot3[0];
        }
        OutS = core::Vec3{Sx, Sy, Sz};
        OutR = glm::normalize(glm::quat_cast(Rot3));
    };

    std::vector<std::string> CookedSkinPaths(Gltf.skins.size());
    std::unordered_map<usize, u32> PrimaryNodeToJointIndex;
    std::unordered_map<usize, core::Mat4> RootJointAncestorPrefix;
    bool BoundPrimarySkin = false;

    for (usize SkinIdx = 0; SkinIdx < Gltf.skins.size(); ++SkinIdx) {
        const fastgltf::Skin& SrcSkin = Gltf.skins[SkinIdx];
        if (SrcSkin.joints.empty()) {
            continue;
        }

        asset::SkeletonAssetData SkelData{};
        SkelData.LogicalPath = std::format("{}/skeleton_{}", Prefix, SkinIdx);
        SkelData.Joints.resize(SrcSkin.joints.size());

        std::unordered_map<usize, u32> SkinNodeToJoint;
        for (usize JIdx = 0; JIdx < SrcSkin.joints.size(); ++JIdx) {
            SkinNodeToJoint[SrcSkin.joints[JIdx]] = static_cast<u32>(JIdx);
            if (!PrimaryNodeToJointIndex.contains(SrcSkin.joints[JIdx])) {
                PrimaryNodeToJointIndex[SrcSkin.joints[JIdx]] = static_cast<u32>(JIdx);
            }
        }

        std::vector<core::Mat4> InvBindMats(SrcSkin.joints.size(), core::Mat4{1.0f});
        if (SrcSkin.inverseBindMatrices.has_value() &&
            *SrcSkin.inverseBindMatrices < Gltf.accessors.size()) {
            const fastgltf::Accessor& IbmAcc = Gltf.accessors[*SrcSkin.inverseBindMatrices];
            if (IbmAcc.count == SrcSkin.joints.size() &&
                IbmAcc.type == fastgltf::AccessorType::Mat4) {
                fastgltf::iterateAccessorWithIndex<glm::mat4>(
                    Gltf, IbmAcc,
                    [&](glm::mat4 Val, std::size_t JIdx) { InvBindMats[JIdx] = Val; });
            }
        }

        bool FoundRoot = false;
        for (usize JIdx = 0; JIdx < SrcSkin.joints.size(); ++JIdx) {
            const usize NodeIdx = SrcSkin.joints[JIdx];
            asset::SkeletonJointDesc& DstJoint = SkelData.Joints[JIdx];
            DstJoint.InverseBindMatrix = InvBindMats[JIdx];

            if (NodeIdx < Gltf.nodes.size()) {
                const fastgltf::Node& JointNode = Gltf.nodes[NodeIdx];
                DstJoint.Name =
                    JointNode.name.empty() ? std::format("joint_{}", JIdx) : JointNode.name;

                // Walk up past any non-joint intermediate/armature nodes to find nearest joint
                // parent and fold non-joint ancestor transforms (e.g. Blender Armature 0.01 scale /
                // -90 deg X rotation) into this joint's bind transform per glTF 2.0 §3.7.3.2.
                core::Mat4 NonJointPrefix{1.0f};
                i32 CursorParent = NodeParentIndices[NodeIdx];
                usize GuardHops = 0;
                while (CursorParent >= 0 && GuardHops < Gltf.nodes.size()) {
                    const auto CursorUsize = static_cast<usize>(CursorParent);
                    if (const auto FoundParentJoint = SkinNodeToJoint.find(CursorUsize);
                        FoundParentJoint != SkinNodeToJoint.end()) {
                        DstJoint.ParentIndex = static_cast<i32>(FoundParentJoint->second);
                        break;
                    }
                    NonJointPrefix =
                        ExtractNodeLocalMatrix(Gltf.nodes[CursorUsize]) * NonJointPrefix;
                    CursorParent = NodeParentIndices[CursorUsize];
                    ++GuardHops;
                }

                const core::Mat4 EffectiveBindLocal =
                    NonJointPrefix * ExtractNodeLocalMatrix(JointNode);
                DecomposeTrs(EffectiveBindLocal, DstJoint.BindTranslation, DstJoint.BindRotation,
                             DstJoint.BindScale);
                if (DstJoint.ParentIndex < 0) {
                    RootJointAncestorPrefix[NodeIdx] = NonJointPrefix;
                }
            }
            if (DstJoint.ParentIndex < 0 && !FoundRoot) {
                SkelData.RootJointIndex = static_cast<u32>(JIdx);
                FoundRoot = true;
            }
        }

        const SkeletonCookResult SkelRes =
            CookSkeletonData(SkelData, core::Uuid::FromName(SkelData.LogicalPath));
        if (!SkelRes.Success) {
            Summary.ErrorMessage = SkelRes.ErrorMessage;
            return Summary;
        }
        if (!SaveCookedContainer(SkelData.LogicalPath, asset::AssetKind::Skeleton,
                                 SkelRes.ContentHash, SkelRes.ContainerBytes)) {
            return Summary;
        }
        ++Summary.SkeletonsCooked;
        CookedSkinPaths[SkinIdx] = SkelData.LogicalPath;

        if (!BoundPrimarySkin) {
            BoundPrimarySkin = true;
            const std::string AliasKey = Prefix + "/skeleton";
            ManifestJson["assets"][AliasKey] = ManifestJson["assets"][SkelData.LogicalPath];
            Summary.ModelPrefab.SkeletonLogicalPath = AliasKey;
        }
    }

    if (!PrimaryNodeToJointIndex.empty()) {
        std::unordered_map<std::string, u32> UsedClipIds;
        for (usize AnimIdx = 0; AnimIdx < Gltf.animations.size(); ++AnimIdx) {
            const fastgltf::Animation& SrcAnim = Gltf.animations[AnimIdx];
            std::string ClipId = SanitizeClipIdentifier(SrcAnim.name, AnimIdx);
            const u32 CollisionIdx = UsedClipIds[ClipId]++;
            if (CollisionIdx > 0u) {
                ClipId = std::format("{}_{}", ClipId, CollisionIdx);
            }

            asset::AnimationAssetData AnimData{};
            AnimData.ClipName = SrcAnim.name.empty() ? ClipId : SrcAnim.name;
            AnimData.LogicalPath = std::format("{}/anim_{}", Prefix, ClipId);

            for (const fastgltf::AnimationChannel& SrcChan : SrcAnim.channels) {
                if (!SrcChan.nodeIndex.has_value() ||
                    SrcChan.samplerIndex >= SrcAnim.samplers.size()) {
                    continue;
                }
                const auto JointIt = PrimaryNodeToJointIndex.find(*SrcChan.nodeIndex);
                if (JointIt == PrimaryNodeToJointIndex.end()) {
                    continue;
                }

                asset::AnimationTargetProperty Prop{};
                if (SrcChan.path == fastgltf::AnimationPath::Translation) {
                    Prop = asset::AnimationTargetProperty::Translation;
                } else if (SrcChan.path == fastgltf::AnimationPath::Rotation) {
                    Prop = asset::AnimationTargetProperty::Rotation;
                } else if (SrcChan.path == fastgltf::AnimationPath::Scale) {
                    Prop = asset::AnimationTargetProperty::Scale;
                } else {
                    continue;
                }

                const fastgltf::AnimationSampler& SrcSampler =
                    SrcAnim.samplers[SrcChan.samplerIndex];
                if (SrcSampler.inputAccessor >= Gltf.accessors.size() ||
                    SrcSampler.outputAccessor >= Gltf.accessors.size()) {
                    continue;
                }
                const fastgltf::Accessor& TimeAcc = Gltf.accessors[SrcSampler.inputAccessor];
                const fastgltf::Accessor& OutAcc = Gltf.accessors[SrcSampler.outputAccessor];
                if (TimeAcc.count == 0 || TimeAcc.type != fastgltf::AccessorType::Scalar) {
                    continue;
                }

                const bool IsCubic =
                    (SrcSampler.interpolation == fastgltf::AnimationInterpolation::CubicSpline);
                const usize ExpectedOutCount = IsCubic ? (TimeAcc.count * 3u) : TimeAcc.count;
                if (OutAcc.count != ExpectedOutCount) {
                    continue;
                }

                const u32 FirstTime = static_cast<u32>(AnimData.KeyframeTimes.size());
                const u32 FirstVal = static_cast<u32>(AnimData.KeyframeValues.size());

                std::vector<f32> Times(TimeAcc.count, 0.0f);
                f32 PrevValidTime = 0.0f;
                fastgltf::iterateAccessorWithIndex<f32>(
                    Gltf, TimeAcc, [&](f32 Val, std::size_t Idx) {
                        const f32 SafeT = std::isfinite(Val) ? std::max({PrevValidTime, 0.0f, Val})
                                                             : PrevValidTime;
                        Times[Idx] = SafeT;
                        PrevValidTime = SafeT;
                        AnimData.DurationSeconds = std::max(AnimData.DurationSeconds, SafeT);
                    });
                AnimData.KeyframeTimes.insert(AnimData.KeyframeTimes.end(), Times.begin(),
                                              Times.end());

                if (Prop == asset::AnimationTargetProperty::Rotation) {
                    if (OutAcc.type != fastgltf::AccessorType::Vec4) {
                        AnimData.KeyframeTimes.resize(FirstTime);
                        continue;
                    }
                    std::vector<glm::vec4> RawQuats(OutAcc.count);
                    fastgltf::iterateAccessorWithIndex<glm::vec4>(
                        Gltf, OutAcc, [&](glm::vec4 Val, std::size_t Idx) { RawQuats[Idx] = Val; });
                    for (usize SampleIdx = 0; SampleIdx < TimeAcc.count; ++SampleIdx) {
                        glm::vec4 Q = IsCubic ? RawQuats[SampleIdx * 3u + 1u] : RawQuats[SampleIdx];
                        if (!std::isfinite(Q.x) || !std::isfinite(Q.y) || !std::isfinite(Q.z) ||
                            !std::isfinite(Q.w)) {
                            Q = glm::vec4{0.0f, 0.0f, 0.0f, 1.0f};
                        }
                        AnimData.KeyframeValues.push_back(Q.x);
                        AnimData.KeyframeValues.push_back(Q.y);
                        AnimData.KeyframeValues.push_back(Q.z);
                        AnimData.KeyframeValues.push_back(Q.w);
                    }
                } else {
                    if (OutAcc.type != fastgltf::AccessorType::Vec3) {
                        AnimData.KeyframeTimes.resize(FirstTime);
                        continue;
                    }
                    std::vector<glm::vec3> RawVecs(OutAcc.count);
                    fastgltf::iterateAccessorWithIndex<glm::vec3>(
                        Gltf, OutAcc, [&](glm::vec3 Val, std::size_t Idx) { RawVecs[Idx] = Val; });
                    for (usize SampleIdx = 0; SampleIdx < TimeAcc.count; ++SampleIdx) {
                        glm::vec3 V = IsCubic ? RawVecs[SampleIdx * 3u + 1u] : RawVecs[SampleIdx];
                        if (!std::isfinite(V.x) || !std::isfinite(V.y) || !std::isfinite(V.z)) {
                            V = (Prop == asset::AnimationTargetProperty::Scale)
                                    ? glm::vec3{1.0f, 1.0f, 1.0f}
                                    : glm::vec3{0.0f, 0.0f, 0.0f};
                        }
                        AnimData.KeyframeValues.push_back(V.x);
                        AnimData.KeyframeValues.push_back(V.y);
                        AnimData.KeyframeValues.push_back(V.z);
                    }
                }

                AnimData.Channels.push_back(asset::AnimationChannelBinaryDesc{
                    .TargetJointIndex = JointIt->second,
                    .TargetProperty = Prop,
                    .Interpolation =
                        (SrcSampler.interpolation == fastgltf::AnimationInterpolation::Step)
                            ? asset::AnimationInterpolation::Step
                            : asset::AnimationInterpolation::Linear,
                    .SampleCount = static_cast<u32>(TimeAcc.count),
                    .FirstTimeIndex = FirstTime,
                    .FirstValueIndex = FirstVal,
                });
            }

            if (AnimData.Channels.empty()) {
                continue;
            }

            const AnimationCookResult AnimRes =
                CookAnimationData(AnimData, core::Uuid::FromName(AnimData.LogicalPath));
            if (!AnimRes.Success) {
                Summary.ErrorMessage = AnimRes.ErrorMessage;
                return Summary;
            }
            if (!SaveCookedContainer(AnimData.LogicalPath, asset::AssetKind::Animation,
                                     AnimRes.ContentHash, AnimRes.ContainerBytes)) {
                return Summary;
            }
            ++Summary.AnimationsCooked;
            Summary.ModelPrefab.AnimationLogicalPaths.push_back(AnimData.LogicalPath);
        }
    }

    // 4. Traverse scene hierarchy to build CookedModelEntry prefab metadata (with cycle guard).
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
            // Per glTF 2.0 §3.7.3.3, skinned mesh nodes ignore their own node transform.
            const bool IsSkinnedNode = Node.skinIndex.has_value() &&
                                       *Node.skinIndex < CookedSkinPaths.size() &&
                                       !CookedSkinPaths[*Node.skinIndex].empty();
            NodeDesc.LocalToModel = IsSkinnedNode ? core::Mat4{1.0f} : WorldMat;
            NodeDesc.MeshLogicalPath = CookedMeshPaths[*Node.meshIndex];
            if (IsSkinnedNode) {
                NodeDesc.SkeletonLogicalPath = CookedSkinPaths[*Node.skinIndex];
            }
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
        nlohmann::json NodeObj{
            {"name", Node.Name},
            {"mesh", Node.MeshLogicalPath},
            {"matrix", std::move(MatArr)},
        };
        if (!Node.SkeletonLogicalPath.empty()) {
            NodeObj["skeleton"] = Node.SkeletonLogicalPath;
        }
        NodesJson.push_back(std::move(NodeObj));
    }
    nlohmann::json ModelEntryJson{
        {"nodes", std::move(NodesJson)},
    };
    if (!Summary.ModelPrefab.SkeletonLogicalPath.empty()) {
        ModelEntryJson["skeleton"] = Summary.ModelPrefab.SkeletonLogicalPath;
    }
    if (!Summary.ModelPrefab.AnimationLogicalPaths.empty()) {
        ModelEntryJson["animations"] = Summary.ModelPrefab.AnimationLogicalPaths;
    }
    ManifestJson["models"][Prefix] = std::move(ModelEntryJson);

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
