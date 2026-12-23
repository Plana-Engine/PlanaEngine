#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "CookerFiles.h"
#include "GltfCookJob.h"
#include "plana/cooker/GltfCooker.h"
#include "plana/cooker/SourceConventions.h"
#include "plana/core/Math.h"

namespace plana::cooker {

namespace {

core::Vec3 SrgbTexelToLinear(const DecodedImageRgba& Image, core::Vec2 Uv) {
    const auto Wrap = [](f32 Coordinate, u32 Size) {
        const f32 Fraction = Coordinate - std::floor(Coordinate);
        return std::min(static_cast<u32>(Fraction * static_cast<f32>(Size)), Size - 1u);
    };
    const usize Texel = (static_cast<usize>(Wrap(Uv.y, Image.Height)) * Image.Width + Wrap(Uv.x, Image.Width)) * 4u;
    core::Vec3 Linear{0.0f};
    for (i32 Channel = 0; Channel < 3; ++Channel) {
        const f32 Value = static_cast<f32>(Image.PixelsRgba8[Texel + static_cast<usize>(Channel)]) / 255.0f;
        Linear[Channel] = Value <= 0.04045f ? Value / 12.92f : std::pow((Value + 0.055f) / 1.055f, 2.4f);
    }
    return Linear;
}

constexpr core::Vec3 LuminanceWeights{0.2126f, 0.7152f, 0.0722f};

// The emission of a triangle of 1 square meter with this sRGB texture, sampled about once per texel.
EmissionSum SampleTriangle(const DecodedImageRgba& Image, core::Vec3 Nits, core::Vec2 A, core::Vec2 B, core::Vec2 C) {
    constexpr f32 MaxSteps = 512.0f;
    const core::Vec2 Size{static_cast<f32>(Image.Width), static_cast<f32>(Image.Height)};
    const f32 LongestEdge = std::max({glm::length((B - A) * Size), glm::length((C - A) * Size), 1.0f});
    const u32 Steps = static_cast<u32>(std::ceil(std::min(LongestEdge, MaxSteps)));
    EmissionSum Sum;
    const f32 SampleShare = 2.0f / static_cast<f32>(Steps * (Steps + 1u));
    for (u32 Row = 0; Row < Steps; ++Row) {
        for (u32 Column = 0; Column < Steps - Row; ++Column) {
            const f32 WeightB = (static_cast<f32>(Row) + (1.0f / 3.0f)) / static_cast<f32>(Steps);
            const f32 WeightC = (static_cast<f32>(Column) + (1.0f / 3.0f)) / static_cast<f32>(Steps);
            const core::Vec3 Sample = Nits * SrgbTexelToLinear(Image, A + (B - A) * WeightB + (C - A) * WeightC);
            const f32 Luminance = glm::dot(Sample, LuminanceWeights);
            Sum.NitsM2 += Sample * SampleShare;
            Sum.SquaredLuminanceM2 += Luminance * Luminance * SampleShare;
        }
    }
    return Sum;
}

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
            const core::Vec3 Normal = core::SafeNormalize(AccumulatedNormals[Index], core::Axis::Up);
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
                const core::Vec3 Axis = (std::abs(Normal.y) < 0.99f) ? core::Axis::Up : core::Axis::Right;
                const core::Vec3 FallbackT = glm::normalize(glm::cross(Axis, Normal));
                Vertices[Index].Tangent = {FallbackT.x, FallbackT.y, FallbackT.z, 1.0f};
            }
        }
    }
}

template <typename ElementType>
void Append(std::vector<ElementType>& InOutAll, const std::vector<ElementType>& Added) {
    InOutAll.insert(InOutAll.end(), Added.begin(), Added.end());
}

struct PrimitiveMorph {
    usize VertexCount = 0;
    std::vector<asset::MorphDeltaVertexBinary> TargetMajorDeltas;
};

struct PrimitiveAccessors {
    const fastgltf::Accessor* Positions = nullptr;
    const fastgltf::Accessor* Indices = nullptr;
};

[[nodiscard]] std::optional<PrimitiveAccessors> FindTriangleAccessors(
    const fastgltf::Asset& Gltf,
    const fastgltf::Primitive& Primitive
) {
    const auto Position = Primitive.findAttribute("POSITION");
    if (Primitive.type != fastgltf::PrimitiveType::Triangles || Position == Primitive.attributes.cend() ||
        !Primitive.indicesAccessor.has_value() || Position->accessorIndex >= Gltf.accessors.size() ||
        *Primitive.indicesAccessor >= Gltf.accessors.size()) {
        return std::nullopt;
    }
    const fastgltf::Accessor& Positions = Gltf.accessors[Position->accessorIndex];
    const fastgltf::Accessor& Indices = Gltf.accessors[*Primitive.indicesAccessor];
    if (Positions.count == 0 || Positions.type != fastgltf::AccessorType::Vec3 || Indices.count < 3 ||
        (Indices.count % 3u) != 0u || Indices.type != fastgltf::AccessorType::Scalar) {
        return std::nullopt;
    }
    return PrimitiveAccessors{.Positions = &Positions, .Indices = &Indices};
}

// Returns false, without a visit, when no attribute of that name holds one ValueType per vertex.
template <typename ValueType, typename AttributesType, typename VisitType>
bool VisitAttribute(
    const fastgltf::Asset& Gltf,
    const AttributesType& Attributes,
    std::string_view Name,
    usize VertexCount,
    VisitType&& Visit
) {
    const auto Attribute = std::ranges::find(Attributes, Name, &fastgltf::Attribute::name);
    if (Attribute == Attributes.end() || Attribute->accessorIndex >= Gltf.accessors.size()) {
        return false;
    }
    const fastgltf::Accessor& Accessor = Gltf.accessors[Attribute->accessorIndex];
    if (Accessor.count != VertexCount || Accessor.type != fastgltf::ElementTraits<ValueType>::type) {
        return false;
    }
    fastgltf::iterateAccessorWithIndex<ValueType>(Gltf, Accessor, std::forward<VisitType>(Visit));
    return true;
}

[[nodiscard]] std::vector<asset::PbrStaticVertex> ReadVertices(
    const fastgltf::Asset& Gltf,
    const fastgltf::Primitive& Primitive,
    usize VertexCount,
    const std::vector<u32>& Indices
) {
    std::vector<asset::PbrStaticVertex> Vertices(VertexCount);
    const auto& Attributes = Primitive.attributes;
    VisitAttribute<glm::vec3>(Gltf, Attributes, "POSITION", VertexCount, [&](glm::vec3 Value, std::size_t Vertex) {
        Vertices[Vertex].Position = {Value.x, Value.y, Value.z};
    });
    const bool HasNormals =
        VisitAttribute<glm::vec3>(Gltf, Attributes, "NORMAL", VertexCount, [&](glm::vec3 Value, std::size_t Vertex) {
            Vertices[Vertex].Normal = {Value.x, Value.y, Value.z};
        });
    const bool HasTangents =
        VisitAttribute<glm::vec4>(Gltf, Attributes, "TANGENT", VertexCount, [&](glm::vec4 Value, std::size_t Vertex) {
            Vertices[Vertex].Tangent = {Value.x, Value.y, Value.z, Value.w};
        });
    VisitAttribute<glm::vec2>(Gltf, Attributes, "TEXCOORD_0", VertexCount, [&](glm::vec2 Value, std::size_t Vertex) {
        Vertices[Vertex].Uv0 = {Value.x, Value.y};
    });
    GenerateMissingNormalsAndTangents(Vertices, Indices, !HasNormals, !HasTangents);
    return Vertices;
}

[[nodiscard]] std::vector<asset::ExtraMeshVertex> ReadExtraVertices(
    const fastgltf::Asset& Gltf,
    const fastgltf::Primitive& Primitive,
    usize VertexCount
) {
    std::vector<asset::ExtraMeshVertex> Vertices(VertexCount);
    const auto& Attributes = Primitive.attributes;
    VisitAttribute<glm::vec4>(Gltf, Attributes, "COLOR_0", VertexCount, [&](glm::vec4 Value, std::size_t Vertex) {
        Vertices[Vertex].Color0Rgba8 = PackRgba8Color(Value);
    });
    VisitAttribute<glm::vec3>(Gltf, Attributes, "COLOR_0", VertexCount, [&](glm::vec3 Value, std::size_t Vertex) {
        Vertices[Vertex].Color0Rgba8 = PackRgba8Color(core::Vec4{Value.x, Value.y, Value.z, 1.0f});
    });
    VisitAttribute<glm::vec2>(Gltf, Attributes, "TEXCOORD_1", VertexCount, [&](glm::vec2 Value, std::size_t Vertex) {
        Vertices[Vertex].Uv1 = {Value.x, Value.y};
    });
    return Vertices;
}

[[nodiscard]] std::vector<asset::SkinnedVertexBinary> ReadSkinVertices(
    const fastgltf::Asset& Gltf,
    const fastgltf::Primitive& Primitive,
    usize VertexCount,
    const std::vector<u16>* JointRemap
) {
    std::vector<asset::SkinnedVertexBinary> Vertices(VertexCount);
    std::vector<glm::uvec4> Joints(VertexCount);
    std::vector<glm::vec4> Weights(VertexCount);
    const auto& Attributes = Primitive.attributes;
    const bool HasSkin = VisitAttribute<glm::uvec4>(
                             Gltf,
                             Attributes,
                             "JOINTS_0",
                             VertexCount,
                             [&](glm::uvec4 Value, std::size_t Vertex) {
                                 Joints[Vertex] = Value;
                             }
                         ) &&
        VisitAttribute<glm::vec4>(Gltf, Attributes, "WEIGHTS_0", VertexCount, [&](glm::vec4 Value, std::size_t Vertex) {
                             Weights[Vertex] = Value;
                         });
    if (!HasSkin) {
        return Vertices;
    }
    for (usize Vertex = 0; Vertex < VertexCount; ++Vertex) {
        glm::uvec4 VertexJoints = Joints[Vertex];
        if (JointRemap != nullptr) {
            for (i32 Component = 0; Component < 4; ++Component) {
                const u32 SkinJoint = VertexJoints[Component];
                VertexJoints[Component] = SkinJoint < JointRemap->size() ? (*JointRemap)[SkinJoint] : 0u;
            }
        }
        Vertices[Vertex] = PackSkinWeights(VertexJoints, Weights[Vertex]);
    }
    return Vertices;
}

[[nodiscard]] PrimitiveMorph ReadMorph(
    const fastgltf::Asset& Gltf,
    const fastgltf::Primitive& Primitive,
    usize VertexCount,
    usize MorphTargetCount,
    bool TurnedToEngineForward
) {
    PrimitiveMorph Morph{.VertexCount = VertexCount, .TargetMajorDeltas = {}};
    Morph.TargetMajorDeltas.resize(MorphTargetCount * VertexCount);
    const auto ToEngineDelta = [TurnedToEngineForward](glm::vec3 Value) noexcept -> std::array<f32, 3> {
        if (!core::IsFiniteVec3(Value)) {
            return {};
        }
        const core::Vec3 Engine = TurnedToEngineForward ? conventions::TurnToEngineForward(Value) : Value;
        return {
            conventions::CanonicalZero(Engine.x),
            conventions::CanonicalZero(Engine.y),
            conventions::CanonicalZero(Engine.z),
        };
    };
    for (usize Target = 0; Target < std::min(MorphTargetCount, Primitive.targets.size()); ++Target) {
        asset::MorphDeltaVertexBinary* const Deltas = Morph.TargetMajorDeltas.data() + Target * VertexCount;
        const auto& Attributes = Primitive.targets[Target];
        VisitAttribute<glm::vec3>(Gltf, Attributes, "POSITION", VertexCount, [&](glm::vec3 Value, std::size_t Vertex) {
            Deltas[Vertex].DeltaPosition = ToEngineDelta(Value);
        });
        VisitAttribute<glm::vec3>(Gltf, Attributes, "NORMAL", VertexCount, [&](glm::vec3 Value, std::size_t Vertex) {
            Deltas[Vertex].DeltaNormal = ToEngineDelta(Value);
        });
    }
    return Morph;
}

[[nodiscard]] std::vector<asset::MorphDeltaVertexBinary> PackMorphDeltas(
    const std::vector<PrimitiveMorph>& Morphs,
    usize MorphTargetCount,
    usize MeshVertexCount
) {
    std::vector<asset::MorphDeltaVertexBinary> Deltas(MorphTargetCount * MeshVertexCount);
    usize FirstVertex = 0;
    for (const PrimitiveMorph& Morph : Morphs) {
        for (usize Target = 0; Target < MorphTargetCount; ++Target) {
            std::copy_n(
                Morph.TargetMajorDeltas.data() + Target * Morph.VertexCount,
                Morph.VertexCount,
                Deltas.data() + Target * MeshVertexCount + FirstVertex
            );
        }
        FirstVertex += Morph.VertexCount;
    }
    return Deltas;
}

[[nodiscard]] u32 FindVertexFlags(const fastgltf::Mesh& Mesh) {
    u32 Flags = asset::MeshVertexFlags::None;
    for (const fastgltf::Primitive& Primitive : Mesh.primitives) {
        if (Primitive.type != fastgltf::PrimitiveType::Triangles) {
            continue;
        }
        const auto Has = [&Primitive](std::string_view Name) {
            return Primitive.findAttribute(Name) != Primitive.attributes.cend();
        };
        if (Has("COLOR_0")) {
            Flags |= asset::MeshVertexFlags::HasColor0 | asset::MeshVertexFlags::HasExtraStream;
        }
        if (Has("TEXCOORD_1")) {
            Flags |= asset::MeshVertexFlags::HasTextureCoordinate1 | asset::MeshVertexFlags::HasExtraStream;
        }
        if (Has("JOINTS_0") && Has("WEIGHTS_0")) {
            Flags |= asset::MeshVertexFlags::HasSkinning;
        }
        if (!Primitive.targets.empty()) {
            Flags |= asset::MeshVertexFlags::HasMorphTargets;
        }
    }
    return Flags;
}

[[nodiscard]] usize CountMorphTargets(const fastgltf::Mesh& Mesh) {
    constexpr usize MaxMorphTargets = 512;
    usize Count = 0;
    for (const fastgltf::Primitive& Primitive : Mesh.primitives) {
        if (Primitive.type == fastgltf::PrimitiveType::Triangles) {
            Count = std::max(Count, Primitive.targets.size());
        }
    }
    return std::min(Count, MaxMorphTargets);
}

}  // namespace

struct MeshCookWork {
    RawMeshCookInput Mesh;
    usize MorphTargetCount = 0;
    std::vector<PrimitiveMorph> PrimitiveMorphs;
    const std::vector<u16>* JointRemap = nullptr;
    EmissionSum Emission;
    bool UsesToonMaterial = false;

    [[nodiscard]] bool Has(u32 VertexFlag) const noexcept {
        return (Mesh.VertexFlags & VertexFlag) != 0u;
    }
};

core::Result<void> GltfCookJob::CookMeshes() {
    CookedMeshPaths.assign(Gltf.meshes.size(), std::string{});
    CookedMeshMorphNames.assign(Gltf.meshes.size(), std::vector<std::string>{});
    for (usize MeshIndex = 0; MeshIndex < Gltf.meshes.size(); ++MeshIndex) {
        if (core::Result<void> Step = CookMesh(MeshIndex); !Step) {
            return Step;
        }
    }
    return {};
}

void GltfCookJob::NameMorphTargets(usize MeshIndex, usize MorphTargetCount, RawMeshCookInput& Mesh) const {
    Mesh.MorphTargetNames.resize(MorphTargetCount);
    for (usize Target = 0; Target < MorphTargetCount; ++Target) {
        Mesh.MorphTargetNames[Target] = std::format("morph_{}", Target);
    }
    if (MeshIndex < VrmMeta.MeshMorphTargetNames.size()) {
        const std::vector<std::string>& Names = VrmMeta.MeshMorphTargetNames[MeshIndex];
        for (usize Target = 0; Target < std::min(MorphTargetCount, Names.size()); ++Target) {
            if (!Names[Target].empty()) {
                Mesh.MorphTargetNames[Target] = Names[Target];
            }
        }
    }
    if (MeshIndex < VrmMeta.MeshDefaultMorphWeights.size()) {
        Mesh.DefaultMorphWeights = VrmMeta.MeshDefaultMorphWeights[MeshIndex];
    }
    Mesh.DefaultMorphWeights.resize(MorphTargetCount, 0.0f);
}

core::Result<void> GltfCookJob::CookMesh(usize MeshIndex) {
    const fastgltf::Mesh& SourceMesh = Gltf.meshes[MeshIndex];
    MeshCookWork Work;
    RawMeshCookInput& Mesh = Work.Mesh;
    Mesh.VertexFlags = FindVertexFlags(SourceMesh);
    Work.MorphTargetCount = CountMorphTargets(SourceMesh);
    NameMorphTargets(MeshIndex, Work.MorphTargetCount, Mesh);
    CookedMeshMorphNames[MeshIndex] = Mesh.MorphTargetNames;
    const i32 SkinOfNode = MeshIndex < MeshToSkinIndex.size() ? MeshToSkinIndex[MeshIndex] : -1;
    if (const auto Skin = static_cast<usize>(std::max(SkinOfNode, 0)); Skin < SkinJointRemap.size()) {
        Work.JointRemap = &SkinJointRemap[Skin];
    }

    for (const fastgltf::Primitive& Primitive : SourceMesh.primitives) {
        if (core::Result<void> Step = AppendPrimitive(Primitive, Work); !Step) {
            return Step;
        }
    }
    if (Mesh.Vertices.empty() || Mesh.Indices.empty()) {
        return {};
    }

    if (const EmissionSum& Emission = Work.Emission; Emission.SquaredLuminanceM2 > 0.0f) {
        const f32 LuminanceM2 = glm::dot(Emission.NitsM2, LuminanceWeights);
        Mesh.Emission = {
            .NitsM2 = {Emission.NitsM2.x, Emission.NitsM2.y, Emission.NitsM2.z},
            .AreaM2 = LuminanceM2 * LuminanceM2 / Emission.SquaredLuminanceM2,
        };
    }
    if (Work.UsesToonMaterial || Sidecar.OutlineNormals) {
        ComputeSmoothedOutlineNormals(Mesh);
    }
    Mesh.MorphDeltas = PackMorphDeltas(Work.PrimitiveMorphs, Work.MorphTargetCount, Mesh.Vertices.size());

    const std::string LogicalMesh = CookedMeshKey(Prefix, MeshIndex);
    const core::Result<CookedMesh> Cooked = CookMeshData(Mesh, core::Uuid::FromName(LogicalMesh), Options.GenerateLods);
    if (!Cooked) {
        return core::Fail(Cooked.error());
    }
    if (core::Result<void> Saved =
            SaveCookedContainer(LogicalMesh, asset::AssetKind::Mesh, Cooked->ContentHash, Cooked->ContainerBytes);
        !Saved) {
        return Saved;
    }
    ++Summary.MeshesCooked;
    CookedMeshPaths[MeshIndex] = LogicalMesh;
    return {};
}

core::Result<u32> GltfCookJob::AddMaterialSlot(const fastgltf::Primitive& Primitive, MeshCookWork& Work) {
    std::string Path;
    if (Primitive.materialIndex.has_value() && *Primitive.materialIndex < MaterialResultPaths.size()) {
        const usize Material = *Primitive.materialIndex;
        Path = MaterialResultPaths[Material];
        if (Material < MaterialResultIsToon.size() && MaterialResultIsToon[Material]) {
            Work.UsesToonMaterial = true;
        }
    } else {
        core::Result<std::string> Default = EnsureDefaultMaterialPath();
        if (!Default) {
            return core::Fail(std::move(Default).error());
        }
        Path = *std::move(Default);
    }
    std::vector<std::string>& Slots = Work.Mesh.MaterialSlotPaths;
    const auto Slot = static_cast<u32>(std::ranges::find(Slots, Path) - Slots.begin());
    if (Slot == Slots.size()) {
        Slots.push_back(std::move(Path));
    }
    return Slot;
}

void GltfCookJob::AddEmission(
    const fastgltf::Primitive& Primitive,
    std::span<const asset::PbrStaticVertex> Vertices,
    std::span<const u32> Indices,
    EmissionSum& Sum
) {
    if (!Primitive.materialIndex.has_value()) {
        return;
    }
    const fastgltf::Material& Material = Gltf.materials[*Primitive.materialIndex];
    const core::Vec3 Nits =
        core::Vec3{Material.emissiveFactor[0], Material.emissiveFactor[1], Material.emissiveFactor[2]} *
        static_cast<f32>(Material.emissiveStrength);
    if (Nits == core::Vec3{0.0f}) {
        return;
    }
    const DecodedImageRgba* Image = Material.emissiveTexture.has_value()
        ? TryGetDecodedGltfTextureImage(Material.emissiveTexture->textureIndex)
        : nullptr;
    const f32 Luminance = glm::dot(Nits, LuminanceWeights);
    const f32 Sides = Material.doubleSided ? 2.0f : 1.0f;
    for (usize First = 0; First + 2 < Indices.size(); First += 3) {
        const asset::PbrStaticVertex& A = Vertices[Indices[First]];
        const asset::PbrStaticVertex& B = Vertices[Indices[First + 1]];
        const asset::PbrStaticVertex& C = Vertices[Indices[First + 2]];
        const core::Vec3 Origin = glm::make_vec3(A.Position.data());
        const core::Vec3 Normal =
            glm::cross(glm::make_vec3(B.Position.data()) - Origin, glm::make_vec3(C.Position.data()) - Origin);
        const f32 AreaM2 = 0.5f * glm::length(Normal) * Sides;
        const EmissionSum Triangle = (Image == nullptr || Image->PixelsRgba8.empty())
            ? EmissionSum{.NitsM2 = Nits, .SquaredLuminanceM2 = Luminance * Luminance}
            : SampleTriangle(
                  *Image,
                  Nits,
                  glm::make_vec2(A.Uv0.data()),
                  glm::make_vec2(B.Uv0.data()),
                  glm::make_vec2(C.Uv0.data())
              );
        Sum.NitsM2 += Triangle.NitsM2 * AreaM2;
        Sum.SquaredLuminanceM2 += Triangle.SquaredLuminanceM2 * AreaM2;
    }
}

core::Result<void> GltfCookJob::AppendPrimitive(const fastgltf::Primitive& Primitive, MeshCookWork& Work) {
    const std::optional<PrimitiveAccessors> Accessors = FindTriangleAccessors(Gltf, Primitive);
    if (!Accessors.has_value()) {
        return {};
    }
    const usize VertexCount = Accessors->Positions->count;
    std::vector<u32> Indices(Accessors->Indices->count);
    fastgltf::iterateAccessorWithIndex<u32>(Gltf, *Accessors->Indices, [&](u32 Value, std::size_t Index) {
        Indices[Index] = Value;
    });
    std::vector<asset::PbrStaticVertex> Vertices = ReadVertices(Gltf, Primitive, VertexCount, Indices);
    if (TurnedToEngineForward) {
        const auto Turn = [](auto& Xyz) noexcept {
            const core::Vec3 Turned = conventions::TurnToEngineForward(core::Vec3{Xyz[0], Xyz[1], Xyz[2]});
            Xyz[0] = Turned.x;
            Xyz[2] = Turned.z;
        };
        for (asset::PbrStaticVertex& Vertex : Vertices) {
            Turn(Vertex.Position);
            Turn(Vertex.Normal);
            Turn(Vertex.Tangent);
        }
    }
    const core::Result<u32> MaterialSlot = AddMaterialSlot(Primitive, Work);
    if (!MaterialSlot) {
        return core::Fail(MaterialSlot.error());
    }

    AddEmission(Primitive, Vertices, Indices, Work.Emission);

    RawMeshCookInput& Mesh = Work.Mesh;
    const auto FirstVertex = static_cast<u32>(Mesh.Vertices.size());
    Mesh.Submeshes.push_back(
        RawSubmeshInput{
            .FirstIndex = static_cast<u32>(Mesh.Indices.size()),
            .IndexCount = static_cast<u32>(Indices.size()),
            .MaterialSlot = *MaterialSlot,
        }
    );
    for (const u32 Index : Indices) {
        Mesh.Indices.push_back(FirstVertex + Index);
    }
    Append(Mesh.Vertices, Vertices);
    if (Work.Has(asset::MeshVertexFlags::HasExtraStream)) {
        Append(Mesh.ExtraVertices, ReadExtraVertices(Gltf, Primitive, VertexCount));
    }
    if (Work.Has(asset::MeshVertexFlags::HasSkinning)) {
        Append(Mesh.SkinVertices, ReadSkinVertices(Gltf, Primitive, VertexCount, Work.JointRemap));
    }
    if (Work.MorphTargetCount > 0) {
        Work.PrimitiveMorphs.push_back(
            ReadMorph(Gltf, Primitive, VertexCount, Work.MorphTargetCount, TurnedToEngineForward)
        );
    }
    return {};
}

}  // namespace plana::cooker
