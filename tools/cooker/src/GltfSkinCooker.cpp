#include <algorithm>
#include <cmath>
#include <filesystem>
#include <format>
#include <functional>
#include <numeric>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "CookerFiles.h"
#include "GltfCookJob.h"
#include "SkeletonJointOrder.h"
#include "plana/asset/MmdRig.h"
#include "plana/cooker/ClothCooker.h"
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

[[nodiscard]] core::Mat4 ExtractNodeLocalMatrix(const fastgltf::Node& Node) {
    if (const auto* Trs = std::get_if<fastgltf::TRS>(&Node.transform)) {
        const core::Vec3 T{Trs->translation[0], Trs->translation[1], Trs->translation[2]};
        const core::Quat RawQ{Trs->rotation[3], Trs->rotation[0], Trs->rotation[1], Trs->rotation[2]};
        const f32 QLengthSquared = glm::dot(RawQ, RawQ);
        const core::Quat R = (QLengthSquared > 1e-8f) ? glm::normalize(RawQ) : core::Quat{1.0f, 0.0f, 0.0f, 0.0f};
        const core::Vec3 S{Trs->scale[0], Trs->scale[1], Trs->scale[2]};
        return core::ComposeTransform(T, R, S);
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
        Rotation3[0] = Column0 / Sx;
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
    if (!Skeleton.Cloth.IsEmpty()) {
        Chunks.push_back(
            asset::AssetChunkWriteInput{
                .ChunkId = asset::ChunkClothVertices,
                .Payload = core::BytesOfArray(Skeleton.Cloth.Vertices),
            }
        );
        Chunks.push_back(
            asset::AssetChunkWriteInput{
                .ChunkId = asset::ChunkClothIndices,
                .Payload = core::BytesOfArray(Skeleton.Cloth.Indices),
            }
        );
        Chunks.push_back(
            asset::AssetChunkWriteInput{
                .ChunkId = asset::ChunkClothUnderlay,
                .Payload = core::BytesOfArray(Skeleton.Cloth.Underlay),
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
    if (core::Result<void> Step = ReadNodes(); !Step) {
        return Step;
    }
    // glTF models face +Z; only humanoids found facing -Z (VRM 0.x, some Mixamo exports) already face the engine's
    // forward (AGENTS.md rule `axis-convention`).
    TurnedToEngineForward = Gltf.skins.empty() ||
        !HumanoidFacesNegativeZ(VrmMeta, Sidecar.HumanoidBones, NodeNames, NodeGlobalBindMatrices);
    CoordinateFix = TurnedToEngineForward ? conventions::TurnToEngineForwardMatrix() : core::Mat4{1.0f};
    return MergeSkinsIntoOneSkeleton();
}

core::Result<void> GltfCookJob::ReadNodes() {
    const usize NodeCount = Gltf.nodes.size();
    std::vector<std::vector<usize>> NodeChildren;
    NodeChildren.reserve(NodeCount);
    NodeNames.reserve(NodeCount);
    NodeLocalBindMatrices.reserve(NodeCount);
    NodeToMeshIndex.assign(NodeCount, -1);
    MeshToSkinIndex.resize(Gltf.meshes.size());
    for (usize NodeIndex = 0; NodeIndex < NodeCount; ++NodeIndex) {
        const fastgltf::Node& Node = Gltf.nodes[NodeIndex];
        NodeChildren.emplace_back(Node.children.begin(), Node.children.end());
        NodeNames.push_back(Node.name.empty() ? std::format("node_{}", NodeIndex) : std::string(Node.name));
        NodeLocalBindMatrices.push_back(ExtractNodeLocalMatrix(Node));
        if (Node.meshIndex.has_value() && *Node.meshIndex < Gltf.meshes.size()) {
            NodeToMeshIndex[NodeIndex] = static_cast<i32>(*Node.meshIndex);
            if (Node.skinIndex.has_value() && *Node.skinIndex < Gltf.skins.size()) {
                MeshToSkinIndex[*Node.meshIndex] = *Node.skinIndex;
            }
        }
    }
    core::Result<NodeTree> Tree = BuildNodeTree(NodeChildren);
    if (!Tree) {
        return core::Fail(std::move(Tree).error().WithContext(PathToUtf8(GltfPath)));
    }
    Nodes = *std::move(Tree);

    NodeGlobalBindMatrices = NodeLocalBindMatrices;
    for (const usize NodeIndex : Nodes.ParentsFirst) {
        if (const i32 Parent = Nodes.Parents[NodeIndex]; Parent >= 0) {
            NodeGlobalBindMatrices[NodeIndex] =
                NodeGlobalBindMatrices[static_cast<usize>(Parent)] * NodeLocalBindMatrices[NodeIndex];
        }
    }
    return {};
}

namespace {

// One matrix per joint of the skin; identity when the file leaves them out, as glTF 2.0 section 3.7.3.1 says.
[[nodiscard]] std::vector<core::Mat4> ReadInverseBindMatrices(const fastgltf::Asset& Gltf, const fastgltf::Skin& Skin) {
    std::vector<core::Mat4> InverseBinds(Skin.joints.size(), core::Mat4{1.0f});
    if (!Skin.inverseBindMatrices.has_value() || *Skin.inverseBindMatrices >= Gltf.accessors.size()) {
        return InverseBinds;
    }
    const fastgltf::Accessor& Matrices = Gltf.accessors[*Skin.inverseBindMatrices];
    if (Matrices.count != Skin.joints.size() || Matrices.type != fastgltf::AccessorType::Mat4) {
        return InverseBinds;
    }
    fastgltf::iterateAccessorWithIndex<glm::mat4>(Gltf, Matrices, [&](const glm::mat4& Matrix, std::size_t SkinJoint) {
        InverseBinds[SkinJoint] = Matrix;
    });
    return InverseBinds;
}

[[nodiscard]] bool IsInvertible(const core::Mat4& Matrix) {
    return std::isnormal(glm::determinant(Matrix));
}

[[nodiscard]] bool IsNearlyIdentity(const core::Mat4& Matrix) {
    constexpr f32 Tolerance = 1e-4f;
    for (i32 Column = 0; Column < 4; ++Column) {
        for (i32 Row = 0; Row < 4; ++Row) {
            const f32 Expected = Column == Row ? 1.0f : 0.0f;
            if (!(std::abs(Matrix[Column][Row] - Expected) <= Tolerance)) {
                return false;
            }
        }
    }
    return true;
}

// Where a skin's vertices stand in the model while the skeleton rests, by the skin's topmost joint. It holds the unit
// and offset the file stores the vertices in.
[[nodiscard]] core::Mat4 FindSkinPlacement(
    const std::vector<u16>& SkeletonJoints,
    const std::vector<core::Mat4>& InverseBinds,
    const std::vector<core::Mat4>& JointRest
) {
    std::optional<usize> Topmost;
    for (usize Index = 0; Index < SkeletonJoints.size(); ++Index) {
        if (IsInvertible(JointRest[SkeletonJoints[Index]] * InverseBinds[Index]) &&
            (!Topmost.has_value() || SkeletonJoints[Index] < SkeletonJoints[*Topmost])) {
            Topmost = Index;
        }
    }
    if (!Topmost.has_value()) {
        return core::Mat4{1.0f};
    }
    const core::Mat4 Placement = JointRest[SkeletonJoints[*Topmost]] * InverseBinds[*Topmost];
    return IsNearlyIdentity(Placement) ? core::Mat4{1.0f} : Placement;
}

}  // namespace

// The skeleton has one inverse bind matrix per joint, but every glTF skin brings its own, for vertices in its own unit
// and place. The skin with the most joints sets the skeleton's, moved to model space in metres; the vertices of every
// skin then move by the difference between its matrices and the skeleton's.
void GltfCookJob::PlaceSkinsInModelSpace() {
    std::vector<core::Mat4> JointRest;
    JointRest.reserve(UnifiedJointNodes.size());
    for (const usize NodeIndex : UnifiedJointNodes) {
        JointRest.push_back(CoordinateFix * NodeGlobalBindMatrices[NodeIndex]);
    }

    std::vector<usize> LargestFirst(Gltf.skins.size());
    std::ranges::iota(LargestFirst, usize{0});
    std::ranges::stable_sort(LargestFirst, std::ranges::greater{}, [this](usize Skin) {
        return Gltf.skins[Skin].joints.size();
    });
    for (const usize SkinIndex : LargestFirst) {
        const fastgltf::Skin& Skin = Gltf.skins[SkinIndex];
        SkinBinding& Binding = SkinBindings[SkinIndex];
        std::vector<core::Mat4> InverseBinds = ReadInverseBindMatrices(Gltf, Skin);
        for (core::Mat4& InverseBind : InverseBinds) {
            InverseBind = InverseBind * CoordinateFix;
        }
        const core::Mat4 FromPlacement =
            glm::inverse(FindSkinPlacement(Binding.SkeletonJoints, InverseBinds, JointRest));
        std::vector<core::Mat4> JointToModel(UnifiedJointNodes.size(), core::Mat4{1.0f});
        for (usize Index = 0; Index < Skin.joints.size(); ++Index) {
            const core::Mat4& Kept =
                NodeInverseBindMatrices.try_emplace(Skin.joints[Index], InverseBinds[Index] * FromPlacement)
                    .first->second;
            if (IsInvertible(Kept)) {
                JointToModel[Binding.SkeletonJoints[Index]] = glm::inverse(Kept) * InverseBinds[Index];
            }
        }
        if (!std::ranges::all_of(JointToModel, IsNearlyIdentity)) {
            Binding.JointToModel = std::move(JointToModel);
        }
    }
}

core::Result<void> GltfCookJob::MergeSkinsIntoOneSkeleton() {
    std::vector<std::vector<usize>> SkinJoints;
    SkinJoints.reserve(Gltf.skins.size());
    for (const fastgltf::Skin& Skin : Gltf.skins) {
        SkinJoints.emplace_back(Skin.joints.begin(), Skin.joints.end());
    }
    core::Result<SkeletonJointOrder> Order = BuildSkeletonJointOrder(
        {.Nodes = Nodes, .SkinJoints = SkinJoints, .ExtraJointNodes = VrmMeta.ExplicitBoneNodeIndices}
    );
    if (!Order) {
        return core::Fail(std::move(Order).error().WithContext(PathToUtf8(GltfPath)));
    }
    UnifiedJointNodes = std::move(Order->JointNodes);
    UnifiedNodeToJointIndex = std::move(Order->JointOfNode);

    SkinBindings.reserve(Gltf.skins.size());
    for (const std::vector<usize>& Joints : SkinJoints) {
        SkinBinding& Binding = SkinBindings.emplace_back();
        for (const usize NodeIndex : Joints) {
            Binding.SkeletonJoints.push_back(static_cast<u16>(UnifiedNodeToJointIndex.at(NodeIndex)));
        }
    }
    PlaceSkinsInModelSpace();
    // VRM humanoid bones and in-between nodes are in no skin.
    for (const usize NodeIndex : UnifiedJointNodes) {
        if (!NodeInverseBindMatrices.contains(NodeIndex)) {
            NodeInverseBindMatrices[NodeIndex] = glm::inverse(NodeGlobalBindMatrices[NodeIndex]) * CoordinateFix;
        }
    }
    return {};
}

asset::SkeletonJointDescription GltfCookJob::MakeJoint(usize NodeIndex) const {
    asset::SkeletonJointDescription Joint;
    Joint.Name = NodeNames[NodeIndex];
    Joint.InverseBindMatrix = NodeInverseBindMatrices.at(NodeIndex);

    core::Mat4 BindLocal = NodeLocalBindMatrices[NodeIndex];
    if (const auto Ancestors = RootJointAncestorPrefix.find(NodeIndex); Ancestors != RootJointAncestorPrefix.end()) {
        BindLocal = Ancestors->second * BindLocal;
    } else {
        Joint.ParentIndex = static_cast<i32>(UnifiedNodeToJointIndex.at(static_cast<usize>(Nodes.Parents[NodeIndex])));
    }
    DecomposeTrs(BindLocal, Joint.BindTranslation, Joint.BindRotation, Joint.BindScale);
    return Joint;
}

core::Result<asset::SkeletonAssetData> GltfCookJob::BuildSkeleton() {
    for (const usize NodeIndex : UnifiedJointNodes) {
        const i32 Parent = Nodes.Parents[NodeIndex];
        if (Parent < 0) {
            RootJointAncestorPrefix[NodeIndex] = CoordinateFix;
        } else if (const auto ParentNode = static_cast<usize>(Parent); !UnifiedNodeToJointIndex.contains(ParentNode)) {
            RootJointAncestorPrefix[NodeIndex] = CoordinateFix * NodeGlobalBindMatrices[ParentNode];
        }
    }

    asset::SkeletonAssetData Skeleton{};
    Skeleton.LogicalPath = Prefix + "/skeleton";
    for (const usize NodeIndex : UnifiedJointNodes) {
        Skeleton.Joints.push_back(MakeJoint(NodeIndex));
    }
    Skeleton.RootJointIndex = static_cast<u32>(
        std::ranges::find_if(
            Skeleton.Joints,
            [](const asset::SkeletonJointDescription& Joint) {
                return Joint.ParentIndex < 0;
            }
        ) -
        Skeleton.Joints.begin()
    );
    // PMX conversions (scripts/content/convert_pmx_to_gltf.py) carry the MMD rig in the root extras.mmd.
    core::Result<asset::MmdRigData> MmdRig = BuildMmdRigFromGltfExtras(RawGltfJson, UnifiedNodeToJointIndex);
    if (!MmdRig) {
        return core::Fail(std::move(MmdRig).error().WithContext(PathToUtf8(GltfPath)));
    }
    Skeleton.MmdRig = *std::move(MmdRig);
    return Skeleton;
}

void GltfCookJob::MakeCloth(asset::SkeletonAssetData& InOutSkeleton) {
    std::vector<ClothSourceMesh> SkinnedMeshes;
    for (RawMeshCookInput& Mesh : RawMeshes) {
        if (!Mesh.SkinVertices.empty()) {
            SkinnedMeshes.push_back({.Vertices = Mesh.Vertices, .Indices = Mesh.Indices, .Skin = Mesh.SkinVertices});
        }
    }
    InOutSkeleton.Cloth = CookCloth(InOutSkeleton, CookedAvatar, SkinnedMeshes);
    for (RawMeshCookInput& Mesh : RawMeshes) {
        if (!Mesh.SkinVertices.empty()) {
            SplitAlongCloth(InOutSkeleton.Cloth, static_cast<u32>(InOutSkeleton.Joints.size()), Mesh);
        }
    }
}

core::Result<void> GltfCookJob::SaveSkeleton(const asset::SkeletonAssetData& Skeleton) {
    const std::string SavedKey = Skeleton.LogicalPath + "_0";
    const core::Result<CookedSkeleton> Cooked = CookSkeletonData(Skeleton, core::Uuid::FromName(SavedKey));
    if (!Cooked) {
        return core::Fail(Cooked.error());
    }
    if (core::Result<void> Saved =
            SaveCookedContainer(SavedKey, asset::AssetKind::Skeleton, Cooked->ContentHash, Cooked->ContainerBytes);
        !Saved) {
        return Saved;
    }
    ++Summary.SkeletonsCooked;

    // Every skin of the model names the one merged skeleton.
    core::Json& Assets = CookedEntries["assets"];
    const core::Json SkeletonEntry = Assets[SavedKey];
    Assets[Skeleton.LogicalPath] = SkeletonEntry;
    for (usize SkinIndex = 0; SkinIndex < Gltf.skins.size(); ++SkinIndex) {
        Assets[std::format("{}/skeleton_{}", Prefix, SkinIndex)] = SkeletonEntry;
    }
    Summary.Model.SkeletonLogicalPath = Skeleton.LogicalPath;
    return {};
}

core::Result<void> GltfCookJob::CookAvatar(const asset::SkeletonAssetData& Skeleton) {
    core::Result<asset::HumanoidAvatarData> Avatar = BuildCookedHumanoidAvatar(
        Skeleton,
        VrmMeta,
        UnifiedNodeToJointIndex,
        CookedMeshes,
        NodeToMeshIndex,
        TurnedToEngineForward,
        Sidecar.HumanoidBones
    );
    if (!Avatar) {
        return core::Fail(std::move(Avatar).error().WithContext(PathToUtf8(GltfPath)));
    }
    CookedAvatar = *std::move(Avatar);
    Summary.Humanoid = HumanoidCookSummary{
        .Model = Prefix,
        .MappedBones = CookedAvatar.MappedBoneCount(),
        .MissingRequiredBones = CookedAvatar.ListMissingRequiredBones(),
    };
    // VRM 1.0 `VRMC_springBone` / VRM 0.x `secondaryAnimation` secondary physics.
    if (const core::Result<VrmRawSpringBoneData> SpringBones = ExtractVrmSpringBones(RawGltfJson)) {
        CookedAvatar.SpringBones =
            BuildCookedSpringBones(*SpringBones, Skeleton, UnifiedNodeToJointIndex, TurnedToEngineForward);
    } else {
        PLANA_LOG_WARN("Spring bones skipped: {}", SpringBones.error().Message);
    }
    CookedAvatar.BodyShapes = MeasureBodyShapes(Skeleton, CookedAvatar, BodyPoints);
    HasCookedAvatar = CookedAvatar.MappedBoneCount() > 0u || !CookedAvatar.Expressions.empty();
    if (!HasCookedAvatar) {
        return {};
    }

    const std::string AvatarText = asset::HumanoidAvatarToJsonText(CookedAvatar);
    // Named by its content like every cooked file, so a changed avatar changes the manifest a running engine watches.
    const std::string FileName = core::Uuid::FromName(AvatarText).ToString() + ".avatar.json";
    if (core::Result<void> Written = WriteFileAtomic(OutputDirectory / FileName, core::TextBytes(AvatarText));
        !Written) {
        return core::Fail(std::move(Written).error().WithContext("Failed writing cooked .avatar.json"));
    }
    const std::string AvatarKey = Prefix + "/avatar";
    CookedEntries["assets"][AvatarKey] = "cooked/" + FileName;
    Summary.Model.AvatarLogicalPath = AvatarKey;
    return {};
}

core::Result<void> GltfCookJob::CookSkeletonAndAvatar() {
    if (UnifiedJointNodes.empty()) {
        if (!Sidecar.HumanoidBones.empty()) {
            return core::Fail(
                core::ErrorCode::InvalidData,
                std::format("the cook sidecar has humanoid_bones, but '{}' has no skeleton", PathToUtf8(GltfPath))
            );
        }
        return {};
    }
    core::Result<asset::SkeletonAssetData> Skeleton = BuildSkeleton();
    if (!Skeleton) {
        return core::Fail(Skeleton.error());
    }
    if (core::Result<void> Step = CookAvatar(*Skeleton); !Step) {
        return Step;
    }
    MakeCloth(*Skeleton);
    return SaveSkeleton(*Skeleton);
}

}  // namespace plana::cooker
