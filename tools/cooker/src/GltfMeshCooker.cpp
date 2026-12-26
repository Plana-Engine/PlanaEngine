#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <optional>
#include <ranges>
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
#include "plana/core/SrgbTransfer.h"

namespace plana::cooker {

namespace {

std::span<const u8, 4> TexelAt(const DecodedImageRgba& Image, core::Vec2 Uv) {
    const auto Wrap = [](f32 Coordinate, u32 Size) {
        const f32 Fraction = Coordinate - std::floor(Coordinate);
        return std::min(static_cast<u32>(Fraction * static_cast<f32>(Size)), Size - 1u);
    };
    const usize Texel = (static_cast<usize>(Wrap(Uv.y, Image.Height)) * Image.Width + Wrap(Uv.x, Image.Width)) * 4u;
    return std::span{Image.PixelsRgba8}.subspan(Texel).first<4>();
}

core::Vec3 SrgbTexelToLinear(std::span<const u8, 4> Texel) {
    return core::Vec3{
        core::SrgbByteToLinear(Texel[0]),
        core::SrgbByteToLinear(Texel[1]),
        core::SrgbByteToLinear(Texel[2]),
    };
}

constexpr core::Vec3 LuminanceWeights{0.2126f, 0.7152f, 0.0722f};

// Visits about every texel of the triangle with these UVs. Returns the share of the triangle that one visit stands for.
template <typename Visit>
f32 VisitTexels(const DecodedImageRgba& Image, core::Vec2 A, core::Vec2 B, core::Vec2 C, const Visit& OnTexel) {
    constexpr f32 MaxSteps = 512.0f;
    const core::Vec2 Size{static_cast<f32>(Image.Width), static_cast<f32>(Image.Height)};
    const f32 LongestEdge = std::max({glm::length((B - A) * Size), glm::length((C - A) * Size), 1.0f});
    const u32 Steps = static_cast<u32>(std::ceil(std::min(LongestEdge, MaxSteps)));
    for (u32 Row = 0; Row < Steps; ++Row) {
        for (u32 Column = 0; Column < Steps - Row; ++Column) {
            const f32 WeightB = (static_cast<f32>(Row) + (1.0f / 3.0f)) / static_cast<f32>(Steps);
            const f32 WeightC = (static_cast<f32>(Column) + (1.0f / 3.0f)) / static_cast<f32>(Steps);
            OnTexel(TexelAt(Image, A + (B - A) * WeightB + (C - A) * WeightC));
        }
    }
    return 2.0f / static_cast<f32>(Steps * (Steps + 1u));
}

// The emission of a triangle of 1 square meter with this sRGB texture.
EmissionSum SampleTriangle(const DecodedImageRgba& Image, core::Vec3 Nits, core::Vec2 A, core::Vec2 B, core::Vec2 C) {
    EmissionSum Sum;
    const f32 Share = VisitTexels(Image, A, B, C, [&](std::span<const u8, 4> Texel) {
        const core::Vec3 Sample = Nits * SrgbTexelToLinear(Texel);
        const f32 Luminance = glm::dot(Sample, LuminanceWeights);
        Sum.NitsM2 += Sample;
        Sum.SquaredLuminanceM2 += Luminance * Luminance;
    });
    Sum.NitsM2 *= Share;
    Sum.SquaredLuminanceM2 *= Share;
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

[[nodiscard]] core::Vec3 ToVec3(const auto& Xyz) noexcept {
    return core::Vec3{Xyz[0], Xyz[1], Xyz[2]};
}

// Calls Visit with the three vertex indices of each triangle; a triangle with an index past the vertices is left out.
template <typename VisitType>
void VisitTriangles(std::span<const u32> Indices, usize VertexCount, VisitType&& Visit) {
    for (usize First = 0; First + 2 < Indices.size(); First += 3) {
        const std::array<u32, 3> Corners{Indices[First], Indices[First + 1], Indices[First + 2]};
        if (std::ranges::max(Corners) < VertexCount) {
            Visit(Corners);
        }
    }
}

// Each vertex gets the sum of its triangles' normals, so larger triangles count more.
void GenerateNormals(std::vector<asset::PbrStaticVertex>& Vertices, std::span<const u32> Indices) {
    std::vector<core::Vec3> NormalSums(Vertices.size(), core::Vec3{0.0f});
    VisitTriangles(Indices, Vertices.size(), [&](const std::array<u32, 3>& Corners) {
        const core::Vec3 Origin = ToVec3(Vertices[Corners[0]].Position);
        const core::Vec3 FaceNormal =
            glm::cross(ToVec3(Vertices[Corners[1]].Position) - Origin, ToVec3(Vertices[Corners[2]].Position) - Origin);
        for (const u32 Corner : Corners) {
            NormalSums[Corner] += FaceNormal;
        }
    });
    for (usize Index = 0; Index < Vertices.size(); ++Index) {
        const core::Vec3 Normal = core::SafeNormalize(NormalSums[Index], core::Axis::Up);
        Vertices[Index].Normal = {Normal.x, Normal.y, Normal.z};
    }
}

[[nodiscard]] std::array<f32, 4> MakeTangent(
    const core::Vec3& Normal,
    const core::Vec3& AlongU,
    const core::Vec3& AlongV
) {
    core::Vec3 Tangent = AlongU - Normal * glm::dot(Normal, AlongU);
    const f32 LengthSquared = glm::dot(Tangent, Tangent);
    if (LengthSquared <= 1e-8f) {
        const core::Vec3 Axis = (std::abs(Normal.y) < 0.99f) ? core::Axis::Up : core::Axis::Right;
        const core::Vec3 AnyTangent = glm::normalize(glm::cross(Axis, Normal));
        return {AnyTangent.x, AnyTangent.y, AnyTangent.z, 1.0f};
    }
    Tangent /= std::sqrt(LengthSquared);
    // glTF 2.0 UV (0,0) is top-left (+V points down), whereas OpenGL normal map +Y
    // bitangent points up (-dP/dv).
    const f32 Handedness = (glm::dot(glm::cross(Normal, Tangent), AlongV) > 0.0f) ? -1.0f : 1.0f;
    return {Tangent.x, Tangent.y, Tangent.z, Handedness};
}

void GenerateTangents(std::vector<asset::PbrStaticVertex>& Vertices, std::span<const u32> Indices) {
    std::vector<core::Vec3> SumsAlongU(Vertices.size(), core::Vec3{0.0f});
    std::vector<core::Vec3> SumsAlongV(Vertices.size(), core::Vec3{0.0f});
    VisitTriangles(Indices, Vertices.size(), [&](const std::array<u32, 3>& Corners) {
        const asset::PbrStaticVertex& Origin = Vertices[Corners[0]];
        const asset::PbrStaticVertex& Second = Vertices[Corners[1]];
        const asset::PbrStaticVertex& Third = Vertices[Corners[2]];
        const core::Vec3 Edge1 = ToVec3(Second.Position) - ToVec3(Origin.Position);
        const core::Vec3 Edge2 = ToVec3(Third.Position) - ToVec3(Origin.Position);
        const core::Vec2 Uv1{Second.Uv0[0] - Origin.Uv0[0], Second.Uv0[1] - Origin.Uv0[1]};
        const core::Vec2 Uv2{Third.Uv0[0] - Origin.Uv0[0], Third.Uv0[1] - Origin.Uv0[1]};
        const f32 Determinant = Uv1.x * Uv2.y - Uv2.x * Uv1.y;
        if (std::abs(Determinant) < 1e-8f) {
            return;
        }
        const f32 InverseDeterminant = 1.0f / Determinant;
        const core::Vec3 AlongU = (Edge1 * Uv2.y - Edge2 * Uv1.y) * InverseDeterminant;
        const core::Vec3 AlongV = (Edge2 * Uv1.x - Edge1 * Uv2.x) * InverseDeterminant;
        for (const u32 Corner : Corners) {
            SumsAlongU[Corner] += AlongU;
            SumsAlongV[Corner] += AlongV;
        }
    });
    for (usize Index = 0; Index < Vertices.size(); ++Index) {
        Vertices[Index].Tangent = MakeTangent(ToVec3(Vertices[Index].Normal), SumsAlongU[Index], SumsAlongV[Index]);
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

[[nodiscard]] std::vector<u32> ReadIndices(const fastgltf::Asset& Gltf, const fastgltf::Accessor& Accessor) {
    std::vector<u32> Indices(Accessor.count);
    fastgltf::iterateAccessorWithIndex<u32>(Gltf, Accessor, [&](u32 Value, std::size_t Index) {
        Indices[Index] = Value;
    });
    return Indices;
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
    if (!HasNormals) {
        GenerateNormals(Vertices, Indices);
    }
    if (!HasTangents) {
        GenerateTangents(Vertices, Indices);
    }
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

// Where each vertex lies on its iris: (0, 0) is the middle, 1 the rim, +X the character's right and +Y up.
void MeasureIrises(
    std::span<const asset::PbrStaticVertex> Vertices,
    std::span<const u32> Indices,
    std::span<asset::ExtraMeshVertex> Out
) {
    for (const bool RightSide : {false, true}) {
        core::Vec2 Low{std::numeric_limits<f32>::max()};
        core::Vec2 High{std::numeric_limits<f32>::lowest()};
        const auto IsHere = [&](u32 Vertex) {
            return (Vertices[Vertex].Position[0] > 0.0f) == RightSide;
        };
        for (const u32 Vertex : Indices) {
            if (IsHere(Vertex)) {
                const core::Vec2 Position{Vertices[Vertex].Position[0], Vertices[Vertex].Position[1]};
                Low = glm::min(Low, Position);
                High = glm::max(High, Position);
            }
        }
        const core::Vec2 HalfSize = glm::max((High - Low) * 0.5f, core::Vec2{1e-6f});
        for (const u32 Vertex : Indices) {
            if (IsHere(Vertex)) {
                const core::Vec2 Position{Vertices[Vertex].Position[0], Vertices[Vertex].Position[1]};
                const core::Vec2 OnIris = (Position - (Low + High) * 0.5f) / HalfSize;
                Out[Vertex].Uv1 = {OnIris.x, OnIris.y};
            }
        }
    }
}

[[nodiscard]] std::vector<asset::SkinnedVertexBinary> ReadSkinVertices(
    const fastgltf::Asset& Gltf,
    const fastgltf::Primitive& Primitive,
    usize VertexCount,
    const SkinBinding* Skin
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
        if (Skin != nullptr) {
            for (i32 Component = 0; Component < 4; ++Component) {
                const u32 SkinJoint = VertexJoints[Component];
                VertexJoints[Component] =
                    SkinJoint < Skin->SkeletonJoints.size() ? Skin->SkeletonJoints[SkinJoint] : 0u;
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

// Moves a skin's vertices and morph deltas to model space, with the same matrix rules as DeformMesh.slang so that the
// skinned result stays the same.
void MoveToModelSpace(
    std::span<const core::Mat4> JointToModel,
    std::span<const asset::SkinnedVertexBinary> SkinVertices,
    std::span<asset::PbrStaticVertex> Vertices,
    std::span<asset::MorphDeltaVertexBinary> TargetMajorDeltas
) {
    const auto Move = [](const core::Mat3& Matrix, auto& Xyz) {
        const core::Vec3 Moved = Matrix * ToVec3(Xyz);
        Xyz = {Moved.x, Moved.y, Moved.z};
    };
    for (usize Index = 0; Index < Vertices.size(); ++Index) {
        core::Mat4 ToModel{0.0f};
        for (usize Influence = 0; Influence < 4u; ++Influence) {
            const f32 Weight = static_cast<f32>(SkinVertices[Index].WeightsUnorm16[Influence]) / 65535.0f;
            ToModel += JointToModel[SkinVertices[Index].JointIndices[Influence]] * Weight;
        }
        const core::Mat3 Linear{ToModel};
        const core::Mat3 Cofactors{
            glm::cross(Linear[1], Linear[2]),
            glm::cross(Linear[2], Linear[0]),
            glm::cross(Linear[0], Linear[1]),
        };
        const f32 Determinant = glm::dot(Linear[0], Cofactors[0]);
        if (!std::isnormal(Determinant)) {
            continue;
        }
        // Without the scale, so that a morph's normal delta still fits its unit normal.
        const core::Mat3 NormalToModel = Cofactors / std::cbrt(Determinant * Determinant);

        asset::PbrStaticVertex& Vertex = Vertices[Index];
        const core::Vec3 Position{ToModel * core::Vec4{ToVec3(Vertex.Position), 1.0f}};
        const core::Vec3 Normal = core::SafeNormalize(NormalToModel * ToVec3(Vertex.Normal), core::Axis::Up);
        const core::Vec3 Tangent = core::SafeNormalize(Linear * ToVec3(Vertex.Tangent), core::Axis::Right);
        Vertex.Position = {Position.x, Position.y, Position.z};
        Vertex.Normal = {Normal.x, Normal.y, Normal.z};
        Vertex.Tangent = {
            Tangent.x,
            Tangent.y,
            Tangent.z,
            Determinant < 0.0f ? -Vertex.Tangent[3] : Vertex.Tangent[3],
        };
        for (usize Delta = Index; Delta < TargetMajorDeltas.size(); Delta += Vertices.size()) {
            Move(Linear, TargetMajorDeltas[Delta].DeltaPosition);
            Move(NormalToModel, TargetMajorDeltas[Delta].DeltaNormal);
        }
    }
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
    // Null for a mesh that a node's own transform draws.
    const SkinBinding* Skin = nullptr;
    EmissionSum Emission;
    bool UsesToonMaterial = false;

    [[nodiscard]] bool Has(u32 VertexFlag) const noexcept {
        return (Mesh.VertexFlags & VertexFlag) != 0u;
    }
};

core::Result<void> GltfCookJob::ReadMeshes() {
    CookedMeshes.resize(Gltf.meshes.size());
    RawMeshes.resize(Gltf.meshes.size());
    for (usize MeshIndex = 0; MeshIndex < Gltf.meshes.size(); ++MeshIndex) {
        if (core::Result<void> Step = ReadMesh(MeshIndex); !Step) {
            return Step;
        }
    }
    return {};
}

void GltfCookJob::NameMorphTargets(usize MeshIndex, usize MorphTargetCount, RawMeshCookInput& Mesh) const {
    if (MeshIndex < VrmMeta.MeshMorphTargetNames.size()) {
        Mesh.MorphTargetNames = VrmMeta.MeshMorphTargetNames[MeshIndex];
        Mesh.DefaultMorphWeights = VrmMeta.MeshDefaultMorphWeights[MeshIndex];
    }
    Mesh.MorphTargetNames.resize(MorphTargetCount);
    Mesh.DefaultMorphWeights.resize(MorphTargetCount, 0.0f);
    for (const auto& [Target, Name] : std::views::enumerate(Mesh.MorphTargetNames)) {
        if (Name.empty()) {
            Name = std::format("morph_{}", Target);
        }
    }
}

core::Result<void> GltfCookJob::ReadMesh(usize MeshIndex) {
    const fastgltf::Mesh& SourceMesh = Gltf.meshes[MeshIndex];
    MeshCookWork Work;
    RawMeshCookInput& Mesh = Work.Mesh;
    Mesh.VertexFlags = FindVertexFlags(SourceMesh);
    if (std::ranges::any_of(SourceMesh.primitives, [this](const auto& Primitive) {
            return IsIris(Primitive);
        })) {
        Mesh.VertexFlags |= asset::MeshVertexFlags::HasTextureCoordinate1 | asset::MeshVertexFlags::HasExtraStream;
    }
    Work.MorphTargetCount = CountMorphTargets(SourceMesh);
    NameMorphTargets(MeshIndex, Work.MorphTargetCount, Mesh);
    CookedMeshes[MeshIndex].MorphNames = Mesh.MorphTargetNames;
    if (const std::optional<usize> Skin = MeshToSkinIndex[MeshIndex]) {
        Work.Skin = &SkinBindings[*Skin];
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

    CookedMeshes[MeshIndex].LogicalPath = CookedMeshKey(Prefix, MeshIndex);
    RawMeshes[MeshIndex] = std::move(Mesh);
    return {};
}

core::Result<void> GltfCookJob::SaveMeshes() {
    for (usize MeshIndex = 0; MeshIndex < RawMeshes.size(); ++MeshIndex) {
        const std::string& LogicalMesh = CookedMeshes[MeshIndex].LogicalPath;
        if (LogicalMesh.empty()) {
            continue;
        }
        const RawMeshCookInput Mesh = std::move(RawMeshes[MeshIndex]);
        const core::Result<CookedMesh> Cooked =
            CookMeshData(Mesh, core::Uuid::FromName(LogicalMesh), Options.GenerateLods);
        if (!Cooked) {
            return core::Fail(Cooked.error());
        }
        if (core::Result<void> Saved =
                SaveCookedContainer(LogicalMesh, asset::AssetKind::Mesh, Cooked->ContentHash, Cooked->ContainerBytes);
            !Saved) {
            return Saved;
        }
        ++Summary.MeshesCooked;
    }
    return {};
}

std::vector<UvVertex> GltfCookJob::ReadTriangles(usize MaterialIndex) const {
    std::vector<UvVertex> Triangles;
    for (const fastgltf::Mesh& Mesh : Gltf.meshes) {
        for (const fastgltf::Primitive& Primitive : Mesh.primitives) {
            const std::optional<PrimitiveAccessors> Accessors = FindTriangleAccessors(Gltf, Primitive);
            if (Primitive.materialIndex != MaterialIndex || !Accessors) {
                continue;
            }
            std::vector<UvVertex> Vertices(Accessors->Positions->count);
            VisitAttribute<glm::vec3>(
                Gltf,
                Primitive.attributes,
                "POSITION",
                Vertices.size(),
                [&](glm::vec3 Value, std::size_t Vertex) {
                    Vertices[Vertex].PositionM =
                        TurnedToEngineForward ? conventions::TurnToEngineForward(Value) : core::Vec3{Value};
                }
            );
            VisitAttribute<glm::vec2>(
                Gltf,
                Primitive.attributes,
                "TEXCOORD_0",
                Vertices.size(),
                [&](glm::vec2 Value, std::size_t Vertex) {
                    Vertices[Vertex].Uv = Value;
                }
            );
            for (const u32 Index : ReadIndices(Gltf, *Accessors->Indices)) {
                if (Index < Vertices.size()) {
                    Triangles.push_back(Vertices[Index]);
                }
            }
        }
    }
    return Triangles;
}

bool GltfCookJob::IsIris(const fastgltf::Primitive& Primitive) const {
    return Primitive.materialIndex.has_value() && *Primitive.materialIndex < CookedMaterials.size() &&
        CookedMaterials[*Primitive.materialIndex].IsIris;
}

core::Result<u32> GltfCookJob::AddMaterialSlot(const fastgltf::Primitive& Primitive, MeshCookWork& Work) {
    std::string Path;
    if (Primitive.materialIndex.has_value() && *Primitive.materialIndex < CookedMaterials.size()) {
        const CookedGltfMaterial& Material = CookedMaterials[*Primitive.materialIndex];
        Path = Material.LogicalPath;
        Work.UsesToonMaterial |= Material.IsToon;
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

core::Result<void> GltfCookJob::AddEmission(
    const fastgltf::Primitive& Primitive,
    std::span<const asset::PbrStaticVertex> Vertices,
    std::span<const u32> Indices,
    EmissionSum& Sum
) {
    if (!Primitive.materialIndex.has_value()) {
        return {};
    }
    const fastgltf::Material& Material = Gltf.materials[*Primitive.materialIndex];
    const core::Vec3 Nits =
        core::Vec3{Material.emissiveFactor[0], Material.emissiveFactor[1], Material.emissiveFactor[2]} *
        static_cast<f32>(Material.emissiveStrength);
    if (Nits == core::Vec3{0.0f}) {
        return {};
    }
    const DecodedImageRgba* Image = nullptr;
    if (Material.emissiveTexture.has_value()) {
        const core::Result<const DecodedImageRgba*> Decoded =
            DecodeGltfTextureImage(Material.emissiveTexture->textureIndex);
        if (!Decoded) {
            return core::Fail(Decoded.error());
        }
        Image = *Decoded;
    }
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
    return {};
}

core::Result<std::vector<f32>> GltfCookJob::DrawnShares(
    const fastgltf::Primitive& Primitive,
    std::span<const asset::PbrStaticVertex> Vertices,
    std::span<const u32> Indices
) {
    std::vector<f32> Shares(Indices.size() / 3u, 1.0f);
    if (!Primitive.materialIndex.has_value()) {
        return Shares;
    }
    const std::optional<f32> Cutoff = CookedMaterials[*Primitive.materialIndex].AlphaCutoff;
    const auto& BaseColor = Gltf.materials[*Primitive.materialIndex].pbrData.baseColorTexture;
    if (!Cutoff.has_value() || !BaseColor.has_value()) {
        return Shares;
    }
    const core::Result<const DecodedImageRgba*> Image = DecodeGltfTextureImage(BaseColor->textureIndex);
    if (!Image) {
        return core::Fail(Image.error());
    }
    if (*Image == nullptr || (*Image)->PixelsRgba8.empty()) {
        return Shares;
    }
    const auto UvOf = [&](u32 Index) {
        return glm::make_vec2(Vertices[Index].Uv0.data());
    };
    for (const auto& [Share, Corners] : std::views::zip(Shares, Indices | std::views::chunk(3))) {
        f32 Drawn = 0.0f;
        const f32 TexelShare = VisitTexels(
            **Image,
            UvOf(Corners[0]),
            UvOf(Corners[1]),
            UvOf(Corners[2]),
            [&](std::span<const u8, 4> Texel) {
                Drawn += static_cast<f32>(Texel[3]) >= *Cutoff * 255.0f ? 1.0f : 0.0f;
            }
        );
        Share = Drawn * TexelShare;
    }
    return Shares;
}

core::Result<void> GltfCookJob::AppendPrimitive(const fastgltf::Primitive& Primitive, MeshCookWork& Work) {
    const std::optional<PrimitiveAccessors> Accessors = FindTriangleAccessors(Gltf, Primitive);
    if (!Accessors.has_value()) {
        return {};
    }
    const usize VertexCount = Accessors->Positions->count;
    const std::vector<u32> Indices = ReadIndices(Gltf, *Accessors->Indices);
    std::vector<asset::PbrStaticVertex> Vertices = ReadVertices(Gltf, Primitive, VertexCount, Indices);
    if (TurnedToEngineForward) {
        const auto Turn = [](auto& Xyz) noexcept {
            const core::Vec3 Turned = conventions::TurnToEngineForward(ToVec3(Xyz));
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

    if (core::Result<void> Added = AddEmission(Primitive, Vertices, Indices, Work.Emission); !Added) {
        return Added;
    }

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
    PrimitiveMorph Morph = ReadMorph(Gltf, Primitive, VertexCount, Work.MorphTargetCount, TurnedToEngineForward);
    if (Work.Has(asset::MeshVertexFlags::HasSkinning)) {
        const std::vector<asset::SkinnedVertexBinary> SkinVertices =
            ReadSkinVertices(Gltf, Primitive, VertexCount, Work.Skin);
        if (Work.Skin != nullptr && !Work.Skin->JointToModel.empty()) {
            MoveToModelSpace(Work.Skin->JointToModel, SkinVertices, Vertices, Morph.TargetMajorDeltas);
        }
        const core::Result<std::vector<f32>> Shares = DrawnShares(Primitive, Vertices, Indices);
        if (!Shares) {
            return core::Fail(Shares.error());
        }
        AppendBodyPoints(Vertices, SkinVertices, Indices, *Shares, BodyPoints);
        Append(Mesh.SkinVertices, SkinVertices);
    }
    Append(Mesh.Vertices, Vertices);
    if (Work.Has(asset::MeshVertexFlags::HasExtraStream)) {
        std::vector<asset::ExtraMeshVertex> ExtraVertices = ReadExtraVertices(Gltf, Primitive, VertexCount);
        if (IsIris(Primitive)) {
            MeasureIrises(Vertices, Indices, ExtraVertices);
        }
        Append(Mesh.ExtraVertices, ExtraVertices);
    }
    Work.PrimitiveMorphs.push_back(std::move(Morph));
    return {};
}

}  // namespace plana::cooker
