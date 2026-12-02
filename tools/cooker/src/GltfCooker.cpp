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

#include "plana/asset/MmdRig.h"
#include "plana/cooker/HumanoidAutoMapper.h"
#include "plana/cooker/MmdRigCooker.h"
#include "plana/cooker/SpringBoneCooker.h"
#include "plana/cooker/TextureCooker.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"

namespace plana::cooker {

namespace {

u32 PackRgba8Color(const core::Vec4& Color) noexcept {
    const auto ToByte = [](f32 Val) -> u32 {
        return static_cast<u32>(std::lround(std::clamp(Val, 0.0f, 1.0f) * 255.0f));
    };
    return (ToByte(Color.x) << 0u) | (ToByte(Color.y) << 8u) | (ToByte(Color.z) << 16u) | (ToByte(Color.w) << 24u);
}

asset::SkinnedVertexBinary PackSkinWeights(const glm::uvec4& Joints, const glm::vec4& RawWeights) noexcept {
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
        const auto Quant = static_cast<u16>(std::clamp(std::lround((Clean[Idx] / Sum) * 65535.0), 0L, 65535L));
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
        if ((Ch >= 'a' && Ch <= 'z') || (Ch >= 'A' && Ch <= 'Z') || (Ch >= '0' && Ch <= '9') || Ch == '_' ||
            Ch == '-') {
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

void GenerateMissingNormalsAndTangents(
    std::vector<asset::PbrStaticVertex>& Vertices,
    std::span<const u32> Indices,
    bool MissingNormals,
    bool MissingTangents
) {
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
            const core::Vec3 P0{Vertices[I0].Position[0], Vertices[I0].Position[1], Vertices[I0].Position[2]};
            const core::Vec3 P1{Vertices[I1].Position[0], Vertices[I1].Position[1], Vertices[I1].Position[2]};
            const core::Vec3 P2{Vertices[I2].Position[0], Vertices[I2].Position[1], Vertices[I2].Position[2]};
            const core::Vec3 FaceN = glm::cross(P1 - P0, P2 - P0);
            AccumNormals[I0] += FaceN;
            AccumNormals[I1] += FaceN;
            AccumNormals[I2] += FaceN;
        }
        for (usize Idx = 0; Idx < Vertices.size(); ++Idx) {
            const f32 LenSq = glm::dot(AccumNormals[Idx], AccumNormals[Idx]);
            const core::Vec3 Norm =
                LenSq > 1e-10f ? (AccumNormals[Idx] / std::sqrt(LenSq)) : core::Vec3{0.0f, 1.0f, 0.0f};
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

            const core::Vec3 P0{Vertices[I0].Position[0], Vertices[I0].Position[1], Vertices[I0].Position[2]};
            const core::Vec3 P1{Vertices[I1].Position[0], Vertices[I1].Position[1], Vertices[I1].Position[2]};
            const core::Vec3 P2{Vertices[I2].Position[0], Vertices[I2].Position[1], Vertices[I2].Position[2]};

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
            const core::Vec3 Norm{Vertices[Idx].Normal[0], Vertices[Idx].Normal[1], Vertices[Idx].Normal[2]};
            const core::Vec3 RawT = Tan1[Idx];
            core::Vec3 OrthoT = RawT - Norm * glm::dot(Norm, RawT);
            const f32 LenSq = glm::dot(OrthoT, OrthoT);
            if (LenSq > 1e-8f) {
                OrthoT /= std::sqrt(LenSq);
                // glTF 2.0 UV (0,0) is top-left (+V points down), whereas OpenGL normal map +Y
                // bitangent points up (-dP/dv).
                const f32 Handedness = (glm::dot(glm::cross(Norm, OrthoT), Tan2[Idx]) > 0.0f) ? -1.0f : 1.0f;
                Vertices[Idx].Tangent = {OrthoT.x, OrthoT.y, OrthoT.z, Handedness};
            } else {
                const core::Vec3 Axis =
                    (std::abs(Norm.y) < 0.99f) ? core::Vec3{0.0f, 1.0f, 0.0f} : core::Vec3{1.0f, 0.0f, 0.0f};
                const core::Vec3 FallbackT = glm::normalize(glm::cross(Axis, Norm));
                Vertices[Idx].Tangent = {FallbackT.x, FallbackT.y, FallbackT.z, 1.0f};
            }
        }
    }
}

bool ExtractEncodedImageBytes(
    const fastgltf::Asset& GltfAsset,
    usize ImageIndex,
    const std::filesystem::path& BaseDir,
    std::vector<u8>& OutBytes
) {
    OutBytes.clear();
    if (ImageIndex >= GltfAsset.images.size()) {
        return false;
    }

    const fastgltf::Image& Img = GltfAsset.images[ImageIndex];
    return std::visit(
        [&](const auto& Source) -> bool {
            using SourceType = std::decay_t<decltype(Source)>;
            if constexpr (
                std::is_same_v<SourceType, fastgltf::sources::Array> ||
                std::is_same_v<SourceType, fastgltf::sources::Vector> ||
                std::is_same_v<SourceType, fastgltf::sources::ByteView>
            ) {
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
                        if constexpr (
                            std::is_same_v<BufSourceType, fastgltf::sources::Array> ||
                            std::is_same_v<BufSourceType, fastgltf::sources::Vector> ||
                            std::is_same_v<BufSourceType, fastgltf::sources::ByteView>
                        ) {
                            if (View.byteOffset + View.byteLength > BufData.bytes.size()) {
                                return false;
                            }
                            OutBytes.resize(View.byteLength);
                            std::memcpy(OutBytes.data(), BufData.bytes.data() + View.byteOffset, View.byteLength);
                            return !OutBytes.empty();
                        } else {
                            return false;
                        }
                    },
                    Buf.data
                );
            } else if constexpr (std::is_same_v<SourceType, fastgltf::sources::URI>) {
                const std::filesystem::path RelUri = Source.uri->fspath();
                if (RelUri.empty() || RelUri.is_absolute() || RelUri.has_root_name() || RelUri.has_root_directory()) {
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
        Img.data
    );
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
            Out.write(reinterpret_cast<const char*>(Bytes.data()), static_cast<std::streamsize>(Bytes.size()));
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
        const core::Vec3 Trans{TrsPtr->translation[0], TrsPtr->translation[1], TrsPtr->translation[2]};
        const core::Quat RawRot{TrsPtr->rotation[3], TrsPtr->rotation[0], TrsPtr->rotation[1], TrsPtr->rotation[2]};
        const f32 RotLenSq = glm::dot(RawRot, RawRot);
        const core::Quat Rot = (RotLenSq > 1e-8f) ? (RawRot / std::sqrt(RotLenSq)) : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
        const core::Vec3 Scl{TrsPtr->scale[0], TrsPtr->scale[1], TrsPtr->scale[2]};
        return glm::translate(core::Mat4{1.0f}, Trans) * glm::mat4_cast(Rot) * glm::scale(core::Mat4{1.0f}, Scl);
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

[[nodiscard]] std::string ToLowerAscii(std::string_view Text) {
    std::string Lower(Text);
    std::ranges::transform(Lower, Lower.begin(), [](unsigned char Ch) {
        return static_cast<char>(std::tolower(Ch));
    });
    return Lower;
}

[[nodiscard]] bool ParsePartRoleName(std::string_view Name, asset::MaterialPartRole& OutRole) {
    const std::string Lower = ToLowerAscii(Name);
    static constexpr std::array<std::pair<std::string_view, asset::MaterialPartRole>, 8> Table = {{
        {"none", asset::MaterialPartRole::None},
        {"face", asset::MaterialPartRole::Face},
        {"skin", asset::MaterialPartRole::Skin},
        {"hair", asset::MaterialPartRole::Hair},
        {"eye", asset::MaterialPartRole::Eye},
        {"brow", asset::MaterialPartRole::Brow},
        {"cloth", asset::MaterialPartRole::Cloth},
        {"metal", asset::MaterialPartRole::Metal},
    }};
    for (const auto& [Key, Role] : Table) {
        if (Lower == Key) {
            OutRole = Role;
            return true;
        }
    }
    return false;
}

}  // namespace

asset::MaterialPartRole InferMaterialPartRole(std::string_view MaterialName) {
    const std::string Lower = ToLowerAscii(MaterialName);
    const auto Has = [&Lower](std::string_view Token) {
        return Lower.find(Token) != std::string::npos;
    };

    // Eyebrow / eyelash / eyeline overlays are tested before the generic eye & face keywords.
    if (Has("brow") || Has("eyelash") || Has("eyeline") || Has("lash")) {
        return asset::MaterialPartRole::Brow;
    }
    if (Has("_eye") || Has("eye_") || Has("iris") || Has("pupil") || Has("sclera") || Lower == "eye") {
        return asset::MaterialPartRole::Eye;
    }
    if (Has("hair") || Has("bangs") || Has("ponytail")) {
        return asset::MaterialPartRole::Hair;
    }
    // VRoid: `F00_000_00_Face_00_SKIN` is the face skin, `F00_000_00_FaceMouth_00_FACE` the mouth interior.
    if (Has("facemouth") || Has("mouth") || Has("teeth") || Has("tongue")) {
        return asset::MaterialPartRole::Skin;
    }
    if (Has("face") || Has("head")) {
        return asset::MaterialPartRole::Face;
    }
    if (Has("skin") || Has("body")) {
        return asset::MaterialPartRole::Skin;
    }
    if (Has("metal") || Has("armor") || Has("buckle") || Has("zipper")) {
        return asset::MaterialPartRole::Metal;
    }
    if (Has("cloth") || Has("tops") || Has("bottoms") || Has("shoes") || Has("onepiece") || Has("accessory")) {
        return asset::MaterialPartRole::Cloth;
    }
    return asset::MaterialPartRole::None;
}

u32 EncodeOctahedralNormal(const core::Vec3& Normal) noexcept {
    const f32 LenSq = glm::dot(Normal, Normal);
    core::Vec3 N =
        (LenSq > 1e-12f && std::isfinite(LenSq)) ? (Normal / std::sqrt(LenSq)) : core::Vec3{0.0f, 1.0f, 0.0f};
    const f32 AbsSum = std::abs(N.x) + std::abs(N.y) + std::abs(N.z);
    N /= std::max(AbsSum, 1e-8f);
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
            u64 Hash = 1469598103934665603ULL;
            for (const i64 Part : {Key.X, Key.Y, Key.Z}) {
                Hash ^= static_cast<u64>(Part);
                Hash *= 1099511628211ULL;
            }
            return static_cast<usize>(Hash);
        }
    };
    constexpr f64 QuantScale = 1.0e5;
    const auto MakeKey = [](const std::array<f32, 3>& Pos) {
        return QuantizedKey{
            .X = static_cast<i64>(std::llround(static_cast<f64>(Pos[0]) * QuantScale)),
            .Y = static_cast<i64>(std::llround(static_cast<f64>(Pos[1]) * QuantScale)),
            .Z = static_cast<i64>(std::llround(static_cast<f64>(Pos[2]) * QuantScale)),
        };
    };

    std::unordered_map<QuantizedKey, u32, QuantizedKeyHash> WeldLookup;
    WeldLookup.reserve(VertexCount);
    std::vector<u32> WeldIndex(VertexCount, 0u);
    u32 WeldCount = 0u;
    for (usize VIdx = 0; VIdx < VertexCount; ++VIdx) {
        const auto [It, Inserted] = WeldLookup.try_emplace(MakeKey(MeshIn.Vertices[VIdx].Position), WeldCount);
        if (Inserted) {
            ++WeldCount;
        }
        WeldIndex[VIdx] = It->second;
    }

    std::vector<glm::dvec3> Accumulated(WeldCount, glm::dvec3{0.0});
    const auto PosOf = [&MeshIn](u32 Index) {
        const auto& Pos = MeshIn.Vertices[Index].Position;
        return glm::dvec3{Pos[0], Pos[1], Pos[2]};
    };
    for (usize Tri = 0; Tri + 2u < MeshIn.Indices.size(); Tri += 3u) {
        const std::array<u32, 3> Corner = {MeshIn.Indices[Tri], MeshIn.Indices[Tri + 1u], MeshIn.Indices[Tri + 2u]};
        if (Corner[0] >= VertexCount || Corner[1] >= VertexCount || Corner[2] >= VertexCount) {
            continue;
        }
        const std::array<glm::dvec3, 3> Pos = {PosOf(Corner[0]), PosOf(Corner[1]), PosOf(Corner[2])};
        const glm::dvec3 FaceCross = glm::cross(Pos[1] - Pos[0], Pos[2] - Pos[0]);
        const f64 FaceLen = glm::length(FaceCross);
        if (!(FaceLen > 1e-14)) {
            continue;
        }
        const glm::dvec3 FaceNormal = FaceCross / FaceLen;
        for (usize CornerIdx = 0; CornerIdx < 3u; ++CornerIdx) {
            const glm::dvec3 EdgeA = Pos[(CornerIdx + 1u) % 3u] - Pos[CornerIdx];
            const glm::dvec3 EdgeB = Pos[(CornerIdx + 2u) % 3u] - Pos[CornerIdx];
            const f64 LenA = glm::length(EdgeA);
            const f64 LenB = glm::length(EdgeB);
            if (!(LenA > 1e-12) || !(LenB > 1e-12)) {
                continue;
            }
            const f64 CosAngle = std::clamp(glm::dot(EdgeA, EdgeB) / (LenA * LenB), -1.0, 1.0);
            Accumulated[WeldIndex[Corner[CornerIdx]]] += FaceNormal * std::acos(CosAngle);
        }
    }

    if (MeshIn.ExtraVertices.size() != VertexCount) {
        MeshIn.ExtraVertices.assign(VertexCount, asset::ExtraMeshVertex{});
    }
    for (usize VIdx = 0; VIdx < VertexCount; ++VIdx) {
        const glm::dvec3& Sum = Accumulated[WeldIndex[VIdx]];
        const auto& Fallback = MeshIn.Vertices[VIdx].Normal;
        const core::Vec3 Smoothed = (glm::dot(Sum, Sum) > 1e-20) ? core::Vec3{glm::normalize(Sum)}
                                                                 : core::Vec3{Fallback[0], Fallback[1], Fallback[2]};
        MeshIn.ExtraVertices[VIdx].CustomFlags = EncodeOctahedralNormal(Smoothed);
    }
    MeshIn.VertexFlags |= asset::MeshVertexFlags::HasExtraStream | asset::MeshVertexFlags::HasOutlineNormal;
}

MeshCookResult CookMeshData(const RawMeshCookInput& Input, const core::Uuid& SourceHash, bool GenerateLods) {
    MeshCookResult Result{};
    if (Input.Vertices.empty() || Input.Indices.empty()) {
        Result.ErrorMessage = "Mesh has empty vertices or indices";
        return Result;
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
    std::vector<core::Uuid> SrcVertexMorphHashes;
    if (HasMorph) {
        SrcVertexMorphHashes.resize(Input.Vertices.size());
        std::vector<asset::MorphDeltaVertexBinary> GatherSlice(MorphTargetCount);
        for (usize VIdx = 0; VIdx < Input.Vertices.size(); ++VIdx) {
            for (u32 TIdx = 0; TIdx < MorphTargetCount; ++TIdx) {
                GatherSlice[TIdx] = Input.MorphDeltas[static_cast<usize>(TIdx) * Input.Vertices.size() + VIdx];
            }
            const std::span<const u8> RawBytes(
                reinterpret_cast<const u8*>(GatherSlice.data()),
                GatherSlice.size() * sizeof(asset::MorphDeltaVertexBinary)
            );
            SrcVertexMorphHashes[VIdx] = asset::ComputeContentHash128(RawBytes);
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
    std::vector<u32> MergedOrigVertexIndices;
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
        std::vector<core::Uuid> SubMorphHash;
        std::vector<u32> SubOrigIdx;
        SubVerts.reserve(Sub.IndexCount);
        if (HasExtra) {
            SubExtra.reserve(Sub.IndexCount);
        }
        if (HasSkin) {
            SubSkin.reserve(Sub.IndexCount);
        }
        if (HasMorph) {
            SubMorphHash.reserve(Sub.IndexCount);
            SubOrigIdx.reserve(Sub.IndexCount);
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
            if (HasMorph) {
                SubMorphHash.push_back(SrcVertexMorphHashes[SrcVtxIdx]);
                SubOrigIdx.push_back(SrcVtxIdx);
            }
        }

        std::vector<u32> Remap(SubVerts.size());
        usize UniqueVertCount = 0;
        if (HasExtra || HasSkin || HasMorph) {
            std::vector<meshopt_Stream> Streams;
            Streams.push_back(
                meshopt_Stream{
                    .data = SubVerts.data(),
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
            UniqueVertCount = meshopt_generateVertexRemapMulti(
                Remap.data(),
                nullptr,
                SubVerts.size(),
                SubVerts.size(),
                Streams.data(),
                Streams.size()
            );
        } else {
            UniqueVertCount = meshopt_generateVertexRemap(
                Remap.data(),
                nullptr,
                SubVerts.size(),
                SubVerts.data(),
                SubVerts.size(),
                sizeof(asset::PbrStaticVertex)
            );
        }

        std::vector<u32> Lod0Indices(SubVerts.size());
        meshopt_remapIndexBuffer(Lod0Indices.data(), nullptr, SubVerts.size(), Remap.data());

        std::vector<asset::PbrStaticVertex> UniqueVerts(UniqueVertCount);
        meshopt_remapVertexBuffer(
            UniqueVerts.data(),
            SubVerts.data(),
            SubVerts.size(),
            sizeof(asset::PbrStaticVertex),
            Remap.data()
        );

        std::vector<asset::ExtraMeshVertex> UniqueExtra;
        if (HasExtra) {
            UniqueExtra.resize(UniqueVertCount);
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
            UniqueSkin.resize(UniqueVertCount);
            meshopt_remapVertexBuffer(
                UniqueSkin.data(),
                SubSkin.data(),
                SubSkin.size(),
                sizeof(asset::SkinnedVertexBinary),
                Remap.data()
            );
        }
        std::vector<u32> UniqueOrigIdx;
        if (HasMorph) {
            UniqueOrigIdx.resize(UniqueVertCount);
            meshopt_remapVertexBuffer(
                UniqueOrigIdx.data(),
                SubOrigIdx.data(),
                SubOrigIdx.size(),
                sizeof(u32),
                Remap.data()
            );
        }

        // Optimize LOD0 for GPU vertex cache & overdraw, then reorder vertex fetch across streams.
        meshopt_optimizeVertexCache(Lod0Indices.data(), Lod0Indices.data(), Lod0Indices.size(), UniqueVertCount);
        meshopt_optimizeOverdraw(
            Lod0Indices.data(),
            Lod0Indices.data(),
            Lod0Indices.size(),
            UniqueVerts[0].Position.data(),
            UniqueVertCount,
            sizeof(asset::PbrStaticVertex),
            1.05f
        );

        std::vector<u32> FetchRemap(UniqueVertCount);
        const usize FinalVertCount = meshopt_optimizeVertexFetchRemap(
            FetchRemap.data(),
            Lod0Indices.data(),
            Lod0Indices.size(),
            UniqueVertCount
        );

        meshopt_remapIndexBuffer(Lod0Indices.data(), Lod0Indices.data(), Lod0Indices.size(), FetchRemap.data());

        std::vector<asset::PbrStaticVertex> OptVerts(FinalVertCount);
        meshopt_remapVertexBuffer(
            OptVerts.data(),
            UniqueVerts.data(),
            UniqueVertCount,
            sizeof(asset::PbrStaticVertex),
            FetchRemap.data()
        );

        std::vector<asset::ExtraMeshVertex> OptExtra;
        if (HasExtra) {
            OptExtra.resize(FinalVertCount);
            meshopt_remapVertexBuffer(
                OptExtra.data(),
                UniqueExtra.data(),
                UniqueVertCount,
                sizeof(asset::ExtraMeshVertex),
                FetchRemap.data()
            );
        }
        std::vector<asset::SkinnedVertexBinary> OptSkin;
        if (HasSkin) {
            OptSkin.resize(FinalVertCount);
            meshopt_remapVertexBuffer(
                OptSkin.data(),
                UniqueSkin.data(),
                UniqueVertCount,
                sizeof(asset::SkinnedVertexBinary),
                FetchRemap.data()
            );
        }
        std::vector<u32> OptOrigIdx;
        if (HasMorph) {
            OptOrigIdx.resize(FinalVertCount);
            meshopt_remapVertexBuffer(
                OptOrigIdx.data(),
                UniqueOrigIdx.data(),
                UniqueVertCount,
                sizeof(u32),
                FetchRemap.data()
            );
        }

        asset::SubmeshBinaryDesc SubDesc{};
        SubDesc.BaseVertex = static_cast<u32>(MergedVertices.size());
        SubDesc.VertexCount = static_cast<u32>(FinalVertCount);
        SubDesc.MaterialSlot = Sub.MaterialSlot;
        SubDesc.LodCount = 1;

        ComputeBoundsForIndices(OptVerts, Lod0Indices, SubDesc.BoundsMin, SubDesc.BoundsMax, SubDesc.BoundingSphere);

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
                    (static_cast<usize>(static_cast<f32>(Lod0Indices.size()) * LodRatios[LodStep]) / 3u) * 3u
                );
                std::vector<u32> Simplified(Lod0Indices.size());
                f32 LodError = 0.0f;
                const usize SimplifiedCount = meshopt_simplify(
                    Simplified.data(),
                    Lod0Indices.data(),
                    Lod0Indices.size(),
                    OptVerts[0].Position.data(),
                    FinalVertCount,
                    sizeof(asset::PbrStaticVertex),
                    TargetIndices,
                    MaxErrors[LodStep],
                    0u,
                    &LodError
                );

                if (SimplifiedCount < 3u || SimplifiedCount >= SubDesc.Lods[SubDesc.LodCount - 1].IndexCount) {
                    break;
                }
                Simplified.resize(SimplifiedCount);
                meshopt_optimizeVertexCache(Simplified.data(), Simplified.data(), SimplifiedCount, FinalVertCount);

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
        if (HasMorph) {
            MergedOrigVertexIndices.insert(MergedOrigVertexIndices.end(), OptOrigIdx.begin(), OptOrigIdx.end());
        }
        CookedSubmeshes.push_back(SubDesc);
    }

    if (CookedSubmeshes.empty() || MergedVertices.empty() || MergedIndices.empty()) {
        Result.ErrorMessage = "No valid submeshes produced during cooking";
        return Result;
    }

    // Gather remapped morph deltas into final target-major MRP0 layout.
    std::vector<asset::MorphTargetBinaryDesc> MorphTargetTable;
    std::string MorphNameBlob;
    std::vector<asset::MorphDeltaVertexBinary> MergedMorphDeltas;
    f32 MaxMorphRadiusPadding = 0.0f;
    if (HasMorph) {
        MorphTargetTable.resize(MorphTargetCount);
        for (u32 TIdx = 0; TIdx < MorphTargetCount; ++TIdx) {
            asset::MorphTargetBinaryDesc& Desc = MorphTargetTable[TIdx];
            Desc.NameOffset = static_cast<u32>(MorphNameBlob.size());
            Desc.NameLength = static_cast<u32>(Input.MorphTargetNames[TIdx].size());
            MorphNameBlob.append(Input.MorphTargetNames[TIdx]);
            if (TIdx < Input.DefaultMorphWeights.size() && std::isfinite(Input.DefaultMorphWeights[TIdx])) {
                Desc.DefaultWeight = Input.DefaultMorphWeights[TIdx];
            }
        }
        MergedMorphDeltas.resize(static_cast<usize>(MorphTargetCount) * MergedVertices.size());
        for (usize GlobalV = 0; GlobalV < MergedVertices.size(); ++GlobalV) {
            const u32 OrigV = MergedOrigVertexIndices[GlobalV];
            for (u32 TIdx = 0; TIdx < MorphTargetCount; ++TIdx) {
                const asset::MorphDeltaVertexBinary& Delta =
                    Input.MorphDeltas[static_cast<usize>(TIdx) * Input.Vertices.size() + OrigV];
                MergedMorphDeltas[static_cast<usize>(TIdx) * MergedVertices.size() + GlobalV] = Delta;
                const f32 Mag = std::sqrt(
                    Delta.DeltaPosition[0] * Delta.DeltaPosition[0] + Delta.DeltaPosition[1] * Delta.DeltaPosition[1] +
                    Delta.DeltaPosition[2] * Delta.DeltaPosition[2]
                );
                MaxMorphRadiusPadding = std::max(MaxMorphRadiusPadding, Mag);
            }
        }
    }

    // Compute whole-mesh bounds across all vertices.
    std::vector<u32> AllVertSeq(MergedVertices.size());
    for (usize Idx = 0; Idx < MergedVertices.size(); ++Idx) {
        AllVertSeq[Idx] = static_cast<u32>(Idx);
    }

    u32 FinalVertexFlags = asset::MeshVertexFlags::None;
    if (HasExtra) {
        FinalVertexFlags |= Input.VertexFlags &
            (asset::MeshVertexFlags::HasExtraStream | asset::MeshVertexFlags::HasColor0 |
             asset::MeshVertexFlags::HasTexCoord1 | asset::MeshVertexFlags::HasOutlineNormal);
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
        AllVertSeq,
        Result.Header.BoundsMin,
        Result.Header.BoundsMax,
        Result.Header.BoundingSphere
    );
    Result.Header.BoundingSphere[3] += MaxMorphRadiusPadding;
    for (asset::SubmeshBinaryDesc& Sub : CookedSubmeshes) {
        Sub.BoundingSphere[3] += MaxMorphRadiusPadding;
    }
    if (HasSkin) {
        // Conservative radius inflation around whole-mesh center so articulated limbs and
        // multi-submesh accessories never get falsely frustum/shadow culled.
        Result.Header.BoundingSphere[3] = Result.Header.BoundingSphere[3] * 1.45f + 0.45f;
        for (asset::SubmeshBinaryDesc& Sub : CookedSubmeshes) {
            Sub.BoundingSphere[0] = Result.Header.BoundingSphere[0];
            Sub.BoundingSphere[1] = Result.Header.BoundingSphere[1];
            Sub.BoundingSphere[2] = Result.Header.BoundingSphere[2];
            Sub.BoundingSphere[3] = std::max(Result.Header.BoundingSphere[3], Sub.BoundingSphere[3] * 1.45f + 0.45f);
        }
    }
    Result.Submeshes = CookedSubmeshes;

    std::string MatJsonStr;
    if (!Input.MaterialSlotPaths.empty()) {
        const nlohmann::json MatArray = Input.MaterialSlotPaths;
        MatJsonStr = MatArray.dump();
    }

    std::vector<asset::AssetChunkWriteInput> Chunks;
    Chunks.push_back(
        asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkMeshHeader,
            .Payload =
                std::span<const u8>(reinterpret_cast<const u8*>(&Result.Header), sizeof(asset::MeshHeaderBinaryDesc)),
        }
    );
    Chunks.push_back(
        asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkSubmeshTable,
            .Payload = std::span<const u8>(
                reinterpret_cast<const u8*>(CookedSubmeshes.data()),
                CookedSubmeshes.size() * sizeof(asset::SubmeshBinaryDesc)
            ),
        }
    );
    Chunks.push_back(
        asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkVertexBase,
            .Payload = std::span<const u8>(
                reinterpret_cast<const u8*>(MergedVertices.data()),
                MergedVertices.size() * sizeof(asset::PbrStaticVertex)
            ),
        }
    );
    if (HasExtra) {
        Chunks.push_back(
            asset::AssetChunkWriteInput{
                .ChunkId = asset::ChunkVertexExtra,
                .Payload = std::span<const u8>(
                    reinterpret_cast<const u8*>(MergedExtra.data()),
                    MergedExtra.size() * sizeof(asset::ExtraMeshVertex)
                ),
            }
        );
    }
    if (HasSkin) {
        Chunks.push_back(
            asset::AssetChunkWriteInput{
                .ChunkId = asset::ChunkVertexSkin,
                .Payload = std::span<const u8>(
                    reinterpret_cast<const u8*>(MergedSkin.data()),
                    MergedSkin.size() * sizeof(asset::SkinnedVertexBinary)
                ),
            }
        );
    }
    if (HasMorph) {
        Chunks.push_back(
            asset::AssetChunkWriteInput{
                .ChunkId = asset::ChunkMorphTargetTable,
                .Payload = std::span<const u8>(
                    reinterpret_cast<const u8*>(MorphTargetTable.data()),
                    MorphTargetTable.size() * sizeof(asset::MorphTargetBinaryDesc)
                ),
            }
        );
        if (!MorphNameBlob.empty()) {
            Chunks.push_back(
                asset::AssetChunkWriteInput{
                    .ChunkId = asset::ChunkMorphTargetNames,
                    .Payload =
                        std::span<const u8>(reinterpret_cast<const u8*>(MorphNameBlob.data()), MorphNameBlob.size()),
                }
            );
        }
        Chunks.push_back(
            asset::AssetChunkWriteInput{
                .ChunkId = asset::ChunkVertexMorph,
                .Payload = std::span<const u8>(
                    reinterpret_cast<const u8*>(MergedMorphDeltas.data()),
                    MergedMorphDeltas.size() * sizeof(asset::MorphDeltaVertexBinary)
                ),
            }
        );
    }
    Chunks.push_back(
        asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkIndexU32,
            .Payload = std::span<const u8>(
                reinterpret_cast<const u8*>(MergedIndices.data()),
                MergedIndices.size() * sizeof(u32)
            ),
        }
    );
    if (!MatJsonStr.empty()) {
        Chunks.push_back(
            asset::AssetChunkWriteInput{
                .ChunkId = asset::ChunkMaterialRefTable,
                .Payload = std::span<const u8>(reinterpret_cast<const u8*>(MatJsonStr.data()), MatJsonStr.size()),
            }
        );
    }

    if (!asset::SerializeAssetContainer(
            asset::AssetKind::Mesh,
            SourceHash,
            Chunks,
            Result.ContainerBytes,
            &Result.ContentHash
        )) {
        Result.ErrorMessage = "SerializeAssetContainer failed for mesh";
        return Result;
    }

    Result.Success = true;
    return Result;
}

MaterialCookResult CookMaterialData(const asset::MaterialAssetData& Material, const core::Uuid& SourceHash) {
    MaterialCookResult Result{};

    nlohmann::json MetaJson{
        {"albedo_path", Material.AlbedoTexturePath},
        {"normal_path", Material.NormalTexturePath},
        {"orm_path", Material.OrmTexturePath},
        {"emissive_path", Material.EmissiveTexturePath},
        {"custom_path", Material.CustomTexturePath},
        {"ramp_path", Material.RampTexturePath},
        {"face_sdf_path", Material.FaceSdfTexturePath},
        {"matcap_path", Material.MatCapTexturePath},
    };
    const std::string MetaText = MetaJson.dump();

    const std::array<asset::AssetChunkWriteInput, 2> Chunks = {{
        {
            .ChunkId = asset::ChunkMaterialHeader,
            .Payload =
                std::span<const u8>(reinterpret_cast<const u8*>(&Material.Desc), sizeof(asset::MaterialBinaryDesc)),
        },
        {
            .ChunkId = asset::ChunkJsonMetadata,
            .Payload = std::span<const u8>(reinterpret_cast<const u8*>(MetaText.data()), MetaText.size()),
        },
    }};

    if (!asset::SerializeAssetContainer(
            asset::AssetKind::Material,
            SourceHash,
            Chunks,
            Result.ContainerBytes,
            &Result.ContentHash
        )) {
        Result.ErrorMessage = "SerializeAssetContainer failed for material";
        return Result;
    }

    Result.Success = true;
    return Result;
}

SkeletonCookResult CookSkeletonData(const asset::SkeletonAssetData& Skeleton, const core::Uuid& SourceHash) {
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
        Dst.BindRotationXyzw = {Src.BindRotation.x, Src.BindRotation.y, Src.BindRotation.z, Src.BindRotation.w};
        Dst.BindScale = {Src.BindScale.x, Src.BindScale.y, Src.BindScale.z};
        for (usize Col = 0; Col < 4u; ++Col) {
            for (usize Row = 0; Row < 4u; ++Row) {
                Dst.InverseBindColMajor[Col * 4u + Row] =
                    Src.InverseBindMatrix[static_cast<int>(Col)][static_cast<int>(Row)];
            }
        }
    }

    std::vector<asset::AssetChunkWriteInput> Chunks;
    Chunks.push_back(
        asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkSkeletonHeader,
            .Payload = std::span<const u8>(reinterpret_cast<const u8*>(&Hdr), sizeof(Hdr)),
        }
    );
    Chunks.push_back(
        asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkSkeletonJoints,
            .Payload = std::span<const u8>(
                reinterpret_cast<const u8*>(JointBins.data()),
                JointBins.size() * sizeof(asset::SkeletonJointBinaryDesc)
            ),
        }
    );
    if (!NameBlob.empty()) {
        Chunks.push_back(
            asset::AssetChunkWriteInput{
                .ChunkId = asset::ChunkSkeletonNames,
                .Payload = std::span<const u8>(reinterpret_cast<const u8*>(NameBlob.data()), NameBlob.size()),
            }
        );
    }
    const std::string RigText = Skeleton.MmdRig.IsEmpty() ? std::string{} : asset::SerializeMmdRigJson(Skeleton.MmdRig);
    if (!RigText.empty()) {
        Chunks.push_back(
            asset::AssetChunkWriteInput{
                .ChunkId = asset::ChunkSkeletonMmdRig,
                .Payload = std::span<const u8>(reinterpret_cast<const u8*>(RigText.data()), RigText.size()),
            }
        );
    }

    if (!asset::SerializeAssetContainer(
            asset::AssetKind::Skeleton,
            SourceHash,
            Chunks,
            Result.ContainerBytes,
            &Result.ContentHash
        )) {
        Result.ErrorMessage = "SerializeAssetContainer failed for skeleton";
        return Result;
    }
    Result.Success = true;
    return Result;
}

AnimationCookResult CookAnimationData(const asset::AnimationAssetData& Animation, const core::Uuid& SourceHash) {
    AnimationCookResult Result{};
    if (Animation.Channels.empty() || Animation.KeyframeTimes.empty() || Animation.KeyframeValues.empty()) {
        Result.ErrorMessage = "Animation clip has empty channels or keyframes";
        return Result;
    }

    asset::AnimationHeaderBinaryDesc Hdr{};
    Hdr.DurationSeconds = std::max(0.0f, Animation.DurationSeconds);
    Hdr.ChannelCount = static_cast<u32>(Animation.Channels.size());
    Hdr.TotalTimeFloatCount = static_cast<u32>(Animation.KeyframeTimes.size());
    Hdr.TotalValueFloatCount = static_cast<u32>(Animation.KeyframeValues.size());

    nlohmann::json MetaJson{{"clip_name", Animation.ClipName}};
    if (!Animation.SourceAvatarPath.empty()) {
        MetaJson["source_avatar"] = Animation.SourceAvatarPath;
    }
    if (Animation.SourceHipsHeightM > 0.0f) {
        MetaJson["source_hips_height_m"] = Animation.SourceHipsHeightM;
    }
    const std::string MetaText = MetaJson.dump();

    std::string NamesText;
    if (!Animation.ChannelTargetNames.empty()) {
        const nlohmann::json NamesArr = Animation.ChannelTargetNames;
        NamesText = NamesArr.dump();
    }

    std::vector<asset::AssetChunkWriteInput> Chunks;
    Chunks.push_back(
        asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkAnimationHeader,
            .Payload = std::span<const u8>(reinterpret_cast<const u8*>(&Hdr), sizeof(Hdr)),
        }
    );
    Chunks.push_back(
        asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkAnimationChannels,
            .Payload = std::span<const u8>(
                reinterpret_cast<const u8*>(Animation.Channels.data()),
                Animation.Channels.size() * sizeof(asset::AnimationChannelBinaryDesc)
            ),
        }
    );
    Chunks.push_back(
        asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkAnimationTimes,
            .Payload = std::span<const u8>(
                reinterpret_cast<const u8*>(Animation.KeyframeTimes.data()),
                Animation.KeyframeTimes.size() * sizeof(f32)
            ),
        }
    );
    Chunks.push_back(
        asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkAnimationValues,
            .Payload = std::span<const u8>(
                reinterpret_cast<const u8*>(Animation.KeyframeValues.data()),
                Animation.KeyframeValues.size() * sizeof(f32)
            ),
        }
    );
    if (!Animation.CutTimes.empty()) {
        Chunks.push_back(
            asset::AssetChunkWriteInput{
                .ChunkId = asset::ChunkAnimationCuts,
                .Payload = std::span<const u8>(
                    reinterpret_cast<const u8*>(Animation.CutTimes.data()),
                    Animation.CutTimes.size() * sizeof(f32)
                ),
            }
        );
    }
    if (!NamesText.empty()) {
        Chunks.push_back(
            asset::AssetChunkWriteInput{
                .ChunkId = asset::ChunkAnimationJointNames,
                .Payload = std::span<const u8>(reinterpret_cast<const u8*>(NamesText.data()), NamesText.size()),
            }
        );
    }
    Chunks.push_back(
        asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkJsonMetadata,
            .Payload = std::span<const u8>(reinterpret_cast<const u8*>(MetaText.data()), MetaText.size()),
        }
    );

    if (!asset::SerializeAssetContainer(
            asset::AssetKind::Animation,
            SourceHash,
            Chunks,
            Result.ContainerBytes,
            &Result.ContentHash
        )) {
        Result.ErrorMessage = "SerializeAssetContainer failed for animation";
        return Result;
    }
    Result.Success = true;
    return Result;
}

GltfCookSummary CookGltfFile(
    std::string_view InputGltfPhysicalPath,
    std::string_view OutputCookedPhysicalDir,
    const GltfCookOptions& Options
) {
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
        fastgltf::Extensions::KHR_mesh_quantization | fastgltf::Extensions::KHR_materials_emissive_strength |
        fastgltf::Extensions::KHR_texture_transform;

    constexpr auto LoadOptions = fastgltf::Options::LoadExternalBuffers | fastgltf::Options::LoadExternalImages |
        fastgltf::Options::GenerateMeshIndices | fastgltf::Options::DecomposeNodeMatrices;

    const std::filesystem::path BaseDir = (GltfPath.has_parent_path() && !GltfPath.parent_path().empty())
        ? GltfPath.parent_path()
        : std::filesystem::path(".");

    fastgltf::Parser Parser(EnabledExtensions);
    auto AssetExpected = Parser.loadGltf(DataBuffer.get(), BaseDir, LoadOptions);
    if (AssetExpected.error() != fastgltf::Error::None) {
        Summary.ErrorMessage =
            "fastgltf Parser::loadGltf failed: " + std::string(fastgltf::getErrorMessage(AssetExpected.error()));
        return Summary;
    }

    const fastgltf::Asset& Gltf = AssetExpected.get();
    nlohmann::json RawGltfJson = nlohmann::json::object();
    (void)ExtractRawGltfJsonFromFile(GltfPath, RawGltfJson);
    const VrmExtractedMetadata VrmMeta = ExtractVrmAndMorphMetadata(RawGltfJson);

    const std::string Stem = PathToUtf8(GltfPath.stem());
    std::string Prefix = Options.LogicalPrefix.empty() ? ("models/" + Stem) : Options.LogicalPrefix;
    std::ranges::replace(Prefix, '\\', '/');
    while (!Prefix.empty() && Prefix.back() == '/') {
        Prefix.pop_back();
    }

    // Pre-analyze glTF node hierarchy, global bind matrices, and unified character skeleton so
    // multi-skin models (e.g. VRoid / VRM 1.0 / Mixamo) remap into a single unified skeleton and
    // -Z facing models (VRM 0.x / -Z Mixamo) normalize cleanly to +Z forward.
    const auto ExtractNodeLocalMatrix = [](const fastgltf::Node& Node) -> core::Mat4 {
        if (const auto* Trs = std::get_if<fastgltf::TRS>(&Node.transform)) {
            const core::Vec3 T{Trs->translation[0], Trs->translation[1], Trs->translation[2]};
            const core::Quat RawQ{Trs->rotation[3], Trs->rotation[0], Trs->rotation[1], Trs->rotation[2]};
            const f32 QLenSq = glm::dot(RawQ, RawQ);
            const core::Quat R = (QLenSq > 1e-8f) ? glm::normalize(RawQ) : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
            const core::Vec3 S{Trs->scale[0], Trs->scale[1], Trs->scale[2]};
            return glm::translate(core::Mat4{1.0f}, T) * glm::mat4_cast(R) * glm::scale(core::Mat4{1.0f}, S);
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

    const auto DecomposeTrs = [](const core::Mat4& Mat, core::Vec3& OutT, core::Quat& OutR, core::Vec3& OutS) {
        OutT = core::Vec3{Mat[3]};
        core::Vec3 Col0{Mat[0]};
        const core::Vec3 Col1{Mat[1]};
        const core::Vec3 Col2{Mat[2]};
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

    std::vector<i32> NodeParentIndices(Gltf.nodes.size(), -1);
    std::vector<std::string> NodeNames(Gltf.nodes.size());
    std::vector<core::Mat4> NodeLocalBindMats(Gltf.nodes.size(), core::Mat4{1.0f});
    std::vector<i32> NodeToMeshIndex(Gltf.nodes.size(), -1);
    std::vector<i32> MeshToSkinIndex(Gltf.meshes.size(), -1);

    for (usize NodeIdx = 0; NodeIdx < Gltf.nodes.size(); ++NodeIdx) {
        const fastgltf::Node& Node = Gltf.nodes[NodeIdx];
        NodeNames[NodeIdx] = Node.name.empty() ? std::format("node_{}", NodeIdx) : Node.name;
        NodeLocalBindMats[NodeIdx] = ExtractNodeLocalMatrix(Node);
        if (Node.meshIndex.has_value() && *Node.meshIndex < Gltf.meshes.size()) {
            NodeToMeshIndex[NodeIdx] = static_cast<i32>(*Node.meshIndex);
            if (Node.skinIndex.has_value() && *Node.skinIndex < Gltf.skins.size()) {
                MeshToSkinIndex[*Node.meshIndex] = static_cast<i32>(*Node.skinIndex);
            }
        }
        for (usize ChildIdx : Node.children) {
            if (ChildIdx < NodeParentIndices.size()) {
                NodeParentIndices[ChildIdx] = static_cast<i32>(NodeIdx);
            }
        }
    }

    std::vector<core::Mat4> NodeGlobalBindMats(Gltf.nodes.size(), core::Mat4{1.0f});
    {
        std::vector<u8> EvalState(Gltf.nodes.size(), 0u);
        auto EvalGlobal = [&](auto&& Self, usize Idx) -> void {
            if (EvalState[Idx] == 2u) {
                return;
            }
            if (EvalState[Idx] == 1u) {
                EvalState[Idx] = 2u;
                return;
            }
            EvalState[Idx] = 1u;
            const i32 PIdx = NodeParentIndices[Idx];
            if (PIdx >= 0 && std::cmp_less(PIdx, Gltf.nodes.size())) {
                Self(Self, static_cast<usize>(PIdx));
                NodeGlobalBindMats[Idx] = NodeGlobalBindMats[static_cast<usize>(PIdx)] * NodeLocalBindMats[Idx];
            } else {
                NodeGlobalBindMats[Idx] = NodeLocalBindMats[Idx];
            }
            EvalState[Idx] = 2u;
        };
        for (usize Idx = 0; Idx < Gltf.nodes.size(); ++Idx) {
            EvalGlobal(EvalGlobal, Idx);
        }
    }

    const bool NormalizeFromNegZ =
        !Gltf.skins.empty() && ShouldNormalizeHumanoidFromNegativeZ(VrmMeta, NodeNames, NodeGlobalBindMats);
    const core::Mat4 CoordFix = NormalizeFromNegZ
        ? core::Mat4{-1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 0.0f, -1.0f, 0.0f, 0.0f, 0.0f, 0.0f, 1.0f}
        : core::Mat4{1.0f};

    std::vector<usize> UnifiedJointNodes;
    std::unordered_map<usize, u32> UnifiedNodeToJointIndex;
    std::unordered_map<usize, core::Mat4> NodeRawInverseBind;
    std::vector<std::vector<u16>> SkinJointRemap(Gltf.skins.size());

    if (!Gltf.skins.empty()) {
        std::vector<u8> IsJointNode(Gltf.nodes.size(), 0u);
        for (const fastgltf::Skin& SrcSkin : Gltf.skins) {
            std::vector<core::Mat4> SkinIbms(SrcSkin.joints.size(), core::Mat4{1.0f});
            bool HasExplicitIbm = false;
            if (SrcSkin.inverseBindMatrices.has_value() && *SrcSkin.inverseBindMatrices < Gltf.accessors.size()) {
                const fastgltf::Accessor& IbmAcc = Gltf.accessors[*SrcSkin.inverseBindMatrices];
                if (IbmAcc.count == SrcSkin.joints.size() && IbmAcc.type == fastgltf::AccessorType::Mat4) {
                    HasExplicitIbm = true;
                    fastgltf::iterateAccessorWithIndex<glm::mat4>(Gltf, IbmAcc, [&](glm::mat4 Val, std::size_t JIdx) {
                        SkinIbms[JIdx] = Val;
                    });
                }
            }
            for (usize JIdx = 0; JIdx < SrcSkin.joints.size(); ++JIdx) {
                const usize NodeIdx = SrcSkin.joints[JIdx];
                if (NodeIdx >= Gltf.nodes.size()) {
                    continue;
                }
                IsJointNode[NodeIdx] = 1u;
                if (!NodeRawInverseBind.contains(NodeIdx)) {
                    NodeRawInverseBind[NodeIdx] =
                        HasExplicitIbm ? SkinIbms[JIdx] : glm::inverse(NodeGlobalBindMats[NodeIdx]);
                }
            }
        }
        for (const i32 ExplicitNode : VrmMeta.ExplicitBoneNodeIndices) {
            if (ExplicitNode >= 0 && std::cmp_less(ExplicitNode, Gltf.nodes.size())) {
                const auto NodeU = static_cast<usize>(ExplicitNode);
                IsJointNode[NodeU] = 1u;
                if (!NodeRawInverseBind.contains(NodeU)) {
                    NodeRawInverseBind[NodeU] = glm::inverse(NodeGlobalBindMats[NodeU]);
                }
            }
        }
        // Include any intermediate node situated between two joint nodes so hierarchy stays intact.
        for (usize NodeIdx = 0; NodeIdx < Gltf.nodes.size(); ++NodeIdx) {
            if (IsJointNode[NodeIdx] == 0u) {
                continue;
            }
            std::vector<usize> Chain;
            i32 Cursor = NodeParentIndices[NodeIdx];
            usize Hops = 0;
            while (Cursor >= 0 && Hops < Gltf.nodes.size()) {
                const auto CursorU = static_cast<usize>(Cursor);
                if (IsJointNode[CursorU] != 0u) {
                    for (const usize MidNode : Chain) {
                        IsJointNode[MidNode] = 1u;
                        if (!NodeRawInverseBind.contains(MidNode)) {
                            NodeRawInverseBind[MidNode] = glm::inverse(NodeGlobalBindMats[MidNode]);
                        }
                    }
                    break;
                }
                Chain.push_back(CursorU);
                Cursor = NodeParentIndices[CursorU];
                ++Hops;
            }
        }

        // Preserve single-skin joint ordering when all joints come from skins[0]; otherwise emit
        // topological parent-before-child ordering across all merged skins.
        bool CanPreserveSkin0Order = (Gltf.skins.size() == 1u);
        if (CanPreserveSkin0Order) {
            usize TotalMarked = 0;
            for (const u8 Flag : IsJointNode) {
                TotalMarked += (Flag != 0u) ? 1u : 0u;
            }
            CanPreserveSkin0Order = (TotalMarked == Gltf.skins[0].joints.size());
        }

        if (CanPreserveSkin0Order) {
            for (const usize NodeIdx : Gltf.skins[0].joints) {
                if (NodeIdx < Gltf.nodes.size() && !UnifiedNodeToJointIndex.contains(NodeIdx) &&
                    UnifiedJointNodes.size() < 1024u) {
                    UnifiedNodeToJointIndex[NodeIdx] = static_cast<u32>(UnifiedJointNodes.size());
                    UnifiedJointNodes.push_back(NodeIdx);
                }
            }
        } else {
            std::vector<u8> Emitted(Gltf.nodes.size(), 0u);
            auto EmitWithJointAncestors = [&](auto&& Self, usize NodeIdx) -> void {
                if (NodeIdx >= Gltf.nodes.size() || Emitted[NodeIdx] != 0u || UnifiedJointNodes.size() >= 1024u) {
                    return;
                }
                Emitted[NodeIdx] = 1u;
                const i32 PIdx = NodeParentIndices[NodeIdx];
                if (PIdx >= 0 && std::cmp_less(PIdx, Gltf.nodes.size())) {
                    Self(Self, static_cast<usize>(PIdx));
                }
                if (IsJointNode[NodeIdx] != 0u && UnifiedJointNodes.size() < 1024u) {
                    UnifiedNodeToJointIndex[NodeIdx] = static_cast<u32>(UnifiedJointNodes.size());
                    UnifiedJointNodes.push_back(NodeIdx);
                }
            };
            for (usize NodeIdx = 0; NodeIdx < Gltf.nodes.size(); ++NodeIdx) {
                if (IsJointNode[NodeIdx] != 0u) {
                    EmitWithJointAncestors(EmitWithJointAncestors, NodeIdx);
                }
            }
        }

        for (usize SkinIdx = 0; SkinIdx < Gltf.skins.size(); ++SkinIdx) {
            const fastgltf::Skin& SrcSkin = Gltf.skins[SkinIdx];
            SkinJointRemap[SkinIdx].resize(SrcSkin.joints.size(), 0u);
            for (usize JIdx = 0; JIdx < SrcSkin.joints.size(); ++JIdx) {
                if (const auto Found = UnifiedNodeToJointIndex.find(SrcSkin.joints[JIdx]);
                    Found != UnifiedNodeToJointIndex.end()) {
                    SkinJointRemap[SkinIdx][JIdx] = static_cast<u16>(Found->second);
                }
            }
        }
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

    auto SaveCookedContainer = [&](const std::string& LogicalKey,
                                   asset::AssetKind Kind,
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
                Summary.ErrorMessage = "Failed writing cooked file: " + PhysicalOut.generic_string();
                return false;
            }
        }

        Summary.Artifacts.push_back(
            CookedArtifactRecord{
                .LogicalKey = LogicalKey,
                .CookedRelativePath = CookedRel,
                .ContentHash = ContentHash,
                .Kind = Kind,
                .SkippedUpToDate = Skipped,
            }
        );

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
        if (GltfTextureIndex >= Gltf.textures.size() || !Gltf.textures[GltfTextureIndex].imageIndex.has_value()) {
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
    auto CookSingleTextureSlot = [&](usize GltfTextureIndex,
                                     TextureSemantic Semantic,
                                     std::string_view RoleSuffix,
                                     std::string& OutLogicalPath,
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

        const std::string LogicalTex = std::format("{}/tex_{}_{}", Prefix, GltfTextureIndex, RoleSuffix);
        const core::Uuid SrcHash = core::Uuid::FromName(LogicalTex);
        const TextureCookResult TexRes = CookDecodedTexture(*Decoded, Semantic, SrcHash, Options.GenerateMipmaps);
        if (!TexRes.Success) {
            return false;
        }
        if (!SaveCookedContainer(LogicalTex, asset::AssetKind::Texture, TexRes.ContentHash, TexRes.ContainerBytes)) {
            return false;
        }
        ++Summary.TexturesCooked;
        CookedTexCache[Key] = {LogicalTex, TexRes.ContentHash};
        OutLogicalPath = LogicalTex;
        OutHash = TexRes.ContentHash;
        return true;
    };

    // Optional `<model>.cook.json` sidecar: per-material Toon role / texture overrides (FaceSdf,
    // Ramp, MatCap) and outline options that plain glTF / VRM cannot express.
    nlohmann::json CookSidecar = nlohmann::json::object();
    {
        std::filesystem::path SidecarPath = GltfPath;
        SidecarPath.replace_extension(".cook.json");
        if (std::filesystem::exists(SidecarPath, Ec)) {
            std::ifstream SidecarFile(SidecarPath, std::ios::binary);
            const nlohmann::json Parsed = nlohmann::json::parse(SidecarFile, nullptr, false);
            if (Parsed.is_object()) {
                CookSidecar = Parsed;
            } else {
                Summary.ErrorMessage = "Invalid cook sidecar JSON: " + SidecarPath.generic_string();
                return Summary;
            }
        }
    }
    const bool SidecarForcesOutlineNormals = CookSidecar.value("outline_normals", false);

    std::map<std::pair<std::string, u8>, std::pair<std::string, core::Uuid>> CookedSidecarTexCache;
    auto CookSidecarTexture = [&](const std::string& RelativeFile,
                                  TextureSemantic Semantic,
                                  std::string& OutLogicalPath,
                                  std::array<u64, 2>& OutHash) -> bool {
        const auto Key = std::make_pair(RelativeFile, static_cast<u8>(Semantic));
        if (const auto Found = CookedSidecarTexCache.find(Key); Found != CookedSidecarTexCache.end()) {
            OutLogicalPath = Found->second.first;
            OutHash = {Found->second.second.High, Found->second.second.Low};
            return true;
        }
        DecodedImageRgba Decoded{};
        std::string DecodeError;
        const std::filesystem::path PhysicalFile = BaseDir / std::filesystem::path(RelativeFile);
        if (!DecodeImageFile(PhysicalFile.generic_string(), Decoded, DecodeError)) {
            PLANA_LOG_WARN("Cooker", "Sidecar texture '{}' failed to decode: {}", RelativeFile, DecodeError);
            return false;
        }
        std::string Sanitized = std::filesystem::path(RelativeFile).stem().generic_string();
        for (char& Ch : Sanitized) {
            if (std::isalnum(static_cast<unsigned char>(Ch)) == 0) {
                Ch = '_';
            }
        }
        const std::string LogicalTex = std::format("{}/tex_side_{}_{}", Prefix, Sanitized, static_cast<u32>(Semantic));
        // LUT-style textures (ramps, SDF thresholds, MatCaps) are sampled at mip 0 only.
        const TextureCookResult TexRes = CookDecodedTexture(Decoded, Semantic, core::Uuid::FromName(LogicalTex), false);
        if (!TexRes.Success ||
            !SaveCookedContainer(LogicalTex, asset::AssetKind::Texture, TexRes.ContentHash, TexRes.ContainerBytes)) {
            return false;
        }
        ++Summary.TexturesCooked;
        CookedSidecarTexCache[Key] = {LogicalTex, TexRes.ContentHash};
        OutLogicalPath = LogicalTex;
        OutHash = {TexRes.ContentHash.High, TexRes.ContentHash.Low};
        return true;
    };

    auto ApplySidecarMaterialOverrides = [&](std::string_view MaterialName, asset::MaterialAssetData& MatData) {
        if (!CookSidecar.contains("materials") || !CookSidecar["materials"].is_array()) {
            return;
        }
        const std::string LowerName = ToLowerAscii(MaterialName);
        for (const auto& Rule : CookSidecar["materials"]) {
            if (!Rule.is_object()) {
                continue;
            }
            const std::string Match = ToLowerAscii(Rule.value("match", std::string{"*"}));
            if (Match != "*" && LowerName.find(Match) == std::string::npos) {
                continue;
            }
            if (Rule.contains("shading_model") && Rule["shading_model"].is_string()) {
                const std::string Model = ToLowerAscii(Rule["shading_model"].get<std::string>());
                if (Model == "toon") {
                    MatData.Desc.ShadingModel = asset::ShadingModelId::Toon;
                } else if (Model == "unlit") {
                    MatData.Desc.ShadingModel = asset::ShadingModelId::Unlit;
                } else if (Model == "litpbr" || Model == "pbr") {
                    MatData.Desc.ShadingModel = asset::ShadingModelId::LitPbr;
                }
            }
            if (Rule.contains("role") && Rule["role"].is_string()) {
                asset::MaterialPartRole Role = asset::MaterialPartRole::None;
                if (ParsePartRoleName(Rule["role"].get<std::string>(), Role)) {
                    MatData.Desc.PartRole = Role;
                }
            }
            const auto SetFlag = [&MatData](u32 Flag, bool Enabled) {
                MatData.Desc.ToonFlags = Enabled ? (MatData.Desc.ToonFlags | Flag) : (MatData.Desc.ToonFlags & ~Flag);
            };
            if (Rule.contains("outline") && Rule["outline"].is_boolean()) {
                SetFlag(asset::MaterialToonFlags::DisableOutline, !Rule["outline"].get<bool>());
            }
            if (Rule.contains("see_through") && Rule["see_through"].is_boolean()) {
                SetFlag(asset::MaterialToonFlags::DisableSeeThrough, !Rule["see_through"].get<bool>());
            }
            if (Rule.contains("eye_parallax") && Rule["eye_parallax"].is_boolean()) {
                SetFlag(asset::MaterialToonFlags::EyeParallax, Rule["eye_parallax"].get<bool>());
            }
            const auto ReadFloats = [&Rule](const char* Key, std::span<f32> Out) {
                if (!Rule.contains(Key) || !Rule[Key].is_array()) {
                    return false;
                }
                const auto& Arr = Rule[Key];
                bool Any = false;
                for (usize Idx = 0; Idx < Out.size() && Idx < Arr.size(); ++Idx) {
                    if (Arr[Idx].is_number()) {
                        const f32 Value = Arr[Idx].get<f32>();
                        if (std::isfinite(Value)) {
                            Out[Idx] = Value;
                            Any = true;
                        }
                    }
                }
                return Any;
            };
            (void)ReadFloats("toon_params", MatData.Desc.ToonParams);
            (void)ReadFloats("outline_color", MatData.Desc.OutlineColor);
            if (ReadFloats("shade_color", std::span<f32>(MatData.Desc.ShadeColorFactor.data(), 3u))) {
                MatData.Desc.ToonFlags |= asset::MaterialToonFlags::HasShadeColor;
            }
            if (Rule.contains("face_sdf") && Rule["face_sdf"].is_string()) {
                (void)CookSidecarTexture(
                    Rule["face_sdf"].get<std::string>(),
                    TextureSemantic::LinearData,
                    MatData.FaceSdfTexturePath,
                    MatData.Desc.FaceSdfTextureHash
                );
            }
            if (Rule.contains("ramp") && Rule["ramp"].is_string()) {
                (void)CookSidecarTexture(
                    Rule["ramp"].get<std::string>(),
                    TextureSemantic::BaseColorSrgb,
                    MatData.RampTexturePath,
                    MatData.Desc.RampTextureHash
                );
            }
            if (Rule.contains("matcap") && Rule["matcap"].is_string()) {
                (void)CookSidecarTexture(
                    Rule["matcap"].get<std::string>(),
                    TextureSemantic::BaseColorSrgb,
                    MatData.MatCapTexturePath,
                    MatData.Desc.MatCapTextureHash
                );
            }
        }
    };

    // 1. Cook all glTF Materials (+ default material fallback if empty).
    std::vector<std::string> CookedMaterialPaths;
    std::vector<bool> CookedMaterialIsToon;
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
        MatData.Desc.ShadingModel = SrcMat.unlit ? asset::ShadingModelId::Unlit : asset::ShadingModelId::LitPbr;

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

        if (MatIdx < VrmMeta.MaterialHints.size()) {
            const VrmMaterialHint& Hint = VrmMeta.MaterialHints[MatIdx];
            if (Hint.IsMToon) {
                // VRMC_materials_mtoon takes precedence over fallback KHR_materials_unlit!
                MatData.Desc.ShadingModel = asset::ShadingModelId::Toon;
                MatData.Desc.CustomParams = Hint.CustomParams;
                if (Hint.HasShadeColor) {
                    MatData.Desc.ShadeColorFactor = {Hint.ShadeColor[0], Hint.ShadeColor[1], Hint.ShadeColor[2], 1.0f};
                    MatData.Desc.ToonFlags |= asset::MaterialToonFlags::HasShadeColor;
                }
                if (Hint.ShadeMultiplyTextureIndex >= 0 &&
                    std::cmp_less(Hint.ShadeMultiplyTextureIndex, Gltf.textures.size())) {
                    core::Uuid ShadeTexHash{};
                    if (CookSingleTextureSlot(
                            static_cast<usize>(Hint.ShadeMultiplyTextureIndex),
                            TextureSemantic::BaseColorSrgb,
                            "shade",
                            MatData.CustomTexturePath,
                            ShadeTexHash
                        )) {
                        MatData.Desc.CustomTextureHash = {ShadeTexHash.High, ShadeTexHash.Low};
                    }
                }
            }
            if (Hint.OverrideAlphaMode) {
                MatData.Desc.AlphaMode = Hint.AlphaMode;
                MatData.Desc.AlphaCutoff = Hint.AlphaCutoff;
            }
            if (Hint.OverrideDoubleSided) {
                MatData.Desc.DoubleSided = Hint.DoubleSided ? 1u : 0u;
            }
        }

        if (SrcMat.pbrData.baseColorTexture.has_value()) {
            core::Uuid TexHash{};
            if (CookSingleTextureSlot(
                    SrcMat.pbrData.baseColorTexture->textureIndex,
                    TextureSemantic::BaseColorSrgb,
                    "albedo",
                    MatData.AlbedoTexturePath,
                    TexHash
                )) {
                MatData.Desc.AlbedoTextureHash = {TexHash.High, TexHash.Low};
            }
        }

        if (SrcMat.normalTexture.has_value()) {
            MatData.Desc.NormalScale = SrcMat.normalTexture->scale;
            core::Uuid TexHash{};
            if (CookSingleTextureSlot(
                    SrcMat.normalTexture->textureIndex,
                    TextureSemantic::NormalMapLinear,
                    "normal",
                    MatData.NormalTexturePath,
                    TexHash
                )) {
                MatData.Desc.NormalTextureHash = {TexHash.High, TexHash.Low};
            }
        }

        if (SrcMat.emissiveTexture.has_value()) {
            core::Uuid TexHash{};
            if (CookSingleTextureSlot(
                    SrcMat.emissiveTexture->textureIndex,
                    TextureSemantic::EmissiveSrgb,
                    "emissive",
                    MatData.EmissiveTexturePath,
                    TexHash
                )) {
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
                HasMr ? GetDecodedGltfTextureImage(SrcMat.pbrData.metallicRoughnessTexture->textureIndex) : nullptr;
            const DecodedImageRgba* OccImg =
                HasOcc ? GetDecodedGltfTextureImage(SrcMat.occlusionTexture->textureIndex) : nullptr;
            if (MrImg != nullptr || OccImg != nullptr) {
                const DecodedImageRgba CombinedOrm = CombineOrmImages(OccImg, MrImg);
                const std::string OrmLogical = std::format("{}/orm_mat_{}", Prefix, MatIdx);
                const TextureCookResult OrmRes = CookDecodedTexture(
                    CombinedOrm,
                    TextureSemantic::LinearData,
                    core::Uuid::FromName(OrmLogical),
                    Options.GenerateMipmaps
                );
                if (OrmRes.Success) {
                    if (!SaveCookedContainer(
                            OrmLogical,
                            asset::AssetKind::Texture,
                            OrmRes.ContentHash,
                            OrmRes.ContainerBytes
                        )) {
                        return Summary;
                    }
                    ++Summary.TexturesCooked;
                    MatData.OrmTexturePath = OrmLogical;
                    MatData.Desc.OrmTextureHash = {OrmRes.ContentHash.High, OrmRes.ContentHash.Low};
                }
            }
        }

        // Toon part role: VRM / glTF material-name inference first, then explicit sidecar overrides.
        const std::string_view SrcMatName(SrcMat.name.data(), SrcMat.name.size());
        if (MatData.Desc.ShadingModel == asset::ShadingModelId::Toon) {
            MatData.Desc.PartRole = InferMaterialPartRole(SrcMatName);
            const std::string LowerMatName = ToLowerAscii(SrcMatName);
            if (MatData.Desc.PartRole == asset::MaterialPartRole::Eye &&
                (LowerMatName.find("iris") != std::string::npos || LowerMatName.find("pupil") != std::string::npos)) {
                MatData.Desc.ToonFlags |= asset::MaterialToonFlags::EyeParallax;
            }
        }
        ApplySidecarMaterialOverrides(SrcMatName, MatData);

        const MaterialCookResult CookedMat = CookMaterialData(MatData, core::Uuid::FromName(MatData.LogicalPath));
        if (!CookedMat.Success) {
            Summary.ErrorMessage = CookedMat.ErrorMessage;
            return Summary;
        }
        if (!SaveCookedContainer(
                MatData.LogicalPath,
                asset::AssetKind::Material,
                CookedMat.ContentHash,
                CookedMat.ContainerBytes
            )) {
            return Summary;
        }
        ++Summary.MaterialsCooked;
        CookedMaterialPaths.push_back(MatData.LogicalPath);
        CookedMaterialIsToon.push_back(MatData.Desc.ShadingModel == asset::ShadingModelId::Toon);
    }

    std::string DefaultMaterialPath;
    auto EnsureDefaultMaterialPath = [&]() -> const std::string& {
        if (!DefaultMaterialPath.empty()) {
            return DefaultMaterialPath;
        }
        asset::MaterialAssetData DefaultMat{};
        DefaultMat.LogicalPath = Prefix + "/mat_default";
        const MaterialCookResult CookedMat = CookMaterialData(DefaultMat, core::Uuid::FromName(DefaultMat.LogicalPath));
        if (CookedMat.Success &&
            SaveCookedContainer(
                DefaultMat.LogicalPath,
                asset::AssetKind::Material,
                CookedMat.ContentHash,
                CookedMat.ContainerBytes
            )) {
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

    // 2. Cook all glTF Meshes (preserving optional COLOR_0, TEXCOORD_1, JOINTS_0/WEIGHTS_0, and
    // Morph Targets MRP0).
    std::vector<std::string> CookedMeshPaths(Gltf.meshes.size());
    std::vector<std::vector<std::string>> CookedMeshMorphNames(Gltf.meshes.size());
    for (usize MeshIdx = 0; MeshIdx < Gltf.meshes.size(); ++MeshIdx) {
        const fastgltf::Mesh& SrcMesh = Gltf.meshes[MeshIdx];
        RawMeshCookInput MeshIn{};
        bool AnyHasColor0 = false;
        bool AnyHasUv1 = false;
        bool AnyHasSkin = false;
        bool MeshUsesToonMaterial = false;
        usize MaxMorphTargets = 0;

        // First scan whether any primitive in this mesh supplies COLOR_0, TEXCOORD_1, skinning, or
        // morph targets.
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
            MaxMorphTargets = std::max(MaxMorphTargets, Prim.targets.size());
        }
        if (MaxMorphTargets > 512u) {
            MaxMorphTargets = 512u;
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
        if (MaxMorphTargets > 0u) {
            MeshIn.VertexFlags |= asset::MeshVertexFlags::HasMorphTargets;
            MeshIn.MorphTargetNames.resize(MaxMorphTargets);
            MeshIn.DefaultMorphWeights.resize(MaxMorphTargets, 0.0f);
            for (usize TIdx = 0; TIdx < MaxMorphTargets; ++TIdx) {
                if (MeshIdx < VrmMeta.MeshMorphTargetNames.size() &&
                    TIdx < VrmMeta.MeshMorphTargetNames[MeshIdx].size() &&
                    !VrmMeta.MeshMorphTargetNames[MeshIdx][TIdx].empty()) {
                    MeshIn.MorphTargetNames[TIdx] = VrmMeta.MeshMorphTargetNames[MeshIdx][TIdx];
                } else {
                    MeshIn.MorphTargetNames[TIdx] = std::format("morph_{}", TIdx);
                }
                if (MeshIdx < VrmMeta.MeshDefaultMorphWeights.size() &&
                    TIdx < VrmMeta.MeshDefaultMorphWeights[MeshIdx].size()) {
                    MeshIn.DefaultMorphWeights[TIdx] = VrmMeta.MeshDefaultMorphWeights[MeshIdx][TIdx];
                }
            }
            CookedMeshMorphNames[MeshIdx] = MeshIn.MorphTargetNames;
        }

        const i32 EffectiveSkinIdx = (MeshIdx < MeshToSkinIndex.size() && MeshToSkinIndex[MeshIdx] >= 0)
            ? MeshToSkinIndex[MeshIdx]
            : ((AnyHasSkin && !SkinJointRemap.empty()) ? 0 : -1);

        struct PendingPrimMorph {
            usize VertexCount = 0;
            std::vector<asset::MorphDeltaVertexBinary> TargetMajorDeltas;
        };
        std::vector<PendingPrimMorph> PrimMorphChunks;

        for (const fastgltf::Primitive& Prim : SrcMesh.primitives) {
            if (Prim.type != fastgltf::PrimitiveType::Triangles) {
                continue;
            }
            const auto PosAttr = Prim.findAttribute("POSITION");
            if (PosAttr == Prim.attributes.cend() || !Prim.indicesAccessor.has_value() ||
                PosAttr->accessorIndex >= Gltf.accessors.size() || *Prim.indicesAccessor >= Gltf.accessors.size()) {
                continue;
            }

            const fastgltf::Accessor& PosAcc = Gltf.accessors[PosAttr->accessorIndex];
            const fastgltf::Accessor& IdxAcc = Gltf.accessors[*Prim.indicesAccessor];
            if (PosAcc.count == 0 || PosAcc.type != fastgltf::AccessorType::Vec3 || IdxAcc.count < 3 ||
                (IdxAcc.count % 3u) != 0u || IdxAcc.type != fastgltf::AccessorType::Scalar) {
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

            fastgltf::iterateAccessorWithIndex<glm::vec3>(Gltf, PosAcc, [&](glm::vec3 Val, std::size_t VtxIndex) {
                PrimVerts[VtxIndex].Position = {Val.x, Val.y, Val.z};
            });

            bool HasNormals = false;
            if (const auto NormAttr = Prim.findAttribute("NORMAL");
                NormAttr != Prim.attributes.cend() && NormAttr->accessorIndex < Gltf.accessors.size()) {
                const fastgltf::Accessor& NormAcc = Gltf.accessors[NormAttr->accessorIndex];
                if (NormAcc.count == PosAcc.count && NormAcc.type == fastgltf::AccessorType::Vec3) {
                    HasNormals = true;
                    fastgltf::iterateAccessorWithIndex<glm::vec3>(
                        Gltf,
                        NormAcc,
                        [&](glm::vec3 Val, std::size_t VtxIndex) {
                            PrimVerts[VtxIndex].Normal = {Val.x, Val.y, Val.z};
                        }
                    );
                }
            }

            bool HasTangents = false;
            if (const auto TanAttr = Prim.findAttribute("TANGENT");
                TanAttr != Prim.attributes.cend() && TanAttr->accessorIndex < Gltf.accessors.size()) {
                const fastgltf::Accessor& TanAcc = Gltf.accessors[TanAttr->accessorIndex];
                if (TanAcc.count == PosAcc.count && TanAcc.type == fastgltf::AccessorType::Vec4) {
                    HasTangents = true;
                    fastgltf::iterateAccessorWithIndex<glm::vec4>(
                        Gltf,
                        TanAcc,
                        [&](glm::vec4 Val, std::size_t VtxIndex) {
                            PrimVerts[VtxIndex].Tangent = {Val.x, Val.y, Val.z, Val.w};
                        }
                    );
                }
            }

            if (const auto Uv0Attr = Prim.findAttribute("TEXCOORD_0");
                Uv0Attr != Prim.attributes.cend() && Uv0Attr->accessorIndex < Gltf.accessors.size()) {
                const fastgltf::Accessor& Uv0Acc = Gltf.accessors[Uv0Attr->accessorIndex];
                if (Uv0Acc.count == PosAcc.count && Uv0Acc.type == fastgltf::AccessorType::Vec2) {
                    fastgltf::iterateAccessorWithIndex<glm::vec2>(
                        Gltf,
                        Uv0Acc,
                        [&](glm::vec2 Val, std::size_t VtxIndex) {
                            PrimVerts[VtxIndex].Uv0 = {Val.x, Val.y};
                        }
                    );
                }
            }

            if (UseExtraStream) {
                if (const auto ColAttr = Prim.findAttribute("COLOR_0");
                    ColAttr != Prim.attributes.cend() && ColAttr->accessorIndex < Gltf.accessors.size()) {
                    const fastgltf::Accessor& ColAcc = Gltf.accessors[ColAttr->accessorIndex];
                    if (ColAcc.count == PosAcc.count) {
                        if (ColAcc.type == fastgltf::AccessorType::Vec4) {
                            fastgltf::iterateAccessorWithIndex<glm::vec4>(
                                Gltf,
                                ColAcc,
                                [&](glm::vec4 Val, std::size_t VtxIndex) {
                                    PrimExtra[VtxIndex].Color0Rgba8 = PackRgba8Color(Val);
                                }
                            );
                        } else if (ColAcc.type == fastgltf::AccessorType::Vec3) {
                            fastgltf::iterateAccessorWithIndex<glm::vec3>(
                                Gltf,
                                ColAcc,
                                [&](glm::vec3 Val, std::size_t VtxIndex) {
                                    PrimExtra[VtxIndex].Color0Rgba8 =
                                        PackRgba8Color(core::Vec4{Val.x, Val.y, Val.z, 1.0f});
                                }
                            );
                        }
                    }
                }

                if (const auto Uv1Attr = Prim.findAttribute("TEXCOORD_1");
                    Uv1Attr != Prim.attributes.cend() && Uv1Attr->accessorIndex < Gltf.accessors.size()) {
                    const fastgltf::Accessor& Uv1Acc = Gltf.accessors[Uv1Attr->accessorIndex];
                    if (Uv1Acc.count == PosAcc.count && Uv1Acc.type == fastgltf::AccessorType::Vec2) {
                        fastgltf::iterateAccessorWithIndex<glm::vec2>(
                            Gltf,
                            Uv1Acc,
                            [&](glm::vec2 Val, std::size_t VtxIndex) {
                                PrimExtra[VtxIndex].Uv1 = {Val.x, Val.y};
                            }
                        );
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
                        JAcc.type == fastgltf::AccessorType::Vec4 && WAcc.type == fastgltf::AccessorType::Vec4) {
                        std::vector<glm::uvec4> RawJoints(PosAcc.count, glm::uvec4{0u});
                        std::vector<glm::vec4> RawWeights(PosAcc.count, glm::vec4{1.0f, 0.0f, 0.0f, 0.0f});
                        fastgltf::iterateAccessorWithIndex<glm::uvec4>(
                            Gltf,
                            JAcc,
                            [&](glm::uvec4 Val, std::size_t VtxIndex) {
                                RawJoints[VtxIndex] = Val;
                            }
                        );
                        fastgltf::iterateAccessorWithIndex<glm::vec4>(
                            Gltf,
                            WAcc,
                            [&](glm::vec4 Val, std::size_t VtxIndex) {
                                RawWeights[VtxIndex] = Val;
                            }
                        );
                        for (usize VtxIndex = 0; VtxIndex < PosAcc.count; ++VtxIndex) {
                            glm::uvec4 MappedJoints = RawJoints[VtxIndex];
                            if (EffectiveSkinIdx >= 0 && std::cmp_less(EffectiveSkinIdx, SkinJointRemap.size())) {
                                const auto& RemapTbl = SkinJointRemap[static_cast<usize>(EffectiveSkinIdx)];
                                for (int Comp = 0; Comp < 4; ++Comp) {
                                    const u32 SrcJ = MappedJoints[Comp];
                                    MappedJoints[Comp] = (SrcJ < RemapTbl.size()) ? RemapTbl[SrcJ] : 0u;
                                }
                            }
                            PrimSkin[VtxIndex] = PackSkinWeights(MappedJoints, RawWeights[VtxIndex]);
                        }
                    }
                }
            }

            std::vector<u32> PrimIndices(IdxAcc.count);
            fastgltf::iterateAccessorWithIndex<u32>(Gltf, IdxAcc, [&](u32 Val, std::size_t IdxPos) {
                PrimIndices[IdxPos] = Val;
            });

            GenerateMissingNormalsAndTangents(PrimVerts, PrimIndices, !HasNormals, !HasTangents);

            if (NormalizeFromNegZ) {
                const auto CanonicalZero = [](f32 V) noexcept {
                    return (V == 0.0f) ? 0.0f : V;
                };
                for (asset::PbrStaticVertex& Vtx : PrimVerts) {
                    Vtx.Position[0] = CanonicalZero(-Vtx.Position[0]);
                    Vtx.Position[2] = CanonicalZero(-Vtx.Position[2]);
                    Vtx.Normal[0] = CanonicalZero(-Vtx.Normal[0]);
                    Vtx.Normal[2] = CanonicalZero(-Vtx.Normal[2]);
                    Vtx.Tangent[0] = CanonicalZero(-Vtx.Tangent[0]);
                    Vtx.Tangent[2] = CanonicalZero(-Vtx.Tangent[2]);
                }
            }

            if (MaxMorphTargets > 0u) {
                PendingPrimMorph PMorph{};
                PMorph.VertexCount = PosAcc.count;
                PMorph.TargetMajorDeltas.resize(MaxMorphTargets * PosAcc.count);
                const usize PrimTargetCount = std::min(MaxMorphTargets, Prim.targets.size());
                const f32 FlipSign = NormalizeFromNegZ ? -1.0f : 1.0f;
                const auto CanonicalZero = [](f32 V) noexcept {
                    return (V == 0.0f) ? 0.0f : V;
                };

                for (usize TIdx = 0; TIdx < PrimTargetCount; ++TIdx) {
                    asset::MorphDeltaVertexBinary* DstSlice = PMorph.TargetMajorDeltas.data() + TIdx * PosAcc.count;
                    if (const auto MPosAttr = Prim.findTargetAttribute(TIdx, "POSITION");
                        MPosAttr != Prim.targets[TIdx].cend() && MPosAttr->accessorIndex < Gltf.accessors.size()) {
                        const fastgltf::Accessor& MPosAcc = Gltf.accessors[MPosAttr->accessorIndex];
                        if (MPosAcc.count == PosAcc.count && MPosAcc.type == fastgltf::AccessorType::Vec3) {
                            fastgltf::iterateAccessorWithIndex<glm::vec3>(
                                Gltf,
                                MPosAcc,
                                [&](glm::vec3 Val, std::size_t VtxIndex) {
                                    if (std::isfinite(Val.x) && std::isfinite(Val.y) && std::isfinite(Val.z)) {
                                        DstSlice[VtxIndex].DeltaPosition = {
                                            CanonicalZero(Val.x * FlipSign),
                                            CanonicalZero(Val.y),
                                            CanonicalZero(Val.z * FlipSign),
                                        };
                                    }
                                }
                            );
                        }
                    }
                    if (const auto MNrmAttr = Prim.findTargetAttribute(TIdx, "NORMAL");
                        MNrmAttr != Prim.targets[TIdx].cend() && MNrmAttr->accessorIndex < Gltf.accessors.size()) {
                        const fastgltf::Accessor& MNrmAcc = Gltf.accessors[MNrmAttr->accessorIndex];
                        if (MNrmAcc.count == PosAcc.count && MNrmAcc.type == fastgltf::AccessorType::Vec3) {
                            fastgltf::iterateAccessorWithIndex<glm::vec3>(
                                Gltf,
                                MNrmAcc,
                                [&](glm::vec3 Val, std::size_t VtxIndex) {
                                    if (std::isfinite(Val.x) && std::isfinite(Val.y) && std::isfinite(Val.z)) {
                                        DstSlice[VtxIndex].DeltaNormal = {
                                            CanonicalZero(Val.x * FlipSign),
                                            CanonicalZero(Val.y),
                                            CanonicalZero(Val.z * FlipSign),
                                        };
                                    }
                                }
                            );
                        }
                    }
                }
                PrimMorphChunks.push_back(std::move(PMorph));
            }

            std::string MatPath;
            if (Prim.materialIndex.has_value() && *Prim.materialIndex < CookedMaterialPaths.size()) {
                MatPath = CookedMaterialPaths[*Prim.materialIndex];
                if (*Prim.materialIndex < CookedMaterialIsToon.size() && CookedMaterialIsToon[*Prim.materialIndex]) {
                    MeshUsesToonMaterial = true;
                }
            } else {
                MatPath = EnsureDefaultMaterialPath();
                if (MatPath.empty()) {
                    return Summary;
                }
            }

            u32 LocalMatSlot = 0;
            const auto ExistingSlot = std::ranges::find(MeshIn.MaterialSlotPaths, MatPath);
            if (ExistingSlot != MeshIn.MaterialSlotPaths.end()) {
                LocalMatSlot = static_cast<u32>(std::distance(MeshIn.MaterialSlotPaths.begin(), ExistingSlot));
            } else {
                LocalMatSlot = static_cast<u32>(MeshIn.MaterialSlotPaths.size());
                MeshIn.MaterialSlotPaths.push_back(MatPath);
            }

            const auto BaseVertexOffset = static_cast<u32>(MeshIn.Vertices.size());
            const auto FirstIndex = static_cast<u32>(MeshIn.Indices.size());
            MeshIn.Vertices.insert(MeshIn.Vertices.end(), PrimVerts.begin(), PrimVerts.end());
            if (UseExtraStream) {
                MeshIn.ExtraVertices.insert(MeshIn.ExtraVertices.end(), PrimExtra.begin(), PrimExtra.end());
            }
            if (AnyHasSkin) {
                MeshIn.SkinVertices.insert(MeshIn.SkinVertices.end(), PrimSkin.begin(), PrimSkin.end());
            }
            for (u32 LocalIdx : PrimIndices) {
                MeshIn.Indices.push_back(BaseVertexOffset + LocalIdx);
            }

            MeshIn.Submeshes.push_back(
                RawSubmeshInput{
                    .FirstIndex = FirstIndex,
                    .IndexCount = static_cast<u32>(PrimIndices.size()),
                    .MaterialSlot = LocalMatSlot,
                }
            );
        }

        if (MeshIn.Vertices.empty() || MeshIn.Indices.empty()) {
            continue;
        }

        // Toon meshes carry welded smoothed normals for the inverted-hull CharacterOutlinePass.
        if (MeshUsesToonMaterial || SidecarForcesOutlineNormals) {
            ComputeSmoothedOutlineNormals(MeshIn);
        }

        if (MaxMorphTargets > 0u && !PrimMorphChunks.empty()) {
            MeshIn.MorphDeltas.resize(MaxMorphTargets * MeshIn.Vertices.size());
            usize RunningVtxBase = 0;
            for (const PendingPrimMorph& PMorph : PrimMorphChunks) {
                for (usize TIdx = 0; TIdx < MaxMorphTargets; ++TIdx) {
                    std::memcpy(
                        MeshIn.MorphDeltas.data() + TIdx * MeshIn.Vertices.size() + RunningVtxBase,
                        PMorph.TargetMajorDeltas.data() + TIdx * PMorph.VertexCount,
                        PMorph.VertexCount * sizeof(asset::MorphDeltaVertexBinary)
                    );
                }
                RunningVtxBase += PMorph.VertexCount;
            }
        }

        const std::string LogicalMesh = std::format("{}/mesh_{}", Prefix, MeshIdx);
        const MeshCookResult MeshRes = CookMeshData(MeshIn, core::Uuid::FromName(LogicalMesh), Options.GenerateLods);
        if (!MeshRes.Success) {
            Summary.ErrorMessage = MeshRes.ErrorMessage;
            return Summary;
        }
        if (!SaveCookedContainer(LogicalMesh, asset::AssetKind::Mesh, MeshRes.ContentHash, MeshRes.ContainerBytes)) {
            return Summary;
        }
        ++Summary.MeshesCooked;
        CookedMeshPaths[MeshIdx] = LogicalMesh;
    }

    // 3. Cook Unified Character Skeleton, Humanoid Avatar (.avatar.json), & Animations.
    std::vector<std::string> CookedSkinPaths(Gltf.skins.size());
    std::unordered_map<usize, core::Mat4> RootJointAncestorPrefix;
    asset::HumanoidAvatarData CookedAvatar{};
    bool HasCookedAvatar = false;

    if (!UnifiedJointNodes.empty()) {
        asset::SkeletonAssetData SkelData{};
        SkelData.LogicalPath = Prefix + "/skeleton_0";
        SkelData.Joints.resize(UnifiedJointNodes.size());

        bool FoundRoot = false;
        for (usize JIdx = 0; JIdx < UnifiedJointNodes.size(); ++JIdx) {
            const usize NodeIdx = UnifiedJointNodes[JIdx];
            asset::SkeletonJointDesc& DstJoint = SkelData.Joints[JIdx];

            core::Mat4 RawIbm{1.0f};
            if (const auto IbmIt = NodeRawInverseBind.find(NodeIdx); IbmIt != NodeRawInverseBind.end()) {
                RawIbm = IbmIt->second;
            }
            DstJoint.InverseBindMatrix = RawIbm * CoordFix;

            if (NodeIdx < Gltf.nodes.size()) {
                DstJoint.Name = NodeNames[NodeIdx];

                core::Mat4 NonJointPrefix{1.0f};
                i32 CursorParent = NodeParentIndices[NodeIdx];
                usize GuardHops = 0;
                while (CursorParent >= 0 && GuardHops < Gltf.nodes.size()) {
                    const auto CursorUsize = static_cast<usize>(CursorParent);
                    if (const auto FoundParentJoint = UnifiedNodeToJointIndex.find(CursorUsize);
                        FoundParentJoint != UnifiedNodeToJointIndex.end()) {
                        DstJoint.ParentIndex = static_cast<i32>(FoundParentJoint->second);
                        break;
                    }
                    NonJointPrefix = NodeLocalBindMats[CursorUsize] * NonJointPrefix;
                    CursorParent = NodeParentIndices[CursorUsize];
                    ++GuardHops;
                }

                if (DstJoint.ParentIndex < 0) {
                    NonJointPrefix = CoordFix * NonJointPrefix;
                    RootJointAncestorPrefix[NodeIdx] = NonJointPrefix;
                }

                const core::Mat4 EffectiveBindLocal = NonJointPrefix * NodeLocalBindMats[NodeIdx];
                DecomposeTrs(EffectiveBindLocal, DstJoint.BindTranslation, DstJoint.BindRotation, DstJoint.BindScale);
            }
            if (DstJoint.ParentIndex < 0 && !FoundRoot) {
                SkelData.RootJointIndex = static_cast<u32>(JIdx);
                FoundRoot = true;
            }
        }

        // PMX conversions (scripts/convert_pmx_to_gltf.py) carry the MMD rig in the root extras.mmd.
        if (std::string RigError;
            !BuildMmdRigFromGltfExtras(RawGltfJson, UnifiedNodeToJointIndex, SkelData.MmdRig, RigError)) {
            Summary.ErrorMessage = std::format("{}: {}", PathToUtf8(GltfPath), RigError);
            return Summary;
        }
        const SkeletonCookResult SkelRes = CookSkeletonData(SkelData, core::Uuid::FromName(SkelData.LogicalPath));
        if (!SkelRes.Success) {
            Summary.ErrorMessage = SkelRes.ErrorMessage;
            return Summary;
        }
        if (!SaveCookedContainer(
                SkelData.LogicalPath,
                asset::AssetKind::Skeleton,
                SkelRes.ContentHash,
                SkelRes.ContainerBytes
            )) {
            return Summary;
        }
        ++Summary.SkeletonsCooked;

        const std::string PrimarySkeletonKey = Prefix + "/skeleton";
        ManifestJson["assets"][PrimarySkeletonKey] = ManifestJson["assets"][SkelData.LogicalPath];
        Summary.ModelPrefab.SkeletonLogicalPath = PrimarySkeletonKey;

        for (usize SkinIdx = 0; SkinIdx < Gltf.skins.size(); ++SkinIdx) {
            const std::string SkinAlias = std::format("{}/skeleton_{}", Prefix, SkinIdx);
            ManifestJson["assets"][SkinAlias] = ManifestJson["assets"][SkelData.LogicalPath];
            CookedSkinPaths[SkinIdx] = PrimarySkeletonKey;
        }

        // Generate & write calibrated Humanoid Avatar (.avatar.json) when humanoid bones exist.
        const std::filesystem::path SidecarAvatar = BaseDir / (Stem + ".avatar.json");
        SkelData.LogicalPath = PrimarySkeletonKey;
        CookedAvatar = BuildCookedHumanoidAvatar(
            SkelData,
            VrmMeta,
            UnifiedNodeToJointIndex,
            CookedMeshPaths,
            NodeToMeshIndex,
            CookedMeshMorphNames,
            NormalizeFromNegZ,
            SidecarAvatar
        );
        // VRM 1.0 `VRMC_springBone` / VRM 0.x `secondaryAnimation` secondary physics (a sidecar avatar
        // that authors its own "spring_bones" block stays authoritative).
        if (CookedAvatar.SpringBones.IsEmpty()) {
            CookedAvatar.SpringBones = BuildCookedSpringBones(
                ExtractVrmSpringBones(RawGltfJson),
                SkelData,
                UnifiedNodeToJointIndex,
                NormalizeFromNegZ
            );
        }
        if (CookedAvatar.MappedBoneCount() > 0u || !CookedAvatar.Expressions.empty()) {
            HasCookedAvatar = true;
            std::string FlatPrefix = Prefix;
            std::ranges::replace(FlatPrefix, '/', '_');
            const std::string AvatarFileName = FlatPrefix + ".avatar.json";
            const std::filesystem::path AvatarOutPath = OutputDir / AvatarFileName;
            const std::string AvatarJsonText = asset::SerializeHumanoidAvatarToJson(CookedAvatar);
            const std::span<const u8> AvatarBytes(
                reinterpret_cast<const u8*>(AvatarJsonText.data()),
                AvatarJsonText.size()
            );
            if (!WriteBinaryFileAtomic(AvatarOutPath, AvatarBytes)) {
                Summary.ErrorMessage = "Failed writing cooked .avatar.json";
                return Summary;
            }
            const std::string AvatarLogicalKey = Prefix + "/avatar";
            const std::string AvatarCookedRel = "cooked/" + AvatarFileName;
            ManifestJson["assets"][AvatarLogicalKey] = AvatarCookedRel;
            Summary.ModelPrefab.AvatarLogicalPath = AvatarLogicalKey;
        }
    }

    if (!UnifiedNodeToJointIndex.empty() || !Gltf.animations.empty()) {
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
            if (HasCookedAvatar) {
                AnimData.SourceAvatarPath = Summary.ModelPrefab.AvatarLogicalPath;
                AnimData.SourceHipsHeightM = CookedAvatar.ReferenceHipsHeightM;
            }

            auto RegisterTargetName = [&](std::string_view Name) -> u16 {
                if (Name.empty()) {
                    return 0xFFFFu;
                }
                for (usize Idx = 0; Idx < AnimData.ChannelTargetNames.size(); ++Idx) {
                    if (AnimData.ChannelTargetNames[Idx] == Name) {
                        return static_cast<u16>(Idx);
                    }
                }
                if (AnimData.ChannelTargetNames.size() >= 65534u) {
                    return 0xFFFFu;
                }
                const auto Assigned = static_cast<u16>(AnimData.ChannelTargetNames.size());
                AnimData.ChannelTargetNames.emplace_back(Name);
                return Assigned;
            };

            for (const fastgltf::AnimationChannel& SrcChan : SrcAnim.channels) {
                if (!SrcChan.nodeIndex.has_value() || SrcChan.samplerIndex >= SrcAnim.samplers.size() ||
                    *SrcChan.nodeIndex >= Gltf.nodes.size()) {
                    continue;
                }
                const usize TargetNode = *SrcChan.nodeIndex;
                const fastgltf::AnimationSampler& SrcSampler = SrcAnim.samplers[SrcChan.samplerIndex];
                if (SrcSampler.inputAccessor >= Gltf.accessors.size() ||
                    SrcSampler.outputAccessor >= Gltf.accessors.size()) {
                    continue;
                }
                const fastgltf::Accessor& TimeAcc = Gltf.accessors[SrcSampler.inputAccessor];
                const fastgltf::Accessor& OutAcc = Gltf.accessors[SrcSampler.outputAccessor];
                if (TimeAcc.count == 0 || TimeAcc.type != fastgltf::AccessorType::Scalar) {
                    continue;
                }

                const bool IsCubic = (SrcSampler.interpolation == fastgltf::AnimationInterpolation::CubicSpline);

                // Morph Target Weights channel (AnimationPath::Weights)
                if (SrcChan.path == fastgltf::AnimationPath::Weights) {
                    const i32 MeshIdx = NodeToMeshIndex[TargetNode];
                    if (MeshIdx < 0 || std::cmp_greater_equal(MeshIdx, CookedMeshMorphNames.size()) ||
                        CookedMeshMorphNames[static_cast<usize>(MeshIdx)].empty()) {
                        continue;
                    }
                    const usize MorphArity = CookedMeshMorphNames[static_cast<usize>(MeshIdx)].size();
                    const usize ExpectedFloats = TimeAcc.count * MorphArity * (IsCubic ? 3u : 1u);
                    if (OutAcc.type != fastgltf::AccessorType::Scalar || OutAcc.count != ExpectedFloats ||
                        MorphArity > 512u) {
                        continue;
                    }

                    const u32 FirstTime = static_cast<u32>(AnimData.KeyframeTimes.size());
                    const u32 FirstVal = static_cast<u32>(AnimData.KeyframeValues.size());

                    std::vector<f32> Times(TimeAcc.count, 0.0f);
                    f32 PrevValidTime = 0.0f;
                    fastgltf::iterateAccessorWithIndex<f32>(Gltf, TimeAcc, [&](f32 Val, std::size_t Idx) {
                        const f32 SafeT = std::isfinite(Val) ? std::max({PrevValidTime, 0.0f, Val}) : PrevValidTime;
                        Times[Idx] = SafeT;
                        PrevValidTime = SafeT;
                        AnimData.DurationSeconds = std::max(AnimData.DurationSeconds, SafeT);
                    });
                    AnimData.KeyframeTimes.insert(AnimData.KeyframeTimes.end(), Times.begin(), Times.end());

                    std::vector<f32> RawWeights(OutAcc.count, 0.0f);
                    fastgltf::iterateAccessorWithIndex<f32>(Gltf, OutAcc, [&](f32 Val, std::size_t Idx) {
                        RawWeights[Idx] = std::isfinite(Val) ? Val : 0.0f;
                    });
                    for (usize SampleIdx = 0; SampleIdx < TimeAcc.count; ++SampleIdx) {
                        const usize BaseIdx = IsCubic ? (SampleIdx * 3u + 1u) * MorphArity : SampleIdx * MorphArity;
                        for (usize MIdx = 0; MIdx < MorphArity; ++MIdx) {
                            AnimData.KeyframeValues.push_back(RawWeights[BaseIdx + MIdx]);
                        }
                    }

                    const u16 NameIdx = RegisterTargetName(CookedMeshPaths[static_cast<usize>(MeshIdx)]);
                    u8 ChanFlags = asset::AnimationChannelFlags::None;
                    if (NameIdx != 0xFFFFu) {
                        ChanFlags |= asset::AnimationChannelFlags::HasTargetName;
                    }
                    AnimData.Channels.push_back(
                        asset::AnimationChannelBinaryDesc{
                            .TargetJointIndex = static_cast<u32>(MeshIdx),
                            .TargetProperty = asset::AnimationTargetProperty::MorphWeights,
                            .Interpolation = (SrcSampler.interpolation == fastgltf::AnimationInterpolation::Step)
                                ? asset::AnimationInterpolation::Step
                                : asset::AnimationInterpolation::Linear,
                            .ChannelFlags = ChanFlags,
                            .HumanoidBone = 0xFFu,
                            .SampleCount = static_cast<u32>(TimeAcc.count),
                            .FirstTimeIndex = FirstTime,
                            .FirstValueIndex = FirstVal,
                            .ValueArity = static_cast<u16>(MorphArity),
                            .TargetNameIndex = NameIdx,
                        }
                    );
                    continue;
                }

                const auto JointIt = UnifiedNodeToJointIndex.find(TargetNode);
                if (JointIt == UnifiedNodeToJointIndex.end()) {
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

                const usize ExpectedOutCount = IsCubic ? (TimeAcc.count * 3u) : TimeAcc.count;
                if (OutAcc.count != ExpectedOutCount) {
                    continue;
                }

                bool HasRootPrefix = false;
                core::Mat4 RootPrefixMat{1.0f};
                core::Vec3 RootPrefixT{0.0f};
                core::Quat RootPrefixR{1.0f, 0.0f, 0.0f, 0.0f};
                core::Vec3 RootPrefixS{1.0f, 1.0f, 1.0f};
                if (const auto PrefIt = RootJointAncestorPrefix.find(TargetNode);
                    PrefIt != RootJointAncestorPrefix.end()) {
                    HasRootPrefix = true;
                    RootPrefixMat = PrefIt->second;
                    DecomposeTrs(RootPrefixMat, RootPrefixT, RootPrefixR, RootPrefixS);
                }

                const u32 FirstTime = static_cast<u32>(AnimData.KeyframeTimes.size());
                const u32 FirstVal = static_cast<u32>(AnimData.KeyframeValues.size());

                std::vector<f32> Times(TimeAcc.count, 0.0f);
                f32 PrevValidTime = 0.0f;
                fastgltf::iterateAccessorWithIndex<f32>(Gltf, TimeAcc, [&](f32 Val, std::size_t Idx) {
                    const f32 SafeT = std::isfinite(Val) ? std::max({PrevValidTime, 0.0f, Val}) : PrevValidTime;
                    Times[Idx] = SafeT;
                    PrevValidTime = SafeT;
                    AnimData.DurationSeconds = std::max(AnimData.DurationSeconds, SafeT);
                });
                AnimData.KeyframeTimes.insert(AnimData.KeyframeTimes.end(), Times.begin(), Times.end());

                if (Prop == asset::AnimationTargetProperty::Rotation) {
                    if (OutAcc.type != fastgltf::AccessorType::Vec4) {
                        AnimData.KeyframeTimes.resize(FirstTime);
                        continue;
                    }
                    std::vector<glm::vec4> RawQuats(OutAcc.count);
                    fastgltf::iterateAccessorWithIndex<glm::vec4>(Gltf, OutAcc, [&](glm::vec4 Val, std::size_t Idx) {
                        RawQuats[Idx] = Val;
                    });
                    for (usize SampleIdx = 0; SampleIdx < TimeAcc.count; ++SampleIdx) {
                        glm::vec4 Q = IsCubic ? RawQuats[SampleIdx * 3u + 1u] : RawQuats[SampleIdx];
                        if (!std::isfinite(Q.x) || !std::isfinite(Q.y) || !std::isfinite(Q.z) || !std::isfinite(Q.w)) {
                            Q = glm::vec4{0.0f, 0.0f, 0.0f, 1.0f};
                        }
                        core::Quat QuatVal{Q.w, Q.x, Q.y, Q.z};
                        const f32 QLenSq = glm::dot(QuatVal, QuatVal);
                        QuatVal = (QLenSq > 1e-8f) ? glm::normalize(QuatVal) : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
                        if (HasRootPrefix) {
                            QuatVal = glm::normalize(RootPrefixR * QuatVal);
                        }
                        AnimData.KeyframeValues.push_back(QuatVal.x);
                        AnimData.KeyframeValues.push_back(QuatVal.y);
                        AnimData.KeyframeValues.push_back(QuatVal.z);
                        AnimData.KeyframeValues.push_back(QuatVal.w);
                    }
                } else {
                    if (OutAcc.type != fastgltf::AccessorType::Vec3) {
                        AnimData.KeyframeTimes.resize(FirstTime);
                        continue;
                    }
                    std::vector<glm::vec3> RawVecs(OutAcc.count);
                    fastgltf::iterateAccessorWithIndex<glm::vec3>(Gltf, OutAcc, [&](glm::vec3 Val, std::size_t Idx) {
                        RawVecs[Idx] = Val;
                    });
                    for (usize SampleIdx = 0; SampleIdx < TimeAcc.count; ++SampleIdx) {
                        glm::vec3 V = IsCubic ? RawVecs[SampleIdx * 3u + 1u] : RawVecs[SampleIdx];
                        if (!std::isfinite(V.x) || !std::isfinite(V.y) || !std::isfinite(V.z)) {
                            V = (Prop == asset::AnimationTargetProperty::Scale) ? glm::vec3{1.0f, 1.0f, 1.0f}
                                                                                : glm::vec3{0.0f, 0.0f, 0.0f};
                        }
                        if (HasRootPrefix) {
                            if (Prop == asset::AnimationTargetProperty::Translation) {
                                V = core::Vec3{RootPrefixMat * core::Vec4{V, 1.0f}};
                            } else {
                                V = RootPrefixS * V;
                            }
                        }
                        AnimData.KeyframeValues.push_back(V.x);
                        AnimData.KeyframeValues.push_back(V.y);
                        AnimData.KeyframeValues.push_back(V.z);
                    }
                }

                u8 ChanFlags = asset::AnimationChannelFlags::None;
                u8 HumanoidBoneRaw = 0xFFu;
                if (HasCookedAvatar) {
                    const asset::HumanoidBoneId BoneId = CookedAvatar.FindBoneByJointIndex(JointIt->second);
                    if (BoneId != asset::HumanoidBoneId::Invalid) {
                        ChanFlags |= asset::AnimationChannelFlags::HasHumanoidBone;
                        HumanoidBoneRaw = static_cast<u8>(BoneId);
                    }
                }
                const u16 NameIdx = RegisterTargetName(NodeNames[TargetNode]);
                if (NameIdx != 0xFFFFu) {
                    ChanFlags |= asset::AnimationChannelFlags::HasTargetName;
                }

                AnimData.Channels.push_back(
                    asset::AnimationChannelBinaryDesc{
                        .TargetJointIndex = JointIt->second,
                        .TargetProperty = Prop,
                        .Interpolation = (SrcSampler.interpolation == fastgltf::AnimationInterpolation::Step)
                            ? asset::AnimationInterpolation::Step
                            : asset::AnimationInterpolation::Linear,
                        .ChannelFlags = ChanFlags,
                        .HumanoidBone = HumanoidBoneRaw,
                        .SampleCount = static_cast<u32>(TimeAcc.count),
                        .FirstTimeIndex = FirstTime,
                        .FirstValueIndex = FirstVal,
                        .ValueArity = static_cast<u16>((Prop == asset::AnimationTargetProperty::Rotation) ? 4u : 3u),
                        .TargetNameIndex = NameIdx,
                    }
                );
            }

            if (AnimData.Channels.empty()) {
                continue;
            }

            const AnimationCookResult AnimRes = CookAnimationData(AnimData, core::Uuid::FromName(AnimData.LogicalPath));
            if (!AnimRes.Success) {
                Summary.ErrorMessage = AnimRes.ErrorMessage;
                return Summary;
            }
            if (!SaveCookedContainer(
                    AnimData.LogicalPath,
                    asset::AssetKind::Animation,
                    AnimRes.ContentHash,
                    AnimRes.ContainerBytes
                )) {
                return Summary;
            }
            ++Summary.AnimationsCooked;
            Summary.ModelPrefab.AnimationLogicalPaths.push_back(AnimData.LogicalPath);
        }
    }

    // 4. Traverse scene hierarchy to build CookedModelEntry prefab metadata (with cycle guard).
    Summary.ModelPrefab.SourceLogicalPath = Prefix;
    std::vector<u8> ActiveAncestors(Gltf.nodes.size(), 0u);
    auto VisitNodeRecursive = [&](auto&& Self, usize NodeIdx, const core::Mat4& ParentTransform, u32 Depth) -> void {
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
            const bool IsSkinnedNode = Node.skinIndex.has_value() && *Node.skinIndex < CookedSkinPaths.size() &&
                !CookedSkinPaths[*Node.skinIndex].empty();
            NodeDesc.LocalToModel =
                IsSkinnedNode ? core::Mat4{1.0f} : (NormalizeFromNegZ ? (CoordFix * WorldMat * CoordFix) : WorldMat);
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
    if (Summary.ModelPrefab.Nodes.size() == 1 && !Summary.ModelPrefab.Nodes[0].MeshLogicalPath.empty()) {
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
    if (!Summary.ModelPrefab.AvatarLogicalPath.empty()) {
        ModelEntryJson["avatar"] = Summary.ModelPrefab.AvatarLogicalPath;
    }
    if (!Summary.ModelPrefab.AnimationLogicalPaths.empty()) {
        ModelEntryJson["animations"] = Summary.ModelPrefab.AnimationLogicalPaths;
    }
    ManifestJson["models"][Prefix] = std::move(ModelEntryJson);

    const std::string ManifestDump = core::ToCanonicalJsonText(ManifestJson);
    const std::span<const u8> ManifestBytes(reinterpret_cast<const u8*>(ManifestDump.data()), ManifestDump.size());
    if (!WriteBinaryFileAtomic(ManifestFile, ManifestBytes)) {
        Summary.ErrorMessage = "Failed writing asset_manifest.json";
        return Summary;
    }

    Summary.Success = true;
    return Summary;
}

}  // namespace plana::cooker
