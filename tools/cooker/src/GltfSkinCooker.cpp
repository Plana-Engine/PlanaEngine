#include <algorithm>
#include <filesystem>
#include <format>
#include <string>
#include <utility>
#include <vector>

#include "CookerFiles.h"
#include "GltfCookJob.h"
#include "SkeletonJointOrder.h"
#include "plana/asset/MmdRig.h"
#include "plana/cooker/GltfCooker.h"
#include "plana/cooker/HumanoidAutoMapper.h"
#include "plana/cooker/MmdRigCooker.h"
#include "plana/cooker/SourceConventions.h"
#include "plana/cooker/SpringBoneCooker.h"
#include "plana/core/ByteIo.h"
#include "plana/core/Log.h"
#include "plana/core/Math.h"

namespace plana::cooker {

namespace {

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

}  // namespace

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
            .Payload = core::BytesOf(Hdr),
        }
    );
    Chunks.push_back(
        asset::AssetChunkWriteInput{
            .ChunkId = asset::ChunkSkeletonJoints,
            .Payload = core::BytesOfArray(JointBins),
        }
    );
    if (!NameBlob.empty()) {
        Chunks.push_back(
            asset::AssetChunkWriteInput{
                .ChunkId = asset::ChunkSkeletonNames,
                .Payload = core::TextBytes(NameBlob),
            }
        );
    }
    const std::string RigText = Skeleton.MmdRig.IsEmpty() ? std::string{} : asset::MmdRigToJsonText(Skeleton.MmdRig);
    if (!RigText.empty()) {
        Chunks.push_back(
            asset::AssetChunkWriteInput{
                .ChunkId = asset::ChunkSkeletonMmdRig,
                .Payload = core::TextBytes(RigText),
            }
        );
    }

    core::Result<asset::SerializedAssetContainer> Container =
        asset::SerializeAssetContainer(asset::AssetKind::Skeleton, SourceHash, Chunks);
    if (!Container) {
        return core::Fail(Container.error().WithContext("skeleton container"));
    }
    Result.ContainerBytes = std::move(Container->Bytes);
    Result.ContentHash = Container->ContentHash;
    return Result;
}

core::Result<void> GltfCookJob::AnalyzeNodesAndSkins() {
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
            return core::Fail(
                core::Error{.Code = core::ErrorCode::Unsupported, .Message = PathToUtf8(GltfPath) + ": " + LimitError}
            );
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
    return {};
}

core::Result<void> GltfCookJob::CookSkeletonAndAvatar() {
    CookedSkinPaths.assign(Gltf.skins.size(), std::string{});
    if (UnifiedJointNodes.empty()) {
        return {};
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

        // PMX conversions (scripts/content/convert_pmx_to_gltf.py) carry the MMD rig in the root extras.mmd.
        core::Result<asset::MmdRigData> MmdRig = BuildMmdRigFromGltfExtras(RawGltfJson, UnifiedNodeToJointIndex);
        if (!MmdRig) {
            return core::Fail(std::move(MmdRig).error().WithContext(PathToUtf8(GltfPath)));
        }
        SkeletonData.MmdRig = std::move(MmdRig).value();
        const core::Result<CookedSkeleton> SkeletonResult =
            CookSkeletonData(SkeletonData, core::Uuid::FromName(SkeletonData.LogicalPath));
        if (!SkeletonResult) {
            return core::Fail(SkeletonResult.error());
        }
        if (core::Result<void> Step = SaveCookedContainer(
                SkeletonData.LogicalPath,
                asset::AssetKind::Skeleton,
                SkeletonResult->ContentHash,
                SkeletonResult->ContainerBytes
            );
            !Step) {
            return Step;
        }
        ++Summary.SkeletonsCooked;

        const std::string PrimarySkeletonKey = Prefix + "/skeleton";
        CookedEntries["assets"][PrimarySkeletonKey] = CookedEntries["assets"][SkeletonData.LogicalPath];
        Summary.ModelPrefab.SkeletonLogicalPath = PrimarySkeletonKey;

        for (usize SkinIndex = 0; SkinIndex < Gltf.skins.size(); ++SkinIndex) {
            const std::string SkinAlias = std::format("{}/skeleton_{}", Prefix, SkinIndex);
            CookedEntries["assets"][SkinAlias] = CookedEntries["assets"][SkeletonData.LogicalPath];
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
                PLANA_LOG_WARN("Spring bones skipped: {}", Extracted.error().Message);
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
            if (core::Result<void> Written = WriteFileAtomic(AvatarOutPath, core::TextBytes(AvatarJsonText));
                !Written) {
                return core::Fail(Written.error().WithContext("Failed writing cooked .avatar.json"));
            }
            const std::string AvatarLogicalKey = Prefix + "/avatar";
            const std::string AvatarCookedRelative = "cooked/" + AvatarFileName;
            CookedEntries["assets"][AvatarLogicalKey] = AvatarCookedRelative;
            Summary.ModelPrefab.AvatarLogicalPath = AvatarLogicalKey;
        }
    }
    return {};
}

}  // namespace plana::cooker
