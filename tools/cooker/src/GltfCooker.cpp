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
#include <iterator>
#include <limits>
#include <map>
#include <unordered_map>

#include "CookerFiles.h"
#include "SkeletonJointOrder.h"
#include "plana/asset/MaterialRule.h"
#include "plana/asset/MmdRig.h"
#include "plana/cooker/CookSidecar.h"
#include "plana/cooker/HumanoidAutoMapper.h"
#include "plana/cooker/MmdRigCooker.h"
#include "plana/cooker/SourceConventions.h"
#include "plana/cooker/SpringBoneCooker.h"
#include "plana/cooker/TextureCooker.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"

namespace plana::cooker {

namespace {

u32 PackRgba8Color(const core::Vec4& Color) noexcept {
    const auto ToByte = [](f32 Value) -> u32 {
        return static_cast<u32>(std::lround(std::clamp(Value, 0.0f, 1.0f) * 255.0f));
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
    usize MaxIndex = 0;
    for (usize Index = 0; Index < 4u; ++Index) {
        if (Clean[Index] > Clean[MaxIndex]) {
            MaxIndex = Index;
        }
        const auto Quant = static_cast<u16>(std::clamp(std::lround((Clean[Index] / Sum) * 65535.0), 0L, 65535L));
        Out.WeightsUnorm16[Index] = Quant;
        QuantizedSum += Quant;
    }

    const i32 Diff = 65535 - static_cast<i32>(QuantizedSum);
    const i32 Adjusted = std::clamp(static_cast<i32>(Out.WeightsUnorm16[MaxIndex]) + Diff, 0, 65535);
    Out.WeightsUnorm16[MaxIndex] = static_cast<u16>(Adjusted);
    for (usize Index = 0; Index < 4u; ++Index) {
        if (Out.WeightsUnorm16[Index] == 0u) {
            Out.JointIndices[Index] = 0u;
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
        std::vector<core::Vec3> AccumulatedNormals(Vertices.size(), core::Vec3{0.0f});
        for (usize Triangle = 0; Triangle + 2 < Indices.size(); Triangle += 3) {
            const u32 I0 = Indices[Triangle + 0];
            const u32 I1 = Indices[Triangle + 1];
            const u32 I2 = Indices[Triangle + 2];
            if (I0 >= Vertices.size() || I1 >= Vertices.size() || I2 >= Vertices.size()) {
                continue;
            }
            const core::Vec3 P0{Vertices[I0].Position[0], Vertices[I0].Position[1], Vertices[I0].Position[2]};
            const core::Vec3 P1{Vertices[I1].Position[0], Vertices[I1].Position[1], Vertices[I1].Position[2]};
            const core::Vec3 P2{Vertices[I2].Position[0], Vertices[I2].Position[1], Vertices[I2].Position[2]};
            const core::Vec3 FaceN = glm::cross(P1 - P0, P2 - P0);
            AccumulatedNormals[I0] += FaceN;
            AccumulatedNormals[I1] += FaceN;
            AccumulatedNormals[I2] += FaceN;
        }
        for (usize Index = 0; Index < Vertices.size(); ++Index) {
            const f32 LengthSquared = glm::dot(AccumulatedNormals[Index], AccumulatedNormals[Index]);
            const core::Vec3 Normal = LengthSquared > 1e-10f ? (AccumulatedNormals[Index] / std::sqrt(LengthSquared))
                                                             : core::Vec3{0.0f, 1.0f, 0.0f};
            Vertices[Index].Normal = {Normal.x, Normal.y, Normal.z};
        }
    }

    if (MissingTangents) {
        std::vector<core::Vec3> Tangent1(Vertices.size(), core::Vec3{0.0f});
        std::vector<core::Vec3> Tangent2(Vertices.size(), core::Vec3{0.0f});

        for (usize Triangle = 0; Triangle + 2 < Indices.size(); Triangle += 3) {
            const u32 I0 = Indices[Triangle + 0];
            const u32 I1 = Indices[Triangle + 1];
            const u32 I2 = Indices[Triangle + 2];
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

            const f32 Determinant = DeltaUv1.x * DeltaUv2.y - DeltaUv2.x * DeltaUv1.y;
            if (std::abs(Determinant) < 1e-8f) {
                continue;
            }
            const f32 InverseDeterminant = 1.0f / Determinant;
            const core::Vec3 SDir = (Edge1 * DeltaUv2.y - Edge2 * DeltaUv1.y) * InverseDeterminant;
            const core::Vec3 TDir = (Edge2 * DeltaUv1.x - Edge1 * DeltaUv2.x) * InverseDeterminant;

            Tangent1[I0] += SDir;
            Tangent1[I1] += SDir;
            Tangent1[I2] += SDir;

            Tangent2[I0] += TDir;
            Tangent2[I1] += TDir;
            Tangent2[I2] += TDir;
        }

        for (usize Index = 0; Index < Vertices.size(); ++Index) {
            const core::Vec3 Normal{Vertices[Index].Normal[0], Vertices[Index].Normal[1], Vertices[Index].Normal[2]};
            const core::Vec3 RawT = Tangent1[Index];
            core::Vec3 OrthogonalTangent = RawT - Normal * glm::dot(Normal, RawT);
            const f32 LengthSquared = glm::dot(OrthogonalTangent, OrthogonalTangent);
            if (LengthSquared > 1e-8f) {
                OrthogonalTangent /= std::sqrt(LengthSquared);
                // glTF 2.0 UV (0,0) is top-left (+V points down), whereas OpenGL normal map +Y
                // bitangent points up (-dP/dv).
                const f32 Handedness =
                    (glm::dot(glm::cross(Normal, OrthogonalTangent), Tangent2[Index]) > 0.0f) ? -1.0f : 1.0f;
                Vertices[Index].Tangent = {OrthogonalTangent.x, OrthogonalTangent.y, OrthogonalTangent.z, Handedness};
            } else {
                const core::Vec3 Axis =
                    (std::abs(Normal.y) < 0.99f) ? core::Vec3{0.0f, 1.0f, 0.0f} : core::Vec3{1.0f, 0.0f, 0.0f};
                const core::Vec3 FallbackT = glm::normalize(glm::cross(Axis, Normal));
                Vertices[Index].Tangent = {FallbackT.x, FallbackT.y, FallbackT.z, 1.0f};
            }
        }
    }
}

bool ExtractEncodedImageBytes(
    const fastgltf::Asset& GltfAsset,
    usize ImageIndex,
    const std::filesystem::path& BaseDirectory,
    std::vector<u8>& OutBytes
) {
    OutBytes.clear();
    if (ImageIndex >= GltfAsset.images.size()) {
        return false;
    }

    const fastgltf::Image& Image = GltfAsset.images[ImageIndex];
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
                const fastgltf::Buffer& Buffer = GltfAsset.buffers[View.bufferIndex];
                return std::visit(
                    [&](const auto& BufferData) -> bool {
                        using BufferSourceType = std::decay_t<decltype(BufferData)>;
                        if constexpr (
                            std::is_same_v<BufferSourceType, fastgltf::sources::Array> ||
                            std::is_same_v<BufferSourceType, fastgltf::sources::Vector> ||
                            std::is_same_v<BufferSourceType, fastgltf::sources::ByteView>
                        ) {
                            if (View.byteOffset + View.byteLength > BufferData.bytes.size()) {
                                return false;
                            }
                            OutBytes.resize(View.byteLength);
                            std::memcpy(OutBytes.data(), BufferData.bytes.data() + View.byteOffset, View.byteLength);
                            return !OutBytes.empty();
                        } else {
                            return false;
                        }
                    },
                    Buffer.data
                );
            } else if constexpr (std::is_same_v<SourceType, fastgltf::sources::URI>) {
                const std::filesystem::path RelativeUri = Source.uri->fspath();
                if (RelativeUri.empty() || RelativeUri.is_absolute() || RelativeUri.has_root_name() ||
                    RelativeUri.has_root_directory()) {
                    return false;
                }
                for (const auto& Part : RelativeUri) {
                    if (Part == "..") {
                        return false;
                    }
                }
                const std::filesystem::path Candidate = BaseDirectory / RelativeUri;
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
        Image.data
    );
}

core::Mat4 NodeLocalMatrix(const fastgltf::Node& Node) {
    if (const auto* TrsPtr = std::get_if<fastgltf::TRS>(&Node.transform)) {
        const core::Vec3 Translation{TrsPtr->translation[0], TrsPtr->translation[1], TrsPtr->translation[2]};
        const core::Quat RawRotation{
            TrsPtr->rotation[3],
            TrsPtr->rotation[0],
            TrsPtr->rotation[1],
            TrsPtr->rotation[2]
        };
        const f32 RotationLengthSquared = glm::dot(RawRotation, RawRotation);
        const core::Quat Rotation = (RotationLengthSquared > 1e-8f) ? (RawRotation / std::sqrt(RotationLengthSquared))
                                                                    : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
        const core::Vec3 Scale{TrsPtr->scale[0], TrsPtr->scale[1], TrsPtr->scale[2]};
        return glm::translate(core::Mat4{1.0f}, Translation) * glm::mat4_cast(Rotation) *
            glm::scale(core::Mat4{1.0f}, Scale);
    }
    if (const auto* MaterialPtr = std::get_if<fastgltf::math::nmat4x4>(&Node.transform)) {
        core::Mat4 Result{1.0f};
        for (i32 Column = 0; Column < 4; ++Column) {
            for (i32 Row = 0; Row < 4; ++Row) {
                Result[Column][Row] = (*MaterialPtr)[static_cast<usize>(Column)][static_cast<usize>(Row)];
            }
        }
        return Result;
    }
    return core::Mat4{1.0f};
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
            const std::span<const u8> RawBytes(
                reinterpret_cast<const u8*>(GatherSlice.data()),
                GatherSlice.size() * sizeof(asset::MorphDeltaVertexBinary)
            );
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

        std::vector<asset::PbrStaticVertex> OptionalVertices(FinalVertexCount);
        meshopt_remapVertexBuffer(
            OptionalVertices.data(),
            UniqueVertices.data(),
            UniqueVertexCount,
            sizeof(asset::PbrStaticVertex),
            FetchRemap.data()
        );

        std::vector<asset::ExtraMeshVertex> OptionalExtra;
        if (HasExtra) {
            OptionalExtra.resize(FinalVertexCount);
            meshopt_remapVertexBuffer(
                OptionalExtra.data(),
                UniqueExtra.data(),
                UniqueVertexCount,
                sizeof(asset::ExtraMeshVertex),
                FetchRemap.data()
            );
        }
        std::vector<asset::SkinnedVertexBinary> OptionalSkin;
        if (HasSkin) {
            OptionalSkin.resize(FinalVertexCount);
            meshopt_remapVertexBuffer(
                OptionalSkin.data(),
                UniqueSkin.data(),
                UniqueVertexCount,
                sizeof(asset::SkinnedVertexBinary),
                FetchRemap.data()
            );
        }
        std::vector<u32> OptionalOriginalIndex;
        if (HasMorph) {
            OptionalOriginalIndex.resize(FinalVertexCount);
            meshopt_remapVertexBuffer(
                OptionalOriginalIndex.data(),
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
            OptionalVertices,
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
                    OptionalVertices[0].Position.data(),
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

        MergedVertices.insert(MergedVertices.end(), OptionalVertices.begin(), OptionalVertices.end());
        if (HasExtra) {
            MergedExtra.insert(MergedExtra.end(), OptionalExtra.begin(), OptionalExtra.end());
        }
        if (HasSkin) {
            MergedSkin.insert(MergedSkin.end(), OptionalSkin.begin(), OptionalSkin.end());
        }
        if (HasMorph) {
            MergedOriginalVertexIndices
                .insert(MergedOriginalVertexIndices.end(), OptionalOriginalIndex.begin(), OptionalOriginalIndex.end());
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

    // Compute whole-mesh bounds across all vertices.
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
            .Payload = std::span<const u8>(
                reinterpret_cast<const u8*>(&Result.Header),
                sizeof(asset::MeshHeaderBinaryDescription)
            ),
        }
    );
    Chunks.push_back(
        asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkSubmeshTable,
            .Payload = std::span<const u8>(
                reinterpret_cast<const u8*>(CookedSubmeshes.data()),
                CookedSubmeshes.size() * sizeof(asset::SubmeshBinaryDescription)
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
                    MorphTargetTable.size() * sizeof(asset::MorphTargetBinaryDescription)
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
    if (!MaterialJsonString.empty()) {
        Chunks.push_back(
            asset::AssetChunkWriteInput{
                .ChunkId = asset::ChunkMaterialRefTable,
                .Payload = std::span<const u8>(
                    reinterpret_cast<const u8*>(MaterialJsonString.data()),
                    MaterialJsonString.size()
                ),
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
        return core::Fail(core::ErrorCode::Internal, "SerializeAssetContainer failed for mesh");
    }

    return Result;
}

core::Result<CookedMaterial> CookMaterialData(const asset::MaterialAssetData& Material, const core::Uuid& SourceHash) {
    CookedMaterial Result{};

    core::Json MetaJson{
        {"source_name", Material.SourceName},
        {"albedo_path", Material.AlbedoTexturePath},
        {"normal_path", Material.NormalTexturePath},
        {"orm_path", Material.OrmTexturePath},
        {"emissive_path", Material.EmissiveTexturePath},
        {"custom_path", Material.CustomTexturePath},
        {"ramp_path", Material.RampTexturePath},
        {"face_sdf_path", Material.FaceSdfTexturePath},
        {"matcap_path", Material.MatCapTexturePath},
        {"detail_normal_path", Material.DetailNormalTexturePath},
    };
    const std::string MetaText = core::ToCompactJsonText(MetaJson);

    const std::array<asset::AssetChunkWriteInput, 2> Chunks = {{
        {
            .ChunkId = asset::ChunkMaterialHeader,
            .Payload = std::span<const u8>(
                reinterpret_cast<const u8*>(&Material.Description),
                sizeof(asset::MaterialBinaryDescription)
            ),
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
        return core::Fail(core::ErrorCode::Internal, "SerializeAssetContainer failed for material");
    }

    return Result;
}

core::Result<CookedSkeleton> CookSkeletonData(const asset::SkeletonAssetData& Skeleton, const core::Uuid& SourceHash) {
    CookedSkeleton Result{};
    if (Skeleton.Joints.empty() || Skeleton.Joints.size() > asset::MaxSkeletonJoints) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("Skeleton must have 1..{} joints", asset::MaxSkeletonJoints)
        );
    }

    asset::SkeletonHeaderBinaryDescription Hdr{};
    Hdr.JointCount = static_cast<u32>(Skeleton.Joints.size());
    Hdr.RootJointIndex = std::min(Skeleton.RootJointIndex, Hdr.JointCount - 1u);

    std::vector<asset::SkeletonJointBinaryDescription> JointBins(Hdr.JointCount);
    std::string NameBlob;

    for (u32 Index = 0; Index < Hdr.JointCount; ++Index) {
        const asset::SkeletonJointDescription& Source = Skeleton.Joints[Index];
        asset::SkeletonJointBinaryDescription& Destination = JointBins[Index];
        Destination.ParentIndex = Source.ParentIndex;
        Destination.NameOffset = static_cast<u32>(NameBlob.size());
        Destination.NameLength = static_cast<u32>(Source.Name.size());
        NameBlob.append(Source.Name);

        Destination.BindTranslation = {Source.BindTranslation.x, Source.BindTranslation.y, Source.BindTranslation.z};
        Destination.BindRotationXyzw =
            {Source.BindRotation.x, Source.BindRotation.y, Source.BindRotation.z, Source.BindRotation.w};
        Destination.BindScale = {Source.BindScale.x, Source.BindScale.y, Source.BindScale.z};
        for (usize Column = 0; Column < 4u; ++Column) {
            for (usize Row = 0; Row < 4u; ++Row) {
                Destination.InverseBindColumnMajor[Column * 4u + Row] =
                    Source.InverseBindMatrix[static_cast<i32>(Column)][static_cast<i32>(Row)];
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
                JointBins.size() * sizeof(asset::SkeletonJointBinaryDescription)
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
    const std::string RigText = Skeleton.MmdRig.IsEmpty() ? std::string{} : asset::MmdRigToJsonText(Skeleton.MmdRig);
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
        return core::Fail(core::ErrorCode::Internal, "SerializeAssetContainer failed for skeleton");
    }
    return Result;
}

core::Result<CookedAnimation> CookAnimationData(
    const asset::AnimationAssetData& Animation,
    const core::Uuid& SourceHash
) {
    CookedAnimation Result{};
    if (Animation.Channels.empty() || Animation.KeyframeTimes.empty() || Animation.KeyframeValues.empty()) {
        return core::Fail(core::ErrorCode::InvalidData, "Animation clip has empty channels or keyframes");
    }

    asset::AnimationHeaderBinaryDescription Hdr{};
    Hdr.DurationSec = std::max(0.0f, Animation.DurationSec);
    Hdr.ChannelCount = static_cast<u32>(Animation.Channels.size());
    Hdr.TotalTimeFloatCount = static_cast<u32>(Animation.KeyframeTimes.size());
    Hdr.TotalValueFloatCount = static_cast<u32>(Animation.KeyframeValues.size());

    core::Json MetaJson{{"clip_name", Animation.ClipName}};
    if (!Animation.SourceAvatarPath.empty()) {
        MetaJson["source_avatar"] = Animation.SourceAvatarPath;
    }
    if (Animation.SourceHipsHeightM > 0.0f) {
        MetaJson["source_hips_height_m"] = Animation.SourceHipsHeightM;
    }
    const std::string MetaText = core::ToCompactJsonText(MetaJson);

    std::string NamesText;
    if (!Animation.ChannelTargetNames.empty()) {
        const core::Json NamesArray = Animation.ChannelTargetNames;
        NamesText = core::ToCompactJsonText(NamesArray);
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
                Animation.Channels.size() * sizeof(asset::AnimationChannelBinaryDescription)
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
        return core::Fail(core::ErrorCode::Internal, "SerializeAssetContainer failed for animation");
    }
    return Result;
}

namespace {

// A model whose VRM or morph metadata has a wrong type still cooks, without that metadata.
VrmExtractedMetadata ReadVrmMetadataOrWarn(const core::Json& RawGltfJson) {
    core::Result<VrmExtractedMetadata> Meta = ExtractVrmAndMorphMetadata(RawGltfJson);
    if (!Meta) {
        PLANA_LOG_WARN(Cooker, "VRM and morph metadata skipped: {}", Meta.error().Message);
        return {};
    }
    return std::move(Meta).value();
}

// glTF node transform (TRS or matrix) as one local bind matrix.
core::Mat4 ExtractNodeLocalMatrix(const fastgltf::Node& Node) {
    if (const auto* Trs = std::get_if<fastgltf::TRS>(&Node.transform)) {
        const core::Vec3 T{Trs->translation[0], Trs->translation[1], Trs->translation[2]};
        const core::Quat RawQ{Trs->rotation[3], Trs->rotation[0], Trs->rotation[1], Trs->rotation[2]};
        const f32 QLengthSquared = glm::dot(RawQ, RawQ);
        const core::Quat R = (QLengthSquared > 1e-8f) ? glm::normalize(RawQ) : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
        const core::Vec3 S{Trs->scale[0], Trs->scale[1], Trs->scale[2]};
        return glm::translate(core::Mat4{1.0f}, T) * glm::mat4_cast(R) * glm::scale(core::Mat4{1.0f}, S);
    }
    if (const auto* RawMatrix = std::get_if<fastgltf::math::fmat4x4>(&Node.transform)) {
        core::Mat4 Out{1.0f};
        for (usize Column = 0; Column < 4u; ++Column) {
            for (usize Row = 0; Row < 4u; ++Row) {
                Out[static_cast<i32>(Column)][static_cast<i32>(Row)] = (*RawMatrix)[Column][Row];
            }
        }
        return Out;
    }
    return core::Mat4{1.0f};
}

// Splits an affine matrix into translation, rotation and (possibly mirrored on X) scale.
void DecomposeTrs(const core::Mat4& Matrix, core::Vec3& OutT, core::Quat& OutR, core::Vec3& OutS) {
    OutT = core::Vec3{Matrix[3]};
    core::Vec3 Column0{Matrix[0]};
    const core::Vec3 Column1{Matrix[1]};
    const core::Vec3 Column2{Matrix[2]};
    f32 Sx = glm::length(Column0);
    const f32 Sy = glm::length(Column1);
    const f32 Sz = glm::length(Column2);
    if (Sx <= 1e-6f || Sy <= 1e-6f || Sz <= 1e-6f) {
        OutR = core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
        OutS = core::Vec3{1.0f, 1.0f, 1.0f};
        return;
    }
    core::Mat3 Rotation3{Column0 / Sx, Column1 / Sy, Column2 / Sz};
    if (glm::determinant(Rotation3) < 0.0f) {
        Sx = -Sx;
        Rotation3[0] = -Rotation3[0];
    }
    OutS = core::Vec3{Sx, Sy, Sz};
    OutR = glm::normalize(glm::quat_cast(Rotation3));
}

// Index of Name in AnimationData.ChannelTargetNames (added when missing); 0xFFFF when empty or full.
u16 RegisterTargetName(asset::AnimationAssetData& AnimationData, std::string_view Name) {
    if (Name.empty()) {
        return 0xFFFFu;
    }
    for (usize Index = 0; Index < AnimationData.ChannelTargetNames.size(); ++Index) {
        if (AnimationData.ChannelTargetNames[Index] == Name) {
            return static_cast<u16>(Index);
        }
    }
    if (AnimationData.ChannelTargetNames.size() >= 65534u) {
        return 0xFFFFu;
    }
    const auto Assigned = static_cast<u16>(AnimationData.ChannelTargetNames.size());
    AnimationData.ChannelTargetNames.emplace_back(Name);
    return Assigned;
}

// Morph deltas of one triangle primitive, target-major, before they are packed per mesh.
struct PendingPrimitiveMorph {
    usize VertexCount = 0;
    std::vector<asset::MorphDeltaVertexBinary> TargetMajorDeltas;
};

// One CookGltfFile call. The stages run in Run() order and share the state below; each returns false to stop
// the cook (with Failure set when the stage reports an error).
class GltfCookJob {
public:
    GltfCookJob(
        const fastgltf::Asset& InGltf,
        core::Json InRawGltfJson,
        std::filesystem::path InGltfPath,
        std::filesystem::path InBaseDirectory,
        std::filesystem::path InOutputDirectory,
        const GltfCookOptions& InOptions,
        GltfCookSummary& OutSummary
    );

    bool Run();
    // Why Run() returned false.
    [[nodiscard]] core::Error TakeFailure() {
        return std::move(Failure);
    }

private:
    // Node hierarchy, bind matrices and the unified character skeleton: multi-skin models (e.g. VRoid / VRM 1.0 /
    // Mixamo) remap into one skeleton, and +Z facing models (glTF, VRM 1.0) turn to the engine's -Z forward.
    bool AnalyzeNodesAndSkins();
    bool SaveCookedContainer(
        const std::string& LogicalKey,
        asset::AssetKind Kind,
        const core::Uuid& ContentHash,
        std::span<const u8> ContainerBytes
    );
    // Decodes a glTF texture's image on first use and caches the RGBA8 pixels.
    const DecodedImageRgba* GetDecodedGltfTextureImage(usize GltfTextureIndex);
    bool CookSingleTextureSlot(
        usize GltfTextureIndex,
        TextureSemantic Semantic,
        std::string_view RoleSuffix,
        std::string& OutLogicalPath,
        core::Uuid& OutHash
    );
    // Optional `<model>.cook.json` sidecar: per-material Toon role / texture overrides (FaceSdf, Ramp, MatCap)
    // and outline options that plain glTF / VRM cannot express.
    bool LoadCookSidecar();
    bool CookSidecarTexture(
        const std::string& RelativeFile,
        TextureSemantic Semantic,
        std::string& OutLogicalPath,
        std::array<u64, 2>& OutHash
    );
    // A rule applies to materials whose name contains "match" (case-insensitive, "*" = all) or equals "name"
    // exactly (case-insensitive; what material_inspect reports as source_name). Look fields use the shared
    // asset::ApplyMaterialRuleFields vocabulary; texture keys are cooked here.
    void ApplySidecarMaterialOverrides(std::string_view MaterialName, asset::MaterialAssetData& MaterialData);

    // Step 1: every glTF material (+ a default material when there are none).
    bool CookMaterials();
    bool CookMaterial(usize MaterialIndex);
    const std::string& EnsureDefaultMaterialPath();

    // Step 2: every glTF mesh (keeping optional COLOR_0, TEXCOORD_1, JOINTS_0/WEIGHTS_0 and morph targets).
    bool CookMeshes();
    bool CookMesh(usize MeshIndex);
    // Appends one triangle primitive to MeshIn; returns false to stop the cook.
    bool AppendPrimitive(
        const fastgltf::Primitive& Primitive,
        bool UseExtraStream,
        bool AnyHasSkin,
        usize MaxMorphTargets,
        i32 EffectiveSkinIndex,
        RawMeshCookInput& MeshIn,
        std::vector<PendingPrimitiveMorph>& PrimitiveMorphChunks,
        bool& MeshUsesToonMaterial
    );
    void ReadPrimitiveAttributes(
        const fastgltf::Primitive& Primitive,
        const fastgltf::Accessor& PositionAccessor,
        bool UseExtraStream,
        std::vector<asset::PbrStaticVertex>& PrimitiveVertices,
        std::vector<asset::ExtraMeshVertex>& PrimitiveExtra,
        bool& HasNormals,
        bool& HasTangents
    ) const;
    void ReadPrimitiveSkin(
        const fastgltf::Primitive& Primitive,
        const fastgltf::Accessor& PositionAccessor,
        i32 EffectiveSkinIndex,
        std::vector<asset::SkinnedVertexBinary>& PrimitiveSkin
    ) const;
    void ReadPrimitiveMorphs(
        const fastgltf::Primitive& Primitive,
        const fastgltf::Accessor& PositionAccessor,
        usize MaxMorphTargets,
        std::vector<PendingPrimitiveMorph>& PrimitiveMorphChunks
    ) const;

    // Step 3: unified character skeleton, humanoid avatar (.avatar.json) and animations.
    bool CookSkeletonAndAvatar();
    bool CookAnimations();
    bool CookAnimation(usize AnimationIndex, std::unordered_map<std::string, u32>& UsedClipIds);
    void AppendAnimationChannel(
        const fastgltf::Animation& SourceAnimation,
        const fastgltf::AnimationChannel& SourceChannel,
        asset::AnimationAssetData& AnimationData
    );
    // Morph target weights channel (AnimationPath::Weights).
    void AppendMorphWeightChannel(
        usize TargetNode,
        const fastgltf::AnimationSampler& SourceSampler,
        const fastgltf::Accessor& TimeAccessor,
        const fastgltf::Accessor& OutAccessor,
        bool IsCubic,
        asset::AnimationAssetData& AnimationData
    );

    // Step 4: scene hierarchy -> CookedModelEntry prefab metadata (with cycle guard), then the manifest.
    void BuildModelPrefab();
    bool WriteModelEntryAndManifest();

    const fastgltf::Asset& Gltf;
    const core::Json RawGltfJson;
    const VrmExtractedMetadata VrmMeta;
    const std::filesystem::path GltfPath;
    const std::filesystem::path BaseDirectory;
    const std::filesystem::path OutputDirectory;
    const GltfCookOptions& Options;
    GltfCookSummary& Summary;
    core::Error Failure;
    const std::string Stem;
    const std::string Prefix;

    // AnalyzeNodesAndSkins
    std::vector<i32> NodeParentIndices;
    std::vector<std::string> NodeNames;
    std::vector<core::Mat4> NodeLocalBindMatrices;
    std::vector<i32> NodeToMeshIndex;
    std::vector<i32> MeshToSkinIndex;
    std::vector<core::Mat4> NodeGlobalBindMatrices;
    bool TurnedToEngineForward = false;
    core::Mat4 CoordinateFix{1.0f};
    std::vector<usize> UnifiedJointNodes;
    std::unordered_map<usize, u32> UnifiedNodeToJointIndex;
    std::unordered_map<usize, core::Mat4> NodeRawInverseBind;
    std::vector<std::vector<u16>> SkinJointRemap;

    // Existing manifest, loaded for deterministic merging & incremental skip check.
    std::filesystem::path ManifestFile;
    core::Json ManifestJson;

    std::unordered_map<usize, DecodedImageRgba> DecodedImages;
    std::map<std::pair<usize, u8>, std::pair<std::string, core::Uuid>> CookedTextureCache;
    CookSidecar Sidecar;
    std::map<std::pair<std::string, u8>, std::pair<std::string, core::Uuid>> CookedSidecarTextureCache;

    // Step 1
    std::vector<std::string> MaterialResultPaths;
    std::vector<bool> MaterialResultIsToon;
    std::string DefaultMaterialPath;

    // Step 2
    std::vector<std::string> CookedMeshPaths;
    std::vector<std::vector<std::string>> CookedMeshMorphNames;

    // Step 3
    std::vector<std::string> CookedSkinPaths;
    std::unordered_map<usize, core::Mat4> RootJointAncestorPrefix;
    asset::HumanoidAvatarData CookedAvatar{};
    bool HasCookedAvatar = false;
};

GltfCookJob::GltfCookJob(
    const fastgltf::Asset& InGltf,
    core::Json InRawGltfJson,
    std::filesystem::path InGltfPath,
    std::filesystem::path InBaseDirectory,
    std::filesystem::path InOutputDirectory,
    const GltfCookOptions& InOptions,
    GltfCookSummary& OutSummary
)
    : Gltf(InGltf)
    , RawGltfJson(std::move(InRawGltfJson))
    , VrmMeta(ReadVrmMetadataOrWarn(RawGltfJson))
    , GltfPath(std::move(InGltfPath))
    , BaseDirectory(std::move(InBaseDirectory))
    , OutputDirectory(std::move(InOutputDirectory))
    , Options(InOptions)
    , Summary(OutSummary)
    , Stem(PathToUtf8(GltfPath.stem()))
    , Prefix(ResolveModelPrefix(Options.LogicalPrefix, GltfPath)) {}

bool GltfCookJob::Run() {
    if (!AnalyzeNodesAndSkins()) {
        return false;
    }
    ManifestFile = ManifestPathIn(OutputDirectory);
    Summary.ManifestPath = PathToUtf8(ManifestFile);
    ManifestJson = LoadManifest(ManifestFile);
    if (!LoadCookSidecar() || !CookMaterials() || !CookMeshes() || !CookSkeletonAndAvatar() || !CookAnimations()) {
        return false;
    }
    BuildModelPrefab();
    return WriteModelEntryAndManifest();
}

bool GltfCookJob::AnalyzeNodesAndSkins() {
    NodeParentIndices.assign(Gltf.nodes.size(), -1);
    NodeNames.assign(Gltf.nodes.size(), std::string{});
    NodeLocalBindMatrices.assign(Gltf.nodes.size(), core::Mat4{1.0f});
    NodeToMeshIndex.assign(Gltf.nodes.size(), -1);
    MeshToSkinIndex.assign(Gltf.meshes.size(), -1);

    for (usize NodeIndex = 0; NodeIndex < Gltf.nodes.size(); ++NodeIndex) {
        const fastgltf::Node& Node = Gltf.nodes[NodeIndex];
        NodeNames[NodeIndex] = Node.name.empty() ? std::format("node_{}", NodeIndex) : Node.name;
        NodeLocalBindMatrices[NodeIndex] = ExtractNodeLocalMatrix(Node);
        if (Node.meshIndex.has_value() && *Node.meshIndex < Gltf.meshes.size()) {
            NodeToMeshIndex[NodeIndex] = static_cast<i32>(*Node.meshIndex);
            if (Node.skinIndex.has_value() && *Node.skinIndex < Gltf.skins.size()) {
                MeshToSkinIndex[*Node.meshIndex] = static_cast<i32>(*Node.skinIndex);
            }
        }
        for (usize ChildIndex : Node.children) {
            if (ChildIndex < NodeParentIndices.size()) {
                NodeParentIndices[ChildIndex] = static_cast<i32>(NodeIndex);
            }
        }
    }

    NodeGlobalBindMatrices.assign(Gltf.nodes.size(), core::Mat4{1.0f});
    {
        std::vector<u8> EvaluationState(Gltf.nodes.size(), 0u);
        auto EvaluateGlobal = [&](auto&& Self, usize Index) -> void {
            if (EvaluationState[Index] == 2u) {
                return;
            }
            if (EvaluationState[Index] == 1u) {
                EvaluationState[Index] = 2u;
                return;
            }
            EvaluationState[Index] = 1u;
            const i32 PIndex = NodeParentIndices[Index];
            if (PIndex >= 0 && std::cmp_less(PIndex, Gltf.nodes.size())) {
                Self(Self, static_cast<usize>(PIndex));
                NodeGlobalBindMatrices[Index] =
                    NodeGlobalBindMatrices[static_cast<usize>(PIndex)] * NodeLocalBindMatrices[Index];
            } else {
                NodeGlobalBindMatrices[Index] = NodeLocalBindMatrices[Index];
            }
            EvaluationState[Index] = 2u;
        };
        for (usize Index = 0; Index < Gltf.nodes.size(); ++Index) {
            EvaluateGlobal(EvaluateGlobal, Index);
        }
    }

    // glTF models face +Z; only humanoids found facing -Z (VRM 0.x, some Mixamo exports) already face the engine's
    // forward (AGENTS.md rule `axis-convention`).
    TurnedToEngineForward = Gltf.skins.empty() || !HumanoidFacesNegativeZ(VrmMeta, NodeNames, NodeGlobalBindMatrices);
    CoordinateFix = TurnedToEngineForward ? conventions::TurnToEngineForwardMatrix() : core::Mat4{1.0f};

    SkinJointRemap.assign(Gltf.skins.size(), std::vector<u16>{});

    if (!Gltf.skins.empty()) {
        std::vector<std::vector<usize>> SkinJoints;
        SkinJoints.reserve(Gltf.skins.size());
        for (const fastgltf::Skin& SourceSkin : Gltf.skins) {
            SkinJoints.emplace_back(SourceSkin.joints.begin(), SourceSkin.joints.end());
            std::vector<core::Mat4> SkinInverseBindMatrices(SourceSkin.joints.size(), core::Mat4{1.0f});
            bool HasExplicitInverseBindMatrix = false;
            if (SourceSkin.inverseBindMatrices.has_value() && *SourceSkin.inverseBindMatrices < Gltf.accessors.size()) {
                const fastgltf::Accessor& InverseBindMatrixAccessor = Gltf.accessors[*SourceSkin.inverseBindMatrices];
                if (InverseBindMatrixAccessor.count == SourceSkin.joints.size() &&
                    InverseBindMatrixAccessor.type == fastgltf::AccessorType::Mat4) {
                    HasExplicitInverseBindMatrix = true;
                    fastgltf::iterateAccessorWithIndex<glm::mat4>(
                        Gltf,
                        InverseBindMatrixAccessor,
                        [&](glm::mat4 Value, std::size_t JIndex) {
                            SkinInverseBindMatrices[JIndex] = Value;
                        }
                    );
                }
            }
            for (usize JIndex = 0; JIndex < SourceSkin.joints.size(); ++JIndex) {
                const usize NodeIndex = SourceSkin.joints[JIndex];
                if (NodeIndex < Gltf.nodes.size() && !NodeRawInverseBind.contains(NodeIndex)) {
                    NodeRawInverseBind[NodeIndex] = HasExplicitInverseBindMatrix
                        ? SkinInverseBindMatrices[JIndex]
                        : glm::inverse(NodeGlobalBindMatrices[NodeIndex]);
                }
            }
        }

        // Shared with the VMD cooker, which targets joints by index in this order.
        SkeletonJointOrder Order = BuildSkeletonJointOrder(
            {.NodeParents = NodeParentIndices,
             .SkinJoints = SkinJoints,
             .ExtraJointNodes = VrmMeta.ExplicitBoneNodeIndices}
        );
        if (std::string LimitError = SkeletonJointLimitError(Order); !LimitError.empty()) {
            Failure =
                core::Error{.Code = core::ErrorCode::Unsupported, .Message = PathToUtf8(GltfPath) + ": " + LimitError};
            return false;
        }
        // VRM humanoid bones and in-between nodes have no skin inverse bind; they invert their bind pose.
        for (usize NodeIndex = 0; NodeIndex < Order.IsJointNode.size(); ++NodeIndex) {
            if (Order.IsJointNode[NodeIndex] != 0u && !NodeRawInverseBind.contains(NodeIndex)) {
                NodeRawInverseBind[NodeIndex] = glm::inverse(NodeGlobalBindMatrices[NodeIndex]);
            }
        }
        UnifiedJointNodes = std::move(Order.JointNodes);
        UnifiedNodeToJointIndex = std::move(Order.JointOfNode);

        for (usize SkinIndex = 0; SkinIndex < Gltf.skins.size(); ++SkinIndex) {
            const fastgltf::Skin& SourceSkin = Gltf.skins[SkinIndex];
            SkinJointRemap[SkinIndex].resize(SourceSkin.joints.size(), 0u);
            for (usize JIndex = 0; JIndex < SourceSkin.joints.size(); ++JIndex) {
                if (const auto Found = UnifiedNodeToJointIndex.find(SourceSkin.joints[JIndex]);
                    Found != UnifiedNodeToJointIndex.end()) {
                    SkinJointRemap[SkinIndex][JIndex] = static_cast<u16>(Found->second);
                }
            }
        }
    }
    return true;
}

bool GltfCookJob::SaveCookedContainer(
    const std::string& LogicalKey,
    asset::AssetKind Kind,
    const core::Uuid& ContentHash,
    std::span<const u8> ContainerBytes
) {
    const CookedFileWrite Write = WriteCookedFile(OutputDirectory, ContentHash, ContainerBytes, Options.ForceRecook);
    if (Write == CookedFileWrite::Failed) {
        Failure = core::Error{
            .Code = core::ErrorCode::IoFailed,
            .Message = "Failed writing cooked file: " + (OutputDirectory / CookedFileName(ContentHash)).generic_string()
        };
        return false;
    }
    const bool Skipped = (Write == CookedFileWrite::SkippedUpToDate);
    if (Skipped) {
        ++Summary.SkippedUpToDateCount;
    }

    Summary.Artifacts.push_back(
        CookedArtifactRecord{
            .LogicalKey = LogicalKey,
            .CookedRelativePath = "cooked/" + CookedFileName(ContentHash),
            .ContentHash = ContentHash,
            .Kind = Kind,
            .SkippedUpToDate = Skipped,
        }
    );

    ManifestJson["assets"][LogicalKey] = ManifestAssetEntry(ContentHash, Kind);
    return true;
}

const DecodedImageRgba* GltfCookJob::GetDecodedGltfTextureImage(usize GltfTextureIndex) {
    if (GltfTextureIndex >= Gltf.textures.size() || !Gltf.textures[GltfTextureIndex].imageIndex.has_value()) {
        return nullptr;
    }
    const usize ImageIndex = *Gltf.textures[GltfTextureIndex].imageIndex;
    if (const auto Found = DecodedImages.find(ImageIndex); Found != DecodedImages.end()) {
        return &Found->second;
    }
    std::vector<u8> Encoded;
    if (!ExtractEncodedImageBytes(Gltf, ImageIndex, BaseDirectory, Encoded)) {
        return nullptr;
    }
    core::Result<DecodedImageRgba> Decoded = DecodeImageBytes(Encoded);
    if (!Decoded) {
        return nullptr;
    }
    auto [InsertedIt, Inserted] = DecodedImages.emplace(ImageIndex, std::move(Decoded).value());
    (void)Inserted;
    return &InsertedIt->second;
}

bool GltfCookJob::CookSingleTextureSlot(
    usize GltfTextureIndex,
    TextureSemantic Semantic,
    std::string_view RoleSuffix,
    std::string& OutLogicalPath,
    core::Uuid& OutHash
) {
    const auto Key = std::make_pair(GltfTextureIndex, static_cast<u8>(Semantic));
    if (const auto Found = CookedTextureCache.find(Key); Found != CookedTextureCache.end()) {
        OutLogicalPath = Found->second.first;
        OutHash = Found->second.second;
        return true;
    }

    const DecodedImageRgba* Decoded = GetDecodedGltfTextureImage(GltfTextureIndex);
    if (Decoded == nullptr) {
        return false;
    }

    const std::string LogicalTexture = std::format("{}/tex_{}_{}", Prefix, GltfTextureIndex, RoleSuffix);
    const core::Uuid SourceHash = core::Uuid::FromName(LogicalTexture);
    const core::Result<CookedTexture> TextureResult =
        CookDecodedTexture(*Decoded, Semantic, SourceHash, Options.GenerateMipmaps);
    if (!TextureResult) {
        return false;
    }
    if (!SaveCookedContainer(
            LogicalTexture,
            asset::AssetKind::Texture,
            TextureResult->ContentHash,
            TextureResult->ContainerBytes
        )) {
        return false;
    }
    ++Summary.TexturesCooked;
    CookedTextureCache[Key] = {LogicalTexture, TextureResult->ContentHash};
    OutLogicalPath = LogicalTexture;
    OutHash = TextureResult->ContentHash;
    return true;
}

bool GltfCookJob::LoadCookSidecar() {
    std::filesystem::path SidecarPath = GltfPath;
    SidecarPath.replace_extension(".cook.json");
    std::error_code Ec;
    if (!std::filesystem::exists(SidecarPath, Ec)) {
        return true;
    }
    std::ifstream SidecarFile(SidecarPath, std::ios::binary);
    const std::string Text{std::istreambuf_iterator<char>(SidecarFile), std::istreambuf_iterator<char>()};
    core::Result<CookSidecar> Parsed = ParseCookSidecar(Text);
    if (!Parsed) {
        Failure = std::move(Parsed).error().WithContext(
            std::format("Invalid cook sidecar '{}'", SidecarPath.generic_string())
        );
        return false;
    }
    Sidecar = std::move(Parsed).value();
    return true;
}

bool GltfCookJob::CookSidecarTexture(
    const std::string& RelativeFile,
    TextureSemantic Semantic,
    std::string& OutLogicalPath,
    std::array<u64, 2>& OutHash
) {
    const auto Key = std::make_pair(RelativeFile, static_cast<u8>(Semantic));
    if (const auto Found = CookedSidecarTextureCache.find(Key); Found != CookedSidecarTextureCache.end()) {
        OutLogicalPath = Found->second.first;
        OutHash = {Found->second.second.High, Found->second.second.Low};
        return true;
    }
    const std::filesystem::path PhysicalFile = BaseDirectory / std::filesystem::path(RelativeFile);
    const core::Result<DecodedImageRgba> Decoded = DecodeImageFile(PhysicalFile.generic_string());
    if (!Decoded) {
        PLANA_LOG_WARN(Cooker, "Sidecar texture '{}' failed to decode: {}", RelativeFile, Decoded.error().Message);
        return false;
    }
    std::string Sanitized = std::filesystem::path(RelativeFile).stem().generic_string();
    for (char& Ch : Sanitized) {
        if (std::isalnum(static_cast<u8>(Ch)) == 0) {
            Ch = '_';
        }
    }
    const std::string LogicalTexture = std::format("{}/tex_side_{}_{}", Prefix, Sanitized, static_cast<u32>(Semantic));
    // LUT-style textures (ramps, SDF thresholds, MatCaps) are sampled at mip 0 only; a detail normal map tiles
    // over the surface and needs mips like any material texture.
    const bool GenerateMips = Options.GenerateMipmaps && Semantic == TextureSemantic::NormalMapLinear;
    const core::Result<CookedTexture> TextureResult =
        CookDecodedTexture(*Decoded, Semantic, core::Uuid::FromName(LogicalTexture), GenerateMips);
    if (!TextureResult ||
        !SaveCookedContainer(
            LogicalTexture,
            asset::AssetKind::Texture,
            TextureResult->ContentHash,
            TextureResult->ContainerBytes
        )) {
        return false;
    }
    ++Summary.TexturesCooked;
    CookedSidecarTextureCache[Key] = {LogicalTexture, TextureResult->ContentHash};
    OutLogicalPath = LogicalTexture;
    OutHash = {TextureResult->ContentHash.High, TextureResult->ContentHash.Low};
    return true;
}

void GltfCookJob::ApplySidecarMaterialOverrides(std::string_view MaterialName, asset::MaterialAssetData& MaterialData) {
    const std::string LowerName = ToLowerAscii(MaterialName);
    for (const CookSidecarMaterialRule& Rule : Sidecar.Materials) {
        if (Rule.Name.has_value()) {
            if (ToLowerAscii(*Rule.Name) != LowerName) {
                continue;
            }
        } else {
            const std::string Match = ToLowerAscii(Rule.Match);
            if (Match != "*" && LowerName.find(Match) == std::string::npos) {
                continue;
            }
        }
        core::Result<asset::MaterialBinaryDescription> Patched =
            asset::ApplyMaterialRuleFields(Rule.LookFields, MaterialData.Description);
        if (!Patched) {
            PLANA_LOG_WARN(Cooker, "Sidecar rule for material '{}' skipped: {}", MaterialName, Patched.error().Message);
            continue;
        }
        MaterialData.Description = *Patched;
        if (!Rule.FaceSdf.empty()) {
            (void)CookSidecarTexture(
                Rule.FaceSdf,
                TextureSemantic::LinearData,
                MaterialData.FaceSdfTexturePath,
                MaterialData.Description.FaceSdfTextureHash
            );
        }
        if (!Rule.Ramp.empty()) {
            (void)CookSidecarTexture(
                Rule.Ramp,
                TextureSemantic::BaseColorSrgb,
                MaterialData.RampTexturePath,
                MaterialData.Description.RampTextureHash
            );
        }
        if (!Rule.MatCap.empty()) {
            (void)CookSidecarTexture(
                Rule.MatCap,
                TextureSemantic::BaseColorSrgb,
                MaterialData.MatCapTexturePath,
                MaterialData.Description.MatCapTextureHash
            );
        }
        if (!Rule.DetailNormal.empty()) {
            (void)CookSidecarTexture(
                Rule.DetailNormal,
                TextureSemantic::NormalMapLinear,
                MaterialData.DetailNormalTexturePath,
                MaterialData.Description.DetailNormalTextureHash
            );
        }
    }
}

bool GltfCookJob::CookMaterials() {
    MaterialResultPaths.reserve(std::max<usize>(1u, Gltf.materials.size()));
    for (usize MaterialIndex = 0; MaterialIndex < Gltf.materials.size(); ++MaterialIndex) {
        if (!CookMaterial(MaterialIndex)) {
            return false;
        }
    }
    if (MaterialResultPaths.empty()) {
        const std::string& FallbackMaterial = EnsureDefaultMaterialPath();
        if (FallbackMaterial.empty()) {
            return false;
        }
        MaterialResultPaths.push_back(FallbackMaterial);
    }
    return true;
}

bool GltfCookJob::CookMaterial(usize MaterialIndex) {
    const fastgltf::Material& SourceMaterial = Gltf.materials[MaterialIndex];
    asset::MaterialAssetData MaterialData{};
    MaterialData.LogicalPath = std::format("{}/mat_{}", Prefix, MaterialIndex);

    MaterialData.Description.BaseColorFactor = {
        SourceMaterial.pbrData.baseColorFactor[0],
        SourceMaterial.pbrData.baseColorFactor[1],
        SourceMaterial.pbrData.baseColorFactor[2],
        SourceMaterial.pbrData.baseColorFactor[3],
    };
    MaterialData.Description.MetallicFactor = SourceMaterial.pbrData.metallicFactor;
    MaterialData.Description.RoughnessFactor = SourceMaterial.pbrData.roughnessFactor;
    MaterialData.Description.EmissiveFactor = {
        SourceMaterial.emissiveFactor[0] * SourceMaterial.emissiveStrength,
        SourceMaterial.emissiveFactor[1] * SourceMaterial.emissiveStrength,
        SourceMaterial.emissiveFactor[2] * SourceMaterial.emissiveStrength,
    };
    MaterialData.Description.AlphaCutoff = SourceMaterial.alphaCutoff;
    MaterialData.Description.DoubleSided = SourceMaterial.doubleSided ? 1u : 0u;
    MaterialData.Description.ShadingModel =
        SourceMaterial.unlit ? asset::ShadingModelId::Unlit : asset::ShadingModelId::LitPbr;
    MaterialData.Description.Ior = SourceMaterial.ior;
    if (SourceMaterial.specular.has_value()) {
        MaterialData.Description.SpecularFactor = SourceMaterial.specular->specularFactor;
        MaterialData.Description.SpecularColorFactor = {
            SourceMaterial.specular->specularColorFactor[0],
            SourceMaterial.specular->specularColorFactor[1],
            SourceMaterial.specular->specularColorFactor[2],
        };
    }
    if (SourceMaterial.clearcoat.has_value()) {
        MaterialData.Description.ClearcoatFactor = SourceMaterial.clearcoat->clearcoatFactor;
        MaterialData.Description.ClearcoatRoughnessFactor = SourceMaterial.clearcoat->clearcoatRoughnessFactor;
    }

    switch (SourceMaterial.alphaMode) {
        case fastgltf::AlphaMode::Mask:
            MaterialData.Description.AlphaMode = asset::MaterialAlphaMode::Mask;
            break;
        case fastgltf::AlphaMode::Blend:
            MaterialData.Description.AlphaMode = asset::MaterialAlphaMode::Blend;
            break;
        case fastgltf::AlphaMode::Opaque:
        default:
            MaterialData.Description.AlphaMode = asset::MaterialAlphaMode::Opaque;
            break;
    }

    if (MaterialIndex < VrmMeta.MaterialHints.size()) {
        const VrmMaterialHint& Hint = VrmMeta.MaterialHints[MaterialIndex];
        if (Hint.IsMToon) {
            // VRMC_materials_mtoon takes precedence over fallback KHR_materials_unlit!
            MaterialData.Description.ShadingModel = asset::ShadingModelId::Toon;
            MaterialData.Description.CustomParams = Hint.CustomParams;
            if (Hint.HasShadeColor) {
                MaterialData.Description
                    .ShadeColorFactor = {Hint.ShadeColor[0], Hint.ShadeColor[1], Hint.ShadeColor[2], 1.0f};
                MaterialData.Description.ToonFlags |= asset::MaterialToonFlags::HasShadeColor;
            }
            if (Hint.ShadeMultiplyTextureIndex >= 0 &&
                std::cmp_less(Hint.ShadeMultiplyTextureIndex, Gltf.textures.size())) {
                core::Uuid ShadeTextureHash{};
                if (CookSingleTextureSlot(
                        static_cast<usize>(Hint.ShadeMultiplyTextureIndex),
                        TextureSemantic::BaseColorSrgb,
                        "shade",
                        MaterialData.CustomTexturePath,
                        ShadeTextureHash
                    )) {
                    MaterialData.Description.CustomTextureHash = {ShadeTextureHash.High, ShadeTextureHash.Low};
                }
            }
        }
        if (Hint.OverrideAlphaMode) {
            MaterialData.Description.AlphaMode = Hint.AlphaMode;
            MaterialData.Description.AlphaCutoff = Hint.AlphaCutoff;
        }
        if (Hint.OverrideDoubleSided) {
            MaterialData.Description.DoubleSided = Hint.DoubleSided ? 1u : 0u;
        }
    }

    if (SourceMaterial.pbrData.baseColorTexture.has_value()) {
        core::Uuid TextureHash{};
        if (CookSingleTextureSlot(
                SourceMaterial.pbrData.baseColorTexture->textureIndex,
                TextureSemantic::BaseColorSrgb,
                "albedo",
                MaterialData.AlbedoTexturePath,
                TextureHash
            )) {
            MaterialData.Description.AlbedoTextureHash = {TextureHash.High, TextureHash.Low};
        }
    }

    if (SourceMaterial.normalTexture.has_value()) {
        MaterialData.Description.NormalScale = SourceMaterial.normalTexture->scale;
        core::Uuid TextureHash{};
        if (CookSingleTextureSlot(
                SourceMaterial.normalTexture->textureIndex,
                TextureSemantic::NormalMapLinear,
                "normal",
                MaterialData.NormalTexturePath,
                TextureHash
            )) {
            MaterialData.Description.NormalTextureHash = {TextureHash.High, TextureHash.Low};
        }
    }

    if (SourceMaterial.emissiveTexture.has_value()) {
        core::Uuid TextureHash{};
        if (CookSingleTextureSlot(
                SourceMaterial.emissiveTexture->textureIndex,
                TextureSemantic::EmissiveSrgb,
                "emissive",
                MaterialData.EmissiveTexturePath,
                TextureHash
            )) {
            MaterialData.Description.EmissiveTextureHash = {TextureHash.High, TextureHash.Low};
        }
    }

    // Combine Occlusion + MetallicRoughness into unified linear ORM texture when either exists.
    const bool HasMr = SourceMaterial.pbrData.metallicRoughnessTexture.has_value();
    const bool HasOcclusion = static_cast<bool>(SourceMaterial.occlusionTexture);
    if (HasOcclusion) {
        MaterialData.Description.OcclusionStrength = SourceMaterial.occlusionTexture->strength;
    }
    if (HasMr || HasOcclusion) {
        const DecodedImageRgba* MrImage =
            HasMr ? GetDecodedGltfTextureImage(SourceMaterial.pbrData.metallicRoughnessTexture->textureIndex) : nullptr;
        const DecodedImageRgba* OcclusionImage =
            HasOcclusion ? GetDecodedGltfTextureImage(SourceMaterial.occlusionTexture->textureIndex) : nullptr;
        if (MrImage != nullptr || OcclusionImage != nullptr) {
            const DecodedImageRgba CombinedOrm = CombineOrmImages(OcclusionImage, MrImage);
            const std::string OrmLogical = std::format("{}/orm_mat_{}", Prefix, MaterialIndex);
            const core::Result<CookedTexture> OrmResult = CookDecodedTexture(
                CombinedOrm,
                TextureSemantic::LinearData,
                core::Uuid::FromName(OrmLogical),
                Options.GenerateMipmaps
            );
            if (OrmResult) {
                if (!SaveCookedContainer(
                        OrmLogical,
                        asset::AssetKind::Texture,
                        OrmResult->ContentHash,
                        OrmResult->ContainerBytes
                    )) {
                    return false;
                }
                ++Summary.TexturesCooked;
                MaterialData.OrmTexturePath = OrmLogical;
                MaterialData.Description.OrmTextureHash = {OrmResult->ContentHash.High, OrmResult->ContentHash.Low};
            }
        }
    }

    // Toon part role: VRM / glTF material-name inference first, then explicit sidecar overrides.
    const std::string_view SourceMaterialName(SourceMaterial.name.data(), SourceMaterial.name.size());
    MaterialData.SourceName = std::string(SourceMaterialName);
    if (MaterialData.Description.ShadingModel == asset::ShadingModelId::Toon) {
        MaterialData.Description.PartRole = InferMaterialPartRole(SourceMaterialName);
        const std::string LowerMaterialName = ToLowerAscii(SourceMaterialName);
        if (MaterialData.Description.PartRole == asset::MaterialPartRole::Eye &&
            (LowerMaterialName.find("iris") != std::string::npos ||
             LowerMaterialName.find("pupil") != std::string::npos)) {
            MaterialData.Description.ToonFlags |= asset::MaterialToonFlags::EyeParallax;
        }
    }
    ApplySidecarMaterialOverrides(SourceMaterialName, MaterialData);

    const core::Result<CookedMaterial> MaterialResult =
        CookMaterialData(MaterialData, core::Uuid::FromName(MaterialData.LogicalPath));
    if (!MaterialResult) {
        Failure = MaterialResult.error();
        return false;
    }
    if (!SaveCookedContainer(
            MaterialData.LogicalPath,
            asset::AssetKind::Material,
            MaterialResult->ContentHash,
            MaterialResult->ContainerBytes
        )) {
        return false;
    }
    ++Summary.MaterialsCooked;
    MaterialResultPaths.push_back(MaterialData.LogicalPath);
    MaterialResultIsToon.push_back(MaterialData.Description.ShadingModel == asset::ShadingModelId::Toon);
    return true;
}

const std::string& GltfCookJob::EnsureDefaultMaterialPath() {
    if (!DefaultMaterialPath.empty()) {
        return DefaultMaterialPath;
    }
    asset::MaterialAssetData DefaultMaterial{};
    DefaultMaterial.LogicalPath = Prefix + "/mat_default";
    const core::Result<CookedMaterial> MaterialResult =
        CookMaterialData(DefaultMaterial, core::Uuid::FromName(DefaultMaterial.LogicalPath));
    if (MaterialResult &&
        SaveCookedContainer(
            DefaultMaterial.LogicalPath,
            asset::AssetKind::Material,
            MaterialResult->ContentHash,
            MaterialResult->ContainerBytes
        )) {
        ++Summary.MaterialsCooked;
        DefaultMaterialPath = DefaultMaterial.LogicalPath;
    }
    return DefaultMaterialPath;
}

bool GltfCookJob::CookMeshes() {
    CookedMeshPaths.assign(Gltf.meshes.size(), std::string{});
    CookedMeshMorphNames.assign(Gltf.meshes.size(), std::vector<std::string>{});
    for (usize MeshIndex = 0; MeshIndex < Gltf.meshes.size(); ++MeshIndex) {
        if (!CookMesh(MeshIndex)) {
            return false;
        }
    }
    return true;
}

bool GltfCookJob::CookMesh(usize MeshIndex) {
    const fastgltf::Mesh& SourceMesh = Gltf.meshes[MeshIndex];
    RawMeshCookInput MeshIn{};
    bool AnyHasColor0 = false;
    bool AnyHasUv1 = false;
    bool AnyHasSkin = false;
    bool MeshUsesToonMaterial = false;
    usize MaxMorphTargets = 0;

    // First scan whether any primitive in this mesh supplies COLOR_0, TEXCOORD_1, skinning, or
    // morph targets.
    for (const fastgltf::Primitive& Primitive : SourceMesh.primitives) {
        if (Primitive.type != fastgltf::PrimitiveType::Triangles) {
            continue;
        }
        if (Primitive.findAttribute("COLOR_0") != Primitive.attributes.cend()) {
            AnyHasColor0 = true;
        }
        if (Primitive.findAttribute("TEXCOORD_1") != Primitive.attributes.cend()) {
            AnyHasUv1 = true;
        }
        if (Primitive.findAttribute("JOINTS_0") != Primitive.attributes.cend() &&
            Primitive.findAttribute("WEIGHTS_0") != Primitive.attributes.cend()) {
            AnyHasSkin = true;
        }
        MaxMorphTargets = std::max(MaxMorphTargets, Primitive.targets.size());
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
            MeshIn.VertexFlags |= asset::MeshVertexFlags::HasTextureCoordinate1;
        }
    }
    if (AnyHasSkin) {
        MeshIn.VertexFlags |= asset::MeshVertexFlags::HasSkinning;
    }
    if (MaxMorphTargets > 0u) {
        MeshIn.VertexFlags |= asset::MeshVertexFlags::HasMorphTargets;
        MeshIn.MorphTargetNames.resize(MaxMorphTargets);
        MeshIn.DefaultMorphWeights.resize(MaxMorphTargets, 0.0f);
        for (usize TIndex = 0; TIndex < MaxMorphTargets; ++TIndex) {
            if (MeshIndex < VrmMeta.MeshMorphTargetNames.size() &&
                TIndex < VrmMeta.MeshMorphTargetNames[MeshIndex].size() &&
                !VrmMeta.MeshMorphTargetNames[MeshIndex][TIndex].empty()) {
                MeshIn.MorphTargetNames[TIndex] = VrmMeta.MeshMorphTargetNames[MeshIndex][TIndex];
            } else {
                MeshIn.MorphTargetNames[TIndex] = std::format("morph_{}", TIndex);
            }
            if (MeshIndex < VrmMeta.MeshDefaultMorphWeights.size() &&
                TIndex < VrmMeta.MeshDefaultMorphWeights[MeshIndex].size()) {
                MeshIn.DefaultMorphWeights[TIndex] = VrmMeta.MeshDefaultMorphWeights[MeshIndex][TIndex];
            }
        }
        CookedMeshMorphNames[MeshIndex] = MeshIn.MorphTargetNames;
    }

    const i32 EffectiveSkinIndex = (MeshIndex < MeshToSkinIndex.size() && MeshToSkinIndex[MeshIndex] >= 0)
        ? MeshToSkinIndex[MeshIndex]
        : ((AnyHasSkin && !SkinJointRemap.empty()) ? 0 : -1);

    std::vector<PendingPrimitiveMorph> PrimitiveMorphChunks;

    for (const fastgltf::Primitive& Primitive : SourceMesh.primitives) {
        if (!AppendPrimitive(
                Primitive,
                UseExtraStream,
                AnyHasSkin,
                MaxMorphTargets,
                EffectiveSkinIndex,
                MeshIn,
                PrimitiveMorphChunks,
                MeshUsesToonMaterial
            )) {
            return false;
        }
    }

    if (MeshIn.Vertices.empty() || MeshIn.Indices.empty()) {
        return true;
    }

    // Toon meshes carry welded smoothed normals for the inverted-hull CharacterOutlinePass.
    if (MeshUsesToonMaterial || Sidecar.OutlineNormals) {
        ComputeSmoothedOutlineNormals(MeshIn);
    }

    if (MaxMorphTargets > 0u && !PrimitiveMorphChunks.empty()) {
        MeshIn.MorphDeltas.resize(MaxMorphTargets * MeshIn.Vertices.size());
        usize RunningVertexBase = 0;
        for (const PendingPrimitiveMorph& PMorph : PrimitiveMorphChunks) {
            for (usize TIndex = 0; TIndex < MaxMorphTargets; ++TIndex) {
                std::memcpy(
                    MeshIn.MorphDeltas.data() + TIndex * MeshIn.Vertices.size() + RunningVertexBase,
                    PMorph.TargetMajorDeltas.data() + TIndex * PMorph.VertexCount,
                    PMorph.VertexCount * sizeof(asset::MorphDeltaVertexBinary)
                );
            }
            RunningVertexBase += PMorph.VertexCount;
        }
    }

    const std::string LogicalMesh = CookedMeshKey(Prefix, MeshIndex);
    const core::Result<CookedMesh> MeshResult =
        CookMeshData(MeshIn, core::Uuid::FromName(LogicalMesh), Options.GenerateLods);
    if (!MeshResult) {
        Failure = MeshResult.error();
        return false;
    }
    if (!SaveCookedContainer(
            LogicalMesh,
            asset::AssetKind::Mesh,
            MeshResult->ContentHash,
            MeshResult->ContainerBytes
        )) {
        return false;
    }
    ++Summary.MeshesCooked;
    CookedMeshPaths[MeshIndex] = LogicalMesh;
    return true;
}

bool GltfCookJob::AppendPrimitive(
    const fastgltf::Primitive& Primitive,
    bool UseExtraStream,
    bool AnyHasSkin,
    usize MaxMorphTargets,
    i32 EffectiveSkinIndex,
    RawMeshCookInput& MeshIn,
    std::vector<PendingPrimitiveMorph>& PrimitiveMorphChunks,
    bool& MeshUsesToonMaterial
) {
    if (Primitive.type != fastgltf::PrimitiveType::Triangles) {
        return true;
    }
    const auto PositionAttribute = Primitive.findAttribute("POSITION");
    if (PositionAttribute == Primitive.attributes.cend() || !Primitive.indicesAccessor.has_value() ||
        PositionAttribute->accessorIndex >= Gltf.accessors.size() ||
        *Primitive.indicesAccessor >= Gltf.accessors.size()) {
        return true;
    }

    const fastgltf::Accessor& PositionAccessor = Gltf.accessors[PositionAttribute->accessorIndex];
    const fastgltf::Accessor& IndexAccessor = Gltf.accessors[*Primitive.indicesAccessor];
    if (PositionAccessor.count == 0 || PositionAccessor.type != fastgltf::AccessorType::Vec3 ||
        IndexAccessor.count < 3 || (IndexAccessor.count % 3u) != 0u ||
        IndexAccessor.type != fastgltf::AccessorType::Scalar) {
        return true;
    }

    std::vector<asset::PbrStaticVertex> PrimitiveVertices(PositionAccessor.count);
    std::vector<asset::ExtraMeshVertex> PrimitiveExtra;
    std::vector<asset::SkinnedVertexBinary> PrimitiveSkin;
    if (UseExtraStream) {
        PrimitiveExtra.resize(PositionAccessor.count);
    }
    if (AnyHasSkin) {
        PrimitiveSkin.resize(PositionAccessor.count);
    }

    fastgltf::iterateAccessorWithIndex<glm::vec3>(
        Gltf,
        PositionAccessor,
        [&](glm::vec3 Value, std::size_t VertexIndex) {
            PrimitiveVertices[VertexIndex].Position = {Value.x, Value.y, Value.z};
        }
    );

    bool HasNormals = false;
    bool HasTangents = false;
    ReadPrimitiveAttributes(
        Primitive,
        PositionAccessor,
        UseExtraStream,
        PrimitiveVertices,
        PrimitiveExtra,
        HasNormals,
        HasTangents
    );
    if (AnyHasSkin) {
        ReadPrimitiveSkin(Primitive, PositionAccessor, EffectiveSkinIndex, PrimitiveSkin);
    }

    std::vector<u32> PrimitiveIndices(IndexAccessor.count);
    fastgltf::iterateAccessorWithIndex<u32>(Gltf, IndexAccessor, [&](u32 Value, std::size_t IndexPosition) {
        PrimitiveIndices[IndexPosition] = Value;
    });

    GenerateMissingNormalsAndTangents(PrimitiveVertices, PrimitiveIndices, !HasNormals, !HasTangents);

    if (TurnedToEngineForward) {
        const auto Turn = [](auto& Xyz) noexcept {
            const core::Vec3 Turned = conventions::TurnToEngineForward(core::Vec3{Xyz[0], Xyz[1], Xyz[2]});
            Xyz[0] = Turned.x;
            Xyz[2] = Turned.z;
        };
        for (asset::PbrStaticVertex& Vertex : PrimitiveVertices) {
            Turn(Vertex.Position);
            Turn(Vertex.Normal);
            Turn(Vertex.Tangent);
        }
    }

    if (MaxMorphTargets > 0u) {
        ReadPrimitiveMorphs(Primitive, PositionAccessor, MaxMorphTargets, PrimitiveMorphChunks);
    }

    std::string MaterialPath;
    if (Primitive.materialIndex.has_value() && *Primitive.materialIndex < MaterialResultPaths.size()) {
        MaterialPath = MaterialResultPaths[*Primitive.materialIndex];
        if (*Primitive.materialIndex < MaterialResultIsToon.size() && MaterialResultIsToon[*Primitive.materialIndex]) {
            MeshUsesToonMaterial = true;
        }
    } else {
        MaterialPath = EnsureDefaultMaterialPath();
        if (MaterialPath.empty()) {
            return false;
        }
    }

    u32 LocalMaterialSlot = 0;
    const auto ExistingSlot = std::ranges::find(MeshIn.MaterialSlotPaths, MaterialPath);
    if (ExistingSlot != MeshIn.MaterialSlotPaths.end()) {
        LocalMaterialSlot = static_cast<u32>(std::distance(MeshIn.MaterialSlotPaths.begin(), ExistingSlot));
    } else {
        LocalMaterialSlot = static_cast<u32>(MeshIn.MaterialSlotPaths.size());
        MeshIn.MaterialSlotPaths.push_back(MaterialPath);
    }

    const auto BaseVertexOffset = static_cast<u32>(MeshIn.Vertices.size());
    const auto FirstIndex = static_cast<u32>(MeshIn.Indices.size());
    MeshIn.Vertices.insert(MeshIn.Vertices.end(), PrimitiveVertices.begin(), PrimitiveVertices.end());
    if (UseExtraStream) {
        MeshIn.ExtraVertices.insert(MeshIn.ExtraVertices.end(), PrimitiveExtra.begin(), PrimitiveExtra.end());
    }
    if (AnyHasSkin) {
        MeshIn.SkinVertices.insert(MeshIn.SkinVertices.end(), PrimitiveSkin.begin(), PrimitiveSkin.end());
    }
    for (u32 LocalIndex : PrimitiveIndices) {
        MeshIn.Indices.push_back(BaseVertexOffset + LocalIndex);
    }

    MeshIn.Submeshes.push_back(
        RawSubmeshInput{
            .FirstIndex = FirstIndex,
            .IndexCount = static_cast<u32>(PrimitiveIndices.size()),
            .MaterialSlot = LocalMaterialSlot,
        }
    );
    return true;
}

void GltfCookJob::ReadPrimitiveAttributes(
    const fastgltf::Primitive& Primitive,
    const fastgltf::Accessor& PositionAccessor,
    bool UseExtraStream,
    std::vector<asset::PbrStaticVertex>& PrimitiveVertices,
    std::vector<asset::ExtraMeshVertex>& PrimitiveExtra,
    bool& HasNormals,
    bool& HasTangents
) const {
    if (const auto NormalAttribute = Primitive.findAttribute("NORMAL");
        NormalAttribute != Primitive.attributes.cend() && NormalAttribute->accessorIndex < Gltf.accessors.size()) {
        const fastgltf::Accessor& NormalAccessor = Gltf.accessors[NormalAttribute->accessorIndex];
        if (NormalAccessor.count == PositionAccessor.count && NormalAccessor.type == fastgltf::AccessorType::Vec3) {
            HasNormals = true;
            fastgltf::iterateAccessorWithIndex<glm::vec3>(
                Gltf,
                NormalAccessor,
                [&](glm::vec3 Value, std::size_t VertexIndex) {
                    PrimitiveVertices[VertexIndex].Normal = {Value.x, Value.y, Value.z};
                }
            );
        }
    }

    if (const auto TangentAttribute = Primitive.findAttribute("TANGENT");
        TangentAttribute != Primitive.attributes.cend() && TangentAttribute->accessorIndex < Gltf.accessors.size()) {
        const fastgltf::Accessor& TangentAccessor = Gltf.accessors[TangentAttribute->accessorIndex];
        if (TangentAccessor.count == PositionAccessor.count && TangentAccessor.type == fastgltf::AccessorType::Vec4) {
            HasTangents = true;
            fastgltf::iterateAccessorWithIndex<glm::vec4>(
                Gltf,
                TangentAccessor,
                [&](glm::vec4 Value, std::size_t VertexIndex) {
                    PrimitiveVertices[VertexIndex].Tangent = {Value.x, Value.y, Value.z, Value.w};
                }
            );
        }
    }

    if (const auto Uv0Attribute = Primitive.findAttribute("TEXCOORD_0");
        Uv0Attribute != Primitive.attributes.cend() && Uv0Attribute->accessorIndex < Gltf.accessors.size()) {
        const fastgltf::Accessor& Uv0Accessor = Gltf.accessors[Uv0Attribute->accessorIndex];
        if (Uv0Accessor.count == PositionAccessor.count && Uv0Accessor.type == fastgltf::AccessorType::Vec2) {
            fastgltf::iterateAccessorWithIndex<glm::vec2>(
                Gltf,
                Uv0Accessor,
                [&](glm::vec2 Value, std::size_t VertexIndex) {
                    PrimitiveVertices[VertexIndex].Uv0 = {Value.x, Value.y};
                }
            );
        }
    }

    if (UseExtraStream) {
        if (const auto ColorAttribute = Primitive.findAttribute("COLOR_0");
            ColorAttribute != Primitive.attributes.cend() && ColorAttribute->accessorIndex < Gltf.accessors.size()) {
            const fastgltf::Accessor& ColorAccessor = Gltf.accessors[ColorAttribute->accessorIndex];
            if (ColorAccessor.count == PositionAccessor.count) {
                if (ColorAccessor.type == fastgltf::AccessorType::Vec4) {
                    fastgltf::iterateAccessorWithIndex<glm::vec4>(
                        Gltf,
                        ColorAccessor,
                        [&](glm::vec4 Value, std::size_t VertexIndex) {
                            PrimitiveExtra[VertexIndex].Color0Rgba8 = PackRgba8Color(Value);
                        }
                    );
                } else if (ColorAccessor.type == fastgltf::AccessorType::Vec3) {
                    fastgltf::iterateAccessorWithIndex<glm::vec3>(
                        Gltf,
                        ColorAccessor,
                        [&](glm::vec3 Value, std::size_t VertexIndex) {
                            PrimitiveExtra[VertexIndex].Color0Rgba8 =
                                PackRgba8Color(core::Vec4{Value.x, Value.y, Value.z, 1.0f});
                        }
                    );
                }
            }
        }

        if (const auto Uv1Attribute = Primitive.findAttribute("TEXCOORD_1");
            Uv1Attribute != Primitive.attributes.cend() && Uv1Attribute->accessorIndex < Gltf.accessors.size()) {
            const fastgltf::Accessor& Uv1Accessor = Gltf.accessors[Uv1Attribute->accessorIndex];
            if (Uv1Accessor.count == PositionAccessor.count && Uv1Accessor.type == fastgltf::AccessorType::Vec2) {
                fastgltf::iterateAccessorWithIndex<glm::vec2>(
                    Gltf,
                    Uv1Accessor,
                    [&](glm::vec2 Value, std::size_t VertexIndex) {
                        PrimitiveExtra[VertexIndex].Uv1 = {Value.x, Value.y};
                    }
                );
            }
        }
    }
}

void GltfCookJob::ReadPrimitiveSkin(
    const fastgltf::Primitive& Primitive,
    const fastgltf::Accessor& PositionAccessor,
    i32 EffectiveSkinIndex,
    std::vector<asset::SkinnedVertexBinary>& PrimitiveSkin
) const {
    const auto JointsAttribute = Primitive.findAttribute("JOINTS_0");
    const auto WeightsAttribute = Primitive.findAttribute("WEIGHTS_0");
    if (JointsAttribute != Primitive.attributes.cend() && WeightsAttribute != Primitive.attributes.cend() &&
        JointsAttribute->accessorIndex < Gltf.accessors.size() &&
        WeightsAttribute->accessorIndex < Gltf.accessors.size()) {
        const fastgltf::Accessor& JAccessor = Gltf.accessors[JointsAttribute->accessorIndex];
        const fastgltf::Accessor& WAccessor = Gltf.accessors[WeightsAttribute->accessorIndex];
        if (JAccessor.count == PositionAccessor.count && WAccessor.count == PositionAccessor.count &&
            JAccessor.type == fastgltf::AccessorType::Vec4 && WAccessor.type == fastgltf::AccessorType::Vec4) {
            std::vector<glm::uvec4> RawJoints(PositionAccessor.count, glm::uvec4{0u});
            std::vector<glm::vec4> RawWeights(PositionAccessor.count, glm::vec4{1.0f, 0.0f, 0.0f, 0.0f});
            fastgltf::iterateAccessorWithIndex<glm::uvec4>(
                Gltf,
                JAccessor,
                [&](glm::uvec4 Value, std::size_t VertexIndex) {
                    RawJoints[VertexIndex] = Value;
                }
            );
            fastgltf::iterateAccessorWithIndex<glm::vec4>(
                Gltf,
                WAccessor,
                [&](glm::vec4 Value, std::size_t VertexIndex) {
                    RawWeights[VertexIndex] = Value;
                }
            );
            for (usize VertexIndex = 0; VertexIndex < PositionAccessor.count; ++VertexIndex) {
                glm::uvec4 MappedJoints = RawJoints[VertexIndex];
                if (EffectiveSkinIndex >= 0 && std::cmp_less(EffectiveSkinIndex, SkinJointRemap.size())) {
                    const auto& RemapTable = SkinJointRemap[static_cast<usize>(EffectiveSkinIndex)];
                    for (i32 Component = 0; Component < 4; ++Component) {
                        const u32 SourceJ = MappedJoints[Component];
                        MappedJoints[Component] = (SourceJ < RemapTable.size()) ? RemapTable[SourceJ] : 0u;
                    }
                }
                PrimitiveSkin[VertexIndex] = PackSkinWeights(MappedJoints, RawWeights[VertexIndex]);
            }
        }
    }
}

void GltfCookJob::ReadPrimitiveMorphs(
    const fastgltf::Primitive& Primitive,
    const fastgltf::Accessor& PositionAccessor,
    usize MaxMorphTargets,
    std::vector<PendingPrimitiveMorph>& PrimitiveMorphChunks
) const {
    PendingPrimitiveMorph PMorph{};
    PMorph.VertexCount = PositionAccessor.count;
    PMorph.TargetMajorDeltas.resize(MaxMorphTargets * PositionAccessor.count);
    const usize PrimitiveTargetCount = std::min(MaxMorphTargets, Primitive.targets.size());
    const auto ToEngineDelta = [this](glm::vec3 Value) noexcept -> std::array<f32, 3> {
        const core::Vec3 Engine = TurnedToEngineForward ? conventions::TurnToEngineForward(Value) : Value;
        return {
            conventions::CanonicalZero(Engine.x),
            conventions::CanonicalZero(Engine.y),
            conventions::CanonicalZero(Engine.z),
        };
    };

    for (usize TIndex = 0; TIndex < PrimitiveTargetCount; ++TIndex) {
        asset::MorphDeltaVertexBinary* DestinationSlice =
            PMorph.TargetMajorDeltas.data() + TIndex * PositionAccessor.count;
        if (const auto MPositionAttribute = Primitive.findTargetAttribute(TIndex, "POSITION");
            MPositionAttribute != Primitive.targets[TIndex].cend() &&
            MPositionAttribute->accessorIndex < Gltf.accessors.size()) {
            const fastgltf::Accessor& MPositionAccessor = Gltf.accessors[MPositionAttribute->accessorIndex];
            if (MPositionAccessor.count == PositionAccessor.count &&
                MPositionAccessor.type == fastgltf::AccessorType::Vec3) {
                fastgltf::iterateAccessorWithIndex<glm::vec3>(
                    Gltf,
                    MPositionAccessor,
                    [&](glm::vec3 Value, std::size_t VertexIndex) {
                        if (std::isfinite(Value.x) && std::isfinite(Value.y) && std::isfinite(Value.z)) {
                            DestinationSlice[VertexIndex].DeltaPosition = ToEngineDelta(Value);
                        }
                    }
                );
            }
        }
        if (const auto MNormalAttribute = Primitive.findTargetAttribute(TIndex, "NORMAL");
            MNormalAttribute != Primitive.targets[TIndex].cend() &&
            MNormalAttribute->accessorIndex < Gltf.accessors.size()) {
            const fastgltf::Accessor& MNormalAccessor = Gltf.accessors[MNormalAttribute->accessorIndex];
            if (MNormalAccessor.count == PositionAccessor.count &&
                MNormalAccessor.type == fastgltf::AccessorType::Vec3) {
                fastgltf::iterateAccessorWithIndex<glm::vec3>(
                    Gltf,
                    MNormalAccessor,
                    [&](glm::vec3 Value, std::size_t VertexIndex) {
                        if (std::isfinite(Value.x) && std::isfinite(Value.y) && std::isfinite(Value.z)) {
                            DestinationSlice[VertexIndex].DeltaNormal = ToEngineDelta(Value);
                        }
                    }
                );
            }
        }
    }
    PrimitiveMorphChunks.push_back(std::move(PMorph));
}

bool GltfCookJob::CookSkeletonAndAvatar() {
    CookedSkinPaths.assign(Gltf.skins.size(), std::string{});
    if (UnifiedJointNodes.empty()) {
        return true;
    }
    {
        asset::SkeletonAssetData SkeletonData{};
        SkeletonData.LogicalPath = Prefix + "/skeleton_0";
        SkeletonData.Joints.resize(UnifiedJointNodes.size());

        bool FoundRoot = false;
        for (usize JIndex = 0; JIndex < UnifiedJointNodes.size(); ++JIndex) {
            const usize NodeIndex = UnifiedJointNodes[JIndex];
            asset::SkeletonJointDescription& DestinationJoint = SkeletonData.Joints[JIndex];

            core::Mat4 RawInverseBindMatrix{1.0f};
            if (const auto InverseBindMatrixIt = NodeRawInverseBind.find(NodeIndex);
                InverseBindMatrixIt != NodeRawInverseBind.end()) {
                RawInverseBindMatrix = InverseBindMatrixIt->second;
            }
            DestinationJoint.InverseBindMatrix = RawInverseBindMatrix * CoordinateFix;

            if (NodeIndex < Gltf.nodes.size()) {
                DestinationJoint.Name = NodeNames[NodeIndex];

                core::Mat4 NonJointPrefix{1.0f};
                i32 CursorParent = NodeParentIndices[NodeIndex];
                usize GuardHops = 0;
                while (CursorParent >= 0 && GuardHops < Gltf.nodes.size()) {
                    const auto CursorUsize = static_cast<usize>(CursorParent);
                    if (const auto FoundParentJoint = UnifiedNodeToJointIndex.find(CursorUsize);
                        FoundParentJoint != UnifiedNodeToJointIndex.end()) {
                        DestinationJoint.ParentIndex = static_cast<i32>(FoundParentJoint->second);
                        break;
                    }
                    NonJointPrefix = NodeLocalBindMatrices[CursorUsize] * NonJointPrefix;
                    CursorParent = NodeParentIndices[CursorUsize];
                    ++GuardHops;
                }

                if (DestinationJoint.ParentIndex < 0) {
                    NonJointPrefix = CoordinateFix * NonJointPrefix;
                    RootJointAncestorPrefix[NodeIndex] = NonJointPrefix;
                }

                const core::Mat4 EffectiveBindLocal = NonJointPrefix * NodeLocalBindMatrices[NodeIndex];
                DecomposeTrs(
                    EffectiveBindLocal,
                    DestinationJoint.BindTranslation,
                    DestinationJoint.BindRotation,
                    DestinationJoint.BindScale
                );
            }
            if (DestinationJoint.ParentIndex < 0 && !FoundRoot) {
                SkeletonData.RootJointIndex = static_cast<u32>(JIndex);
                FoundRoot = true;
            }
        }

        // PMX conversions (scripts/convert_pmx_to_gltf.py) carry the MMD rig in the root extras.mmd.
        core::Result<asset::MmdRigData> MmdRig = BuildMmdRigFromGltfExtras(RawGltfJson, UnifiedNodeToJointIndex);
        if (!MmdRig) {
            Failure = std::move(MmdRig).error().WithContext(PathToUtf8(GltfPath));
            return false;
        }
        SkeletonData.MmdRig = std::move(MmdRig).value();
        const core::Result<CookedSkeleton> SkeletonResult =
            CookSkeletonData(SkeletonData, core::Uuid::FromName(SkeletonData.LogicalPath));
        if (!SkeletonResult) {
            Failure = SkeletonResult.error();
            return false;
        }
        if (!SaveCookedContainer(
                SkeletonData.LogicalPath,
                asset::AssetKind::Skeleton,
                SkeletonResult->ContentHash,
                SkeletonResult->ContainerBytes
            )) {
            return false;
        }
        ++Summary.SkeletonsCooked;

        const std::string PrimarySkeletonKey = Prefix + "/skeleton";
        ManifestJson["assets"][PrimarySkeletonKey] = ManifestJson["assets"][SkeletonData.LogicalPath];
        Summary.ModelPrefab.SkeletonLogicalPath = PrimarySkeletonKey;

        for (usize SkinIndex = 0; SkinIndex < Gltf.skins.size(); ++SkinIndex) {
            const std::string SkinAlias = std::format("{}/skeleton_{}", Prefix, SkinIndex);
            ManifestJson["assets"][SkinAlias] = ManifestJson["assets"][SkeletonData.LogicalPath];
            CookedSkinPaths[SkinIndex] = PrimarySkeletonKey;
        }

        // Generate & write calibrated Humanoid Avatar (.avatar.json) when humanoid bones exist.
        const std::filesystem::path SidecarAvatar = BaseDirectory / (Stem + ".avatar.json");
        SkeletonData.LogicalPath = PrimarySkeletonKey;
        CookedAvatar = BuildCookedHumanoidAvatar(
            SkeletonData,
            VrmMeta,
            UnifiedNodeToJointIndex,
            CookedMeshPaths,
            NodeToMeshIndex,
            CookedMeshMorphNames,
            TurnedToEngineForward,
            SidecarAvatar
        );
        // VRM 1.0 `VRMC_springBone` / VRM 0.x `secondaryAnimation` secondary physics (a sidecar avatar
        // that authors its own "spring_bones" block stays authoritative).
        if (CookedAvatar.SpringBones.IsEmpty()) {
            core::Result<VrmRawSpringBoneData> Extracted = ExtractVrmSpringBones(RawGltfJson);
            if (!Extracted) {
                PLANA_LOG_WARN(Cooker, "Spring bones skipped: {}", Extracted.error().Message);
            }
            const VrmRawSpringBoneData RawSpringBones = std::move(Extracted).value_or(VrmRawSpringBoneData{});
            CookedAvatar.SpringBones =
                BuildCookedSpringBones(RawSpringBones, SkeletonData, UnifiedNodeToJointIndex, TurnedToEngineForward);
        }
        if (CookedAvatar.MappedBoneCount() > 0u || !CookedAvatar.Expressions.empty()) {
            HasCookedAvatar = true;
            // File name from the key without "://" or '/' (engine://models/x -> engine_models_x.avatar.json).
            std::string FlatPrefix = Prefix;
            if (const usize RootEnd = FlatPrefix.find("://"); RootEnd != std::string::npos) {
                FlatPrefix.replace(RootEnd, 3u, "_");
            }
            std::ranges::replace(FlatPrefix, '/', '_');
            const std::string AvatarFileName = FlatPrefix + ".avatar.json";
            const std::filesystem::path AvatarOutPath = OutputDirectory / AvatarFileName;
            const std::string AvatarJsonText = asset::HumanoidAvatarToJsonText(CookedAvatar);
            const std::span<const u8> AvatarBytes(
                reinterpret_cast<const u8*>(AvatarJsonText.data()),
                AvatarJsonText.size()
            );
            if (!WriteFileAtomic(AvatarOutPath, AvatarBytes)) {
                Failure =
                    core::Error{.Code = core::ErrorCode::IoFailed, .Message = "Failed writing cooked .avatar.json"};
                return false;
            }
            const std::string AvatarLogicalKey = Prefix + "/avatar";
            const std::string AvatarCookedRelative = "cooked/" + AvatarFileName;
            ManifestJson["assets"][AvatarLogicalKey] = AvatarCookedRelative;
            Summary.ModelPrefab.AvatarLogicalPath = AvatarLogicalKey;
        }
    }
    return true;
}

bool GltfCookJob::CookAnimations() {
    if (UnifiedNodeToJointIndex.empty() && Gltf.animations.empty()) {
        return true;
    }
    std::unordered_map<std::string, u32> UsedClipIds;
    for (usize AnimationIndex = 0; AnimationIndex < Gltf.animations.size(); ++AnimationIndex) {
        if (!CookAnimation(AnimationIndex, UsedClipIds)) {
            return false;
        }
    }
    return true;
}

bool GltfCookJob::CookAnimation(usize AnimationIndex, std::unordered_map<std::string, u32>& UsedClipIds) {
    const fastgltf::Animation& SourceAnimation = Gltf.animations[AnimationIndex];
    std::string ClipId = SanitizeClipIdentifier(SourceAnimation.name, AnimationIndex);
    const u32 CollisionIndex = UsedClipIds[ClipId]++;
    if (CollisionIndex > 0u) {
        ClipId = std::format("{}_{}", ClipId, CollisionIndex);
    }

    asset::AnimationAssetData AnimationData{};
    AnimationData.ClipName = SourceAnimation.name.empty() ? ClipId : SourceAnimation.name;
    AnimationData.LogicalPath = std::format("{}/anim_{}", Prefix, ClipId);
    if (HasCookedAvatar) {
        AnimationData.SourceAvatarPath = Summary.ModelPrefab.AvatarLogicalPath;
        AnimationData.SourceHipsHeightM = CookedAvatar.ReferenceHipsHeightM;
    }

    for (const fastgltf::AnimationChannel& SourceChannel : SourceAnimation.channels) {
        AppendAnimationChannel(SourceAnimation, SourceChannel, AnimationData);
    }

    if (AnimationData.Channels.empty()) {
        return true;
    }

    const core::Result<CookedAnimation> AnimationResult =
        CookAnimationData(AnimationData, core::Uuid::FromName(AnimationData.LogicalPath));
    if (!AnimationResult) {
        Failure = AnimationResult.error();
        return false;
    }
    if (!SaveCookedContainer(
            AnimationData.LogicalPath,
            asset::AssetKind::Animation,
            AnimationResult->ContentHash,
            AnimationResult->ContainerBytes
        )) {
        return false;
    }
    ++Summary.AnimationsCooked;
    Summary.ModelPrefab.AnimationLogicalPaths.push_back(AnimationData.LogicalPath);
    return true;
}

void GltfCookJob::AppendAnimationChannel(
    const fastgltf::Animation& SourceAnimation,
    const fastgltf::AnimationChannel& SourceChannel,
    asset::AnimationAssetData& AnimationData
) {
    if (!SourceChannel.nodeIndex.has_value() || SourceChannel.samplerIndex >= SourceAnimation.samplers.size() ||
        *SourceChannel.nodeIndex >= Gltf.nodes.size()) {
        return;
    }
    const usize TargetNode = *SourceChannel.nodeIndex;
    const fastgltf::AnimationSampler& SourceSampler = SourceAnimation.samplers[SourceChannel.samplerIndex];
    if (SourceSampler.inputAccessor >= Gltf.accessors.size() || SourceSampler.outputAccessor >= Gltf.accessors.size()) {
        return;
    }
    const fastgltf::Accessor& TimeAccessor = Gltf.accessors[SourceSampler.inputAccessor];
    const fastgltf::Accessor& OutAccessor = Gltf.accessors[SourceSampler.outputAccessor];
    if (TimeAccessor.count == 0 || TimeAccessor.type != fastgltf::AccessorType::Scalar) {
        return;
    }

    const bool IsCubic = (SourceSampler.interpolation == fastgltf::AnimationInterpolation::CubicSpline);

    if (SourceChannel.path == fastgltf::AnimationPath::Weights) {
        AppendMorphWeightChannel(TargetNode, SourceSampler, TimeAccessor, OutAccessor, IsCubic, AnimationData);
        return;
    }

    const auto JointIt = UnifiedNodeToJointIndex.find(TargetNode);
    if (JointIt == UnifiedNodeToJointIndex.end()) {
        return;
    }

    asset::AnimationTargetProperty Prop{};
    if (SourceChannel.path == fastgltf::AnimationPath::Translation) {
        Prop = asset::AnimationTargetProperty::Translation;
    } else if (SourceChannel.path == fastgltf::AnimationPath::Rotation) {
        Prop = asset::AnimationTargetProperty::Rotation;
    } else if (SourceChannel.path == fastgltf::AnimationPath::Scale) {
        Prop = asset::AnimationTargetProperty::Scale;
    } else {
        return;
    }

    const usize ExpectedOutCount = IsCubic ? (TimeAccessor.count * 3u) : TimeAccessor.count;
    if (OutAccessor.count != ExpectedOutCount) {
        return;
    }

    bool HasRootPrefix = false;
    core::Mat4 RootPrefixMatrix{1.0f};
    core::Vec3 RootPrefixT{0.0f};
    core::Quat RootPrefixR{1.0f, 0.0f, 0.0f, 0.0f};
    core::Vec3 RootPrefixS{1.0f, 1.0f, 1.0f};
    if (const auto PrefixIt = RootJointAncestorPrefix.find(TargetNode); PrefixIt != RootJointAncestorPrefix.end()) {
        HasRootPrefix = true;
        RootPrefixMatrix = PrefixIt->second;
        DecomposeTrs(RootPrefixMatrix, RootPrefixT, RootPrefixR, RootPrefixS);
    }

    const u32 FirstTime = static_cast<u32>(AnimationData.KeyframeTimes.size());
    const u32 FirstValue = static_cast<u32>(AnimationData.KeyframeValues.size());

    std::vector<f32> Times(TimeAccessor.count, 0.0f);
    f32 PreviousValidTime = 0.0f;
    fastgltf::iterateAccessorWithIndex<f32>(Gltf, TimeAccessor, [&](f32 Value, std::size_t Index) {
        const f32 SafeT = std::isfinite(Value) ? std::max({PreviousValidTime, 0.0f, Value}) : PreviousValidTime;
        Times[Index] = SafeT;
        PreviousValidTime = SafeT;
        AnimationData.DurationSec = std::max(AnimationData.DurationSec, SafeT);
    });
    AnimationData.KeyframeTimes.insert(AnimationData.KeyframeTimes.end(), Times.begin(), Times.end());

    if (Prop == asset::AnimationTargetProperty::Rotation) {
        if (OutAccessor.type != fastgltf::AccessorType::Vec4) {
            AnimationData.KeyframeTimes.resize(FirstTime);
            return;
        }
        std::vector<glm::vec4> RawQuats(OutAccessor.count);
        fastgltf::iterateAccessorWithIndex<glm::vec4>(Gltf, OutAccessor, [&](glm::vec4 Value, std::size_t Index) {
            RawQuats[Index] = Value;
        });
        for (usize SampleIndex = 0; SampleIndex < TimeAccessor.count; ++SampleIndex) {
            glm::vec4 Q = IsCubic ? RawQuats[SampleIndex * 3u + 1u] : RawQuats[SampleIndex];
            if (!std::isfinite(Q.x) || !std::isfinite(Q.y) || !std::isfinite(Q.z) || !std::isfinite(Q.w)) {
                Q = glm::vec4{0.0f, 0.0f, 0.0f, 1.0f};
            }
            core::Quat QuatValue{Q.w, Q.x, Q.y, Q.z};
            const f32 QLengthSquared = glm::dot(QuatValue, QuatValue);
            QuatValue = (QLengthSquared > 1e-8f) ? glm::normalize(QuatValue) : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
            if (HasRootPrefix) {
                QuatValue = glm::normalize(RootPrefixR * QuatValue);
            }
            AnimationData.KeyframeValues.push_back(QuatValue.x);
            AnimationData.KeyframeValues.push_back(QuatValue.y);
            AnimationData.KeyframeValues.push_back(QuatValue.z);
            AnimationData.KeyframeValues.push_back(QuatValue.w);
        }
    } else {
        if (OutAccessor.type != fastgltf::AccessorType::Vec3) {
            AnimationData.KeyframeTimes.resize(FirstTime);
            return;
        }
        std::vector<glm::vec3> RawVectors(OutAccessor.count);
        fastgltf::iterateAccessorWithIndex<glm::vec3>(Gltf, OutAccessor, [&](glm::vec3 Value, std::size_t Index) {
            RawVectors[Index] = Value;
        });
        for (usize SampleIndex = 0; SampleIndex < TimeAccessor.count; ++SampleIndex) {
            glm::vec3 V = IsCubic ? RawVectors[SampleIndex * 3u + 1u] : RawVectors[SampleIndex];
            if (!std::isfinite(V.x) || !std::isfinite(V.y) || !std::isfinite(V.z)) {
                V = (Prop == asset::AnimationTargetProperty::Scale) ? glm::vec3{1.0f, 1.0f, 1.0f}
                                                                    : glm::vec3{0.0f, 0.0f, 0.0f};
            }
            if (HasRootPrefix) {
                if (Prop == asset::AnimationTargetProperty::Translation) {
                    V = core::Vec3{RootPrefixMatrix * core::Vec4{V, 1.0f}};
                } else {
                    V = RootPrefixS * V;
                }
            }
            AnimationData.KeyframeValues.push_back(V.x);
            AnimationData.KeyframeValues.push_back(V.y);
            AnimationData.KeyframeValues.push_back(V.z);
        }
    }

    u8 ChannelFlags = asset::AnimationChannelFlags::None;
    u8 HumanoidBoneRaw = 0xFFu;
    if (HasCookedAvatar) {
        const asset::HumanoidBoneId BoneId = CookedAvatar.FindBoneByJointIndex(JointIt->second);
        if (BoneId != asset::HumanoidBoneId::Invalid) {
            ChannelFlags |= asset::AnimationChannelFlags::HasHumanoidBone;
            HumanoidBoneRaw = static_cast<u8>(BoneId);
        }
    }
    const u16 NameIndex = RegisterTargetName(AnimationData, NodeNames[TargetNode]);
    if (NameIndex != 0xFFFFu) {
        ChannelFlags |= asset::AnimationChannelFlags::HasTargetName;
    }

    AnimationData.Channels.push_back(
        asset::AnimationChannelBinaryDescription{
            .TargetJointIndex = JointIt->second,
            .TargetProperty = Prop,
            .Interpolation = (SourceSampler.interpolation == fastgltf::AnimationInterpolation::Step)
                ? asset::AnimationInterpolation::Step
                : asset::AnimationInterpolation::Linear,
            .ChannelFlags = ChannelFlags,
            .HumanoidBone = HumanoidBoneRaw,
            .SampleCount = static_cast<u32>(TimeAccessor.count),
            .FirstTimeIndex = FirstTime,
            .FirstValueIndex = FirstValue,
            .ValueArity = static_cast<u16>((Prop == asset::AnimationTargetProperty::Rotation) ? 4u : 3u),
            .TargetNameIndex = NameIndex,
        }
    );
}

void GltfCookJob::AppendMorphWeightChannel(
    usize TargetNode,
    const fastgltf::AnimationSampler& SourceSampler,
    const fastgltf::Accessor& TimeAccessor,
    const fastgltf::Accessor& OutAccessor,
    bool IsCubic,
    asset::AnimationAssetData& AnimationData
) {
    const i32 MeshIndex = NodeToMeshIndex[TargetNode];
    if (MeshIndex < 0 || std::cmp_greater_equal(MeshIndex, CookedMeshMorphNames.size()) ||
        CookedMeshMorphNames[static_cast<usize>(MeshIndex)].empty()) {
        return;
    }
    const usize MorphArity = CookedMeshMorphNames[static_cast<usize>(MeshIndex)].size();
    const usize ExpectedFloats = TimeAccessor.count * MorphArity * (IsCubic ? 3u : 1u);
    if (OutAccessor.type != fastgltf::AccessorType::Scalar || OutAccessor.count != ExpectedFloats ||
        MorphArity > 512u) {
        return;
    }

    const u32 FirstTime = static_cast<u32>(AnimationData.KeyframeTimes.size());
    const u32 FirstValue = static_cast<u32>(AnimationData.KeyframeValues.size());

    std::vector<f32> Times(TimeAccessor.count, 0.0f);
    f32 PreviousValidTime = 0.0f;
    fastgltf::iterateAccessorWithIndex<f32>(Gltf, TimeAccessor, [&](f32 Value, std::size_t Index) {
        const f32 SafeT = std::isfinite(Value) ? std::max({PreviousValidTime, 0.0f, Value}) : PreviousValidTime;
        Times[Index] = SafeT;
        PreviousValidTime = SafeT;
        AnimationData.DurationSec = std::max(AnimationData.DurationSec, SafeT);
    });
    AnimationData.KeyframeTimes.insert(AnimationData.KeyframeTimes.end(), Times.begin(), Times.end());

    std::vector<f32> RawWeights(OutAccessor.count, 0.0f);
    fastgltf::iterateAccessorWithIndex<f32>(Gltf, OutAccessor, [&](f32 Value, std::size_t Index) {
        RawWeights[Index] = std::isfinite(Value) ? Value : 0.0f;
    });
    for (usize SampleIndex = 0; SampleIndex < TimeAccessor.count; ++SampleIndex) {
        const usize BaseIndex = IsCubic ? (SampleIndex * 3u + 1u) * MorphArity : SampleIndex * MorphArity;
        for (usize MIndex = 0; MIndex < MorphArity; ++MIndex) {
            AnimationData.KeyframeValues.push_back(RawWeights[BaseIndex + MIndex]);
        }
    }

    const u16 NameIndex = RegisterTargetName(AnimationData, CookedMeshPaths[static_cast<usize>(MeshIndex)]);
    u8 ChannelFlags = asset::AnimationChannelFlags::None;
    if (NameIndex != 0xFFFFu) {
        ChannelFlags |= asset::AnimationChannelFlags::HasTargetName;
    }
    AnimationData.Channels.push_back(
        asset::AnimationChannelBinaryDescription{
            .TargetJointIndex = static_cast<u32>(MeshIndex),
            .TargetProperty = asset::AnimationTargetProperty::MorphWeights,
            .Interpolation = (SourceSampler.interpolation == fastgltf::AnimationInterpolation::Step)
                ? asset::AnimationInterpolation::Step
                : asset::AnimationInterpolation::Linear,
            .ChannelFlags = ChannelFlags,
            .HumanoidBone = 0xFFu,
            .SampleCount = static_cast<u32>(TimeAccessor.count),
            .FirstTimeIndex = FirstTime,
            .FirstValueIndex = FirstValue,
            .ValueArity = static_cast<u16>(MorphArity),
            .TargetNameIndex = NameIndex,
        }
    );
    return;
}

void GltfCookJob::BuildModelPrefab() {
    Summary.ModelPrefab.SourceLogicalPath = Prefix;
    std::vector<u8> ActiveAncestors(Gltf.nodes.size(), 0u);
    auto VisitNodeRecursive = [&](auto&& Self, usize NodeIndex, const core::Mat4& ParentTransform, u32 Depth) -> void {
        if (NodeIndex >= Gltf.nodes.size() || Depth > 256u || ActiveAncestors[NodeIndex] != 0u) {
            return;
        }
        ActiveAncestors[NodeIndex] = 1u;
        const fastgltf::Node& Node = Gltf.nodes[NodeIndex];
        const core::Mat4 WorldMatrix = ParentTransform * NodeLocalMatrix(Node);

        if (Node.meshIndex.has_value() && *Node.meshIndex < CookedMeshPaths.size() &&
            !CookedMeshPaths[*Node.meshIndex].empty()) {
            asset::CookedModelNodeDescription NodeDescription{};
            NodeDescription.Name = Node.name.empty() ? ("node_" + std::to_string(NodeIndex)) : Node.name;
            // Per glTF 2.0 §3.7.3.3, skinned mesh nodes ignore their own node transform.
            const bool IsSkinnedNode = Node.skinIndex.has_value() && *Node.skinIndex < CookedSkinPaths.size() &&
                !CookedSkinPaths[*Node.skinIndex].empty();
            NodeDescription.LocalToModel = IsSkinnedNode
                ? core::Mat4{1.0f}
                : (TurnedToEngineForward ? (CoordinateFix * WorldMatrix * CoordinateFix) : WorldMatrix);
            NodeDescription.MeshLogicalPath = CookedMeshPaths[*Node.meshIndex];
            if (IsSkinnedNode) {
                NodeDescription.SkeletonLogicalPath = CookedSkinPaths[*Node.skinIndex];
            }
            Summary.ModelPrefab.Nodes.push_back(std::move(NodeDescription));
        }

        for (usize ChildIndex : Node.children) {
            Self(Self, ChildIndex, WorldMatrix, Depth + 1u);
        }
        ActiveAncestors[NodeIndex] = 0u;
    };

    if (!Gltf.scenes.empty()) {
        const usize SceneIndex = Gltf.defaultScene.value_or(0);
        const fastgltf::Scene& Scene = Gltf.scenes[std::min(SceneIndex, Gltf.scenes.size() - 1u)];
        for (usize RootNodeIndex : Scene.nodeIndices) {
            VisitNodeRecursive(VisitNodeRecursive, RootNodeIndex, core::Mat4{1.0f}, 0u);
        }
    } else {
        std::vector<u8> HasParent(Gltf.nodes.size(), 0u);
        for (const fastgltf::Node& Node : Gltf.nodes) {
            for (usize ChildIndex : Node.children) {
                if (ChildIndex < HasParent.size()) {
                    HasParent[ChildIndex] = 1u;
                }
            }
        }
        for (usize NodeIndex = 0; NodeIndex < Gltf.nodes.size(); ++NodeIndex) {
            if (HasParent[NodeIndex] == 0u) {
                VisitNodeRecursive(VisitNodeRecursive, NodeIndex, core::Mat4{1.0f}, 0u);
            }
        }
    }
}

bool GltfCookJob::WriteModelEntryAndManifest() {
    // Alias primary mesh directly under Prefix if single-mesh model for convenient scene authoring.
    if (Summary.ModelPrefab.Nodes.size() == 1 && !Summary.ModelPrefab.Nodes[0].MeshLogicalPath.empty()) {
        const std::string& PrimaryMeshKey = Summary.ModelPrefab.Nodes[0].MeshLogicalPath;
        if (ManifestJson["assets"].Contains(PrimaryMeshKey)) {
            ManifestJson["assets"][Prefix] = ManifestJson["assets"][PrimaryMeshKey];
        }
    }

    core::Json NodesJson = core::Json::MakeArray();
    for (const asset::CookedModelNodeDescription& Node : Summary.ModelPrefab.Nodes) {
        core::Json MaterialJsonArray = core::Json::MakeArray();
        for (i32 Column = 0; Column < 4; ++Column) {
            for (i32 Row = 0; Row < 4; ++Row) {
                MaterialJsonArray.PushBack(Node.LocalToModel[Column][Row]);
            }
        }
        core::Json NodeObject{
            {"name", Node.Name},
            {"mesh", Node.MeshLogicalPath},
            {"matrix", std::move(MaterialJsonArray)},
        };
        if (!Node.SkeletonLogicalPath.empty()) {
            NodeObject["skeleton"] = Node.SkeletonLogicalPath;
        }
        NodesJson.PushBack(std::move(NodeObject));
    }
    core::Json ModelEntryJson{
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

    if (!WriteManifest(ManifestFile, ManifestJson)) {
        Failure = core::Error{.Code = core::ErrorCode::IoFailed, .Message = "Failed writing asset_manifest.json"};
        return false;
    }
    return true;
}

}  // namespace

core::Result<GltfCookSummary> CookGltfFile(
    std::string_view InputGltfPhysicalPath,
    std::string_view OutputCookedPhysicalDirectory,
    const GltfCookOptions& Options
) {
    GltfCookSummary Summary{};
    if (!Options.LogicalPrefix.empty() && !HasContentRoot(Options.LogicalPrefix)) {
        return core::Fail(core::ErrorCode::InvalidData, MissingContentRootError(Options.LogicalPrefix));
    }

    std::error_code Ec;
    const std::filesystem::path GltfPath = Utf8ToPath(InputGltfPhysicalPath);
    if (!std::filesystem::exists(GltfPath, Ec)) {
        return core::Fail(core::ErrorCode::NotFound, "Input glTF file does not exist: " + PathToUtf8(GltfPath));
    }

    const std::filesystem::path OutputDirectory = Utf8ToPath(OutputCookedPhysicalDirectory);
    std::filesystem::create_directories(OutputDirectory, Ec);

    auto DataBuffer = fastgltf::GltfDataBuffer::FromPath(GltfPath);
    if (DataBuffer.error() != fastgltf::Error::None) {
        return core::Fail(core::ErrorCode::IoFailed, "fastgltf GltfDataBuffer::FromPath failed");
    }

    constexpr auto EnabledExtensions = fastgltf::Extensions::KHR_materials_unlit |
        fastgltf::Extensions::KHR_mesh_quantization | fastgltf::Extensions::KHR_materials_emissive_strength |
        fastgltf::Extensions::KHR_texture_transform | fastgltf::Extensions::KHR_materials_ior |
        fastgltf::Extensions::KHR_materials_specular | fastgltf::Extensions::KHR_materials_clearcoat;

    constexpr auto LoadOptions = fastgltf::Options::LoadExternalBuffers | fastgltf::Options::LoadExternalImages |
        fastgltf::Options::GenerateMeshIndices | fastgltf::Options::DecomposeNodeMatrices;

    const std::filesystem::path BaseDirectory = (GltfPath.has_parent_path() && !GltfPath.parent_path().empty())
        ? GltfPath.parent_path()
        : std::filesystem::path(".");

    fastgltf::Parser Parser(EnabledExtensions);
    auto AssetExpected = Parser.loadGltf(DataBuffer.get(), BaseDirectory, LoadOptions);
    if (AssetExpected.error() != fastgltf::Error::None) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            "fastgltf Parser::loadGltf failed: " + std::string(fastgltf::getErrorMessage(AssetExpected.error()))
        );
    }

    const fastgltf::Asset& Gltf = AssetExpected.get();
    core::Json RawGltfJson = core::Json::MakeObject();
    (void)ExtractRawGltfJsonFromFile(GltfPath, RawGltfJson);

    GltfCookJob Job(Gltf, std::move(RawGltfJson), GltfPath, BaseDirectory, OutputDirectory, Options, Summary);
    if (!Job.Run()) {
        return core::Fail(Job.TakeFailure());
    }
    return Summary;
}

}  // namespace plana::cooker
