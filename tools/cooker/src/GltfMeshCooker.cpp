#include <algorithm>
#include <array>
#include <cmath>
#include <format>
#include <iterator>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "CookerFiles.h"
#include "GltfCookJob.h"
#include "plana/cooker/GltfCooker.h"
#include "plana/cooker/SourceConventions.h"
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

}  // namespace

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

core::Result<void> GltfCookJob::CookMesh(usize MeshIndex) {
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
        if (core::Result<void> Step = AppendPrimitive(
                Primitive,
                UseExtraStream,
                AnyHasSkin,
                MaxMorphTargets,
                EffectiveSkinIndex,
                MeshIn,
                PrimitiveMorphChunks,
                MeshUsesToonMaterial
            );
            !Step) {
            return Step;
        }
    }

    if (MeshIn.Vertices.empty() || MeshIn.Indices.empty()) {
        return {};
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
                std::copy_n(
                    PMorph.TargetMajorDeltas.begin() + static_cast<std::ptrdiff_t>(TIndex * PMorph.VertexCount),
                    PMorph.VertexCount,
                    MeshIn.MorphDeltas.begin() +
                        static_cast<std::ptrdiff_t>(TIndex * MeshIn.Vertices.size() + RunningVertexBase)
                );
            }
            RunningVertexBase += PMorph.VertexCount;
        }
    }

    const std::string LogicalMesh = CookedMeshKey(Prefix, MeshIndex);
    const core::Result<CookedMesh> MeshResult =
        CookMeshData(MeshIn, core::Uuid::FromName(LogicalMesh), Options.GenerateLods);
    if (!MeshResult) {
        return core::Fail(MeshResult.error());
    }
    if (core::Result<void> Step = SaveCookedContainer(
            LogicalMesh,
            asset::AssetKind::Mesh,
            MeshResult->ContentHash,
            MeshResult->ContainerBytes
        );
        !Step) {
        return Step;
    }
    ++Summary.MeshesCooked;
    CookedMeshPaths[MeshIndex] = LogicalMesh;
    return {};
}

core::Result<void> GltfCookJob::AppendPrimitive(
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
        return {};
    }
    const auto PositionAttribute = Primitive.findAttribute("POSITION");
    if (PositionAttribute == Primitive.attributes.cend() || !Primitive.indicesAccessor.has_value() ||
        PositionAttribute->accessorIndex >= Gltf.accessors.size() ||
        *Primitive.indicesAccessor >= Gltf.accessors.size()) {
        return {};
    }

    const fastgltf::Accessor& PositionAccessor = Gltf.accessors[PositionAttribute->accessorIndex];
    const fastgltf::Accessor& IndexAccessor = Gltf.accessors[*Primitive.indicesAccessor];
    if (PositionAccessor.count == 0 || PositionAccessor.type != fastgltf::AccessorType::Vec3 ||
        IndexAccessor.count < 3 || (IndexAccessor.count % 3u) != 0u ||
        IndexAccessor.type != fastgltf::AccessorType::Scalar) {
        return {};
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
        core::Result<std::string> DefaultMaterial = EnsureDefaultMaterialPath();
        if (!DefaultMaterial) {
            return core::Fail(std::move(DefaultMaterial).error());
        }
        MaterialPath = *std::move(DefaultMaterial);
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
    return {};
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

}  // namespace plana::cooker
