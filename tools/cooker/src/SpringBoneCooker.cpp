#include "plana/cooker/SpringBoneCooker.h"

#include <cmath>
#include <format>
#include <nlohmann/json.hpp>
#include <string_view>
#include <utility>

#include "plana/core/JsonRead.h"

namespace plana::cooker {

namespace {

// VRM 0.x specification: leaf spring bones swing toward a virtual tail 7 cm past the bone.
constexpr f32 Vrm0VirtualTailLengthM = 0.07f;

// Accepts both glTF style arrays `[x, y, z]` (VRM 1.0) and Unity style objects `{x, y, z}` (VRM 0.x).
core::Vec3 Vec3Or(const nlohmann::json& Obj, std::string_view Key, const core::Vec3& DefaultVal) {
    if (!Obj.is_object()) {
        return DefaultVal;
    }
    const auto It = Obj.find(Key);
    if (It == Obj.end()) {
        return DefaultVal;
    }
    core::Vec3 Out = DefaultVal;
    if (It->is_array() && It->size() >= 3u) {
        for (usize Idx = 0; Idx < 3u; ++Idx) {
            if (!(*It)[Idx].is_number()) {
                return DefaultVal;
            }
            Out[static_cast<int>(Idx)] = static_cast<f32>((*It)[Idx].get<f64>());
        }
    } else if (It->is_object()) {
        Out = core::Vec3{
            core::JsonFloatOr(*It, "x", DefaultVal.x),
            core::JsonFloatOr(*It, "y", DefaultVal.y),
            core::JsonFloatOr(*It, "z", DefaultVal.z)
        };
    } else {
        return DefaultVal;
    }
    if (!std::isfinite(Out.x) || !std::isfinite(Out.y) || !std::isfinite(Out.z)) {
        return DefaultVal;
    }
    return Out;
}

core::Vec3 ReadNodeLocalTranslation(const nlohmann::json& RawGltfJson, i32 NodeIndex) {
    const core::Vec3 Zero{0.0f, 0.0f, 0.0f};
    if (NodeIndex < 0 || !RawGltfJson.contains("nodes") || !RawGltfJson["nodes"].is_array() ||
        std::cmp_greater_equal(NodeIndex, RawGltfJson["nodes"].size())) {
        return Zero;
    }
    const auto& NodeJson = RawGltfJson["nodes"][static_cast<usize>(NodeIndex)];
    if (NodeJson.is_object() && NodeJson.contains("matrix") && NodeJson["matrix"].is_array() &&
        NodeJson["matrix"].size() == 16u && NodeJson["matrix"][12].is_number() && NodeJson["matrix"][13].is_number() &&
        NodeJson["matrix"][14].is_number()) {
        return core::Vec3{
            static_cast<f32>(NodeJson["matrix"][12].get<f64>()),
            static_cast<f32>(NodeJson["matrix"][13].get<f64>()),
            static_cast<f32>(NodeJson["matrix"][14].get<f64>()),
        };
    }
    return Vec3Or(NodeJson, "translation", Zero);
}

core::Vec3 SafeDirection(const core::Vec3& Dir, const core::Vec3& Fallback) {
    const f32 LenSq = glm::dot(Dir, Dir);
    if (!std::isfinite(LenSq) || LenSq <= 1e-12f) {
        return Fallback;
    }
    return Dir / std::sqrt(LenSq);
}

f32 CanonicalZero(f32 Val) noexcept {
    return (Val == 0.0f) ? 0.0f : Val;
}

void ExtractVrm1SpringBones(const nlohmann::json& RawGltfJson, const nlohmann::json& Ext, VrmRawSpringBoneData& Out) {
    // Colliders keep their source indices (invalid entries become NodeIndex == -1 placeholders) so
    // collider group references stay aligned.
    if (Ext.contains("colliders") && Ext["colliders"].is_array()) {
        for (const auto& ColJson : Ext["colliders"]) {
            VrmRawSpringCollider Collider{};
            if (ColJson.is_object()) {
                Collider.NodeIndex = core::JsonIntOr(ColJson, "node", -1);
                if (ColJson.contains("shape") && ColJson["shape"].is_object()) {
                    const auto& Shape = ColJson["shape"];
                    if (Shape.contains("capsule") && Shape["capsule"].is_object()) {
                        const auto& Capsule = Shape["capsule"];
                        Collider.Shape = asset::SpringBoneColliderShape::Capsule;
                        Collider.Offset = Vec3Or(Capsule, "offset", core::Vec3{0.0f, 0.0f, 0.0f});
                        Collider.Tail = Vec3Or(Capsule, "tail", Collider.Offset);
                        Collider.Radius = std::max(0.0f, core::JsonFloatOr(Capsule, "radius", 0.0f));
                    } else if (Shape.contains("sphere") && Shape["sphere"].is_object()) {
                        const auto& Sphere = Shape["sphere"];
                        Collider.Offset = Vec3Or(Sphere, "offset", core::Vec3{0.0f, 0.0f, 0.0f});
                        Collider.Tail = Collider.Offset;
                        Collider.Radius = std::max(0.0f, core::JsonFloatOr(Sphere, "radius", 0.0f));
                    } else {
                        Collider.NodeIndex = -1;
                    }
                } else {
                    Collider.NodeIndex = -1;
                }
            }
            Out.Colliders.push_back(Collider);
        }
    }

    if (Ext.contains("colliderGroups") && Ext["colliderGroups"].is_array()) {
        for (const auto& GroupJson : Ext["colliderGroups"]) {
            VrmRawSpringColliderGroup Group{};
            Group.Name = core::JsonStringOr(GroupJson, "name");
            core::JsonAppendIndices(GroupJson, "colliders", Out.Colliders.size(), Group.ColliderIndices);
            Out.ColliderGroups.push_back(std::move(Group));
        }
    }

    if (Ext.contains("springs") && Ext["springs"].is_array()) {
        for (const auto& SpringJson : Ext["springs"]) {
            if (!SpringJson.is_object() || !SpringJson.contains("joints") || !SpringJson["joints"].is_array()) {
                continue;
            }
            VrmRawSpring Spring{};
            Spring.Name = core::JsonStringOr(SpringJson, "name");
            Spring.CenterNodeIndex = core::JsonIntOr(SpringJson, "center", -1);
            core::JsonAppendIndices(
                SpringJson,
                "colliderGroups",
                Out.ColliderGroups.size(),
                Spring.ColliderGroupIndices
            );
            for (const auto& JointJson : SpringJson["joints"]) {
                if (!JointJson.is_object()) {
                    continue;
                }
                VrmRawSpringJoint Joint{};
                Joint.NodeIndex = core::JsonIntOr(JointJson, "node", -1);
                if (Joint.NodeIndex < 0) {
                    continue;
                }
                Joint.HitRadius = std::max(0.0f, core::JsonFloatOr(JointJson, "hitRadius", 0.0f));
                Joint.Stiffness = std::max(0.0f, core::JsonFloatOr(JointJson, "stiffness", 1.0f));
                Joint.GravityPower = core::JsonFloatOr(JointJson, "gravityPower", 0.0f);
                Joint.GravityDir = SafeDirection(
                    Vec3Or(JointJson, "gravityDir", core::Vec3{0.0f, -1.0f, 0.0f}),
                    core::Vec3{0.0f, -1.0f, 0.0f}
                );
                Joint.DragForce = std::clamp(core::JsonFloatOr(JointJson, "dragForce", 0.5f), 0.0f, 1.0f);
                if (JointJson.contains("extras") && JointJson["extras"].is_object() &&
                    JointJson["extras"].contains("plana") && JointJson["extras"]["plana"].is_object()) {
                    const f32 MaxAngle = core::JsonFloatOr(JointJson["extras"]["plana"], "maxAngle", 0.0f);
                    Joint.MaxAngleRad = std::isfinite(MaxAngle) ? std::max(0.0f, MaxAngle) : 0.0f;
                    Joint.Rigid = core::JsonBoolOr(JointJson["extras"]["plana"], "rigid", false);
                    const f32 PosePull = core::JsonFloatOr(JointJson["extras"]["plana"], "posePull", 0.0f);
                    Joint.PosePull = std::isfinite(PosePull) ? std::clamp(PosePull, 0.0f, 1.0f) : 0.0f;
                    const auto& PlanaJson = JointJson["extras"]["plana"];
                    if (PlanaJson.contains("sideJoints") && PlanaJson["sideJoints"].is_array()) {
                        for (const auto& SideJson : PlanaJson["sideJoints"]) {
                            if (SideJson.is_number_integer()) {
                                Joint.SideNodeIndices.push_back(SideJson.get<i32>());
                            }
                        }
                    }
                }
                Joint.NodeLocalTranslation = ReadNodeLocalTranslation(RawGltfJson, Joint.NodeIndex);
                Spring.Joints.push_back(Joint);
            }
            if (!Spring.Joints.empty()) {
                Out.Springs.push_back(std::move(Spring));
            }
        }
    }
}

void ExtractVrm0SecondaryAnimation(const nlohmann::json& Secondary, VrmRawSpringBoneData& Out) {
    Out.FromVrm0 = true;

    // Each VRM 0.x collider group is one node carrying N sphere colliders.
    if (Secondary.contains("colliderGroups") && Secondary["colliderGroups"].is_array()) {
        usize GroupOrdinal = 0;
        for (const auto& GroupJson : Secondary["colliderGroups"]) {
            VrmRawSpringColliderGroup Group{};
            Group.Name = std::format("collider_group_{}", GroupOrdinal++);
            const i32 NodeIndex = core::JsonIntOr(GroupJson, "node", -1);
            if (NodeIndex >= 0 && GroupJson.is_object() && GroupJson.contains("colliders") &&
                GroupJson["colliders"].is_array()) {
                for (const auto& ColJson : GroupJson["colliders"]) {
                    if (!ColJson.is_object()) {
                        continue;
                    }
                    VrmRawSpringCollider Collider{};
                    Collider.NodeIndex = NodeIndex;
                    // Unity left-handed node-local offset -> glTF right-handed node-local (flip Z).
                    const core::Vec3 UnityOffset = Vec3Or(ColJson, "offset", core::Vec3{0.0f, 0.0f, 0.0f});
                    Collider.Offset = core::Vec3{UnityOffset.x, UnityOffset.y, CanonicalZero(-UnityOffset.z)};
                    Collider.Tail = Collider.Offset;
                    Collider.Radius = std::max(0.0f, core::JsonFloatOr(ColJson, "radius", 0.0f));
                    Group.ColliderIndices.push_back(static_cast<u32>(Out.Colliders.size()));
                    Out.Colliders.push_back(Collider);
                }
            }
            Out.ColliderGroups.push_back(std::move(Group));
        }
    }

    if (Secondary.contains("boneGroups") && Secondary["boneGroups"].is_array()) {
        usize GroupOrdinal = 0;
        for (const auto& GroupJson : Secondary["boneGroups"]) {
            const usize Ordinal = GroupOrdinal++;
            if (!GroupJson.is_object() || !GroupJson.contains("bones") || !GroupJson["bones"].is_array()) {
                continue;
            }
            VrmRawSpringJoint Params{};
            Params.HitRadius = std::max(0.0f, core::JsonFloatOr(GroupJson, "hitRadius", 0.02f));
            // "stiffiness" is the (misspelled) official VRM 0.x key.
            Params.Stiffness = std::max(
                0.0f,
                core::JsonFloatOr(GroupJson, "stiffiness", core::JsonFloatOr(GroupJson, "stiffness", 1.0f))
            );
            Params.GravityPower = core::JsonFloatOr(GroupJson, "gravityPower", 0.0f);
            // Unity left-handed world direction -> glTF right-handed world direction (flip Z).
            const core::Vec3 UnityDir = Vec3Or(GroupJson, "gravityDir", core::Vec3{0.0f, -1.0f, 0.0f});
            Params.GravityDir = SafeDirection(
                core::Vec3{UnityDir.x, UnityDir.y, CanonicalZero(-UnityDir.z)},
                core::Vec3{0.0f, -1.0f, 0.0f}
            );
            Params.DragForce = std::clamp(core::JsonFloatOr(GroupJson, "dragForce", 0.4f), 0.0f, 1.0f);

            VrmRawSpring Spring{};
            Spring.Name = core::JsonStringOr(GroupJson, "comment");
            if (Spring.Name.empty()) {
                Spring.Name = std::format("bone_group_{}", Ordinal);
            }
            Spring.CenterNodeIndex = core::JsonIntOr(GroupJson, "center", -1);
            Spring.ExpandDescendants = true;
            core::JsonAppendIndices(
                GroupJson,
                "colliderGroups",
                Out.ColliderGroups.size(),
                Spring.ColliderGroupIndices
            );
            for (const auto& BoneJson : GroupJson["bones"]) {
                if (!BoneJson.is_number_integer()) {
                    continue;
                }
                VrmRawSpringJoint Root = Params;
                Root.NodeIndex = BoneJson.get<i32>();
                if (Root.NodeIndex >= 0) {
                    Spring.Joints.push_back(Root);
                }
            }
            if (!Spring.Joints.empty()) {
                Out.Springs.push_back(std::move(Spring));
            }
        }
    }
}

asset::SpringBoneJointDesc MakeJointDesc(
    const VrmRawSpringJoint& Raw,
    const std::string& JointName,
    u32 JointIndex,
    bool NormalizedFromNegativeZ
) {
    asset::SpringBoneJointDesc Desc{};
    Desc.JointName = JointName;
    Desc.JointIndex = static_cast<i32>(JointIndex);
    Desc.HitRadius = Raw.HitRadius;
    Desc.Stiffness = Raw.Stiffness;
    Desc.GravityPower = Raw.GravityPower;
    Desc.GravityDir = NormalizedFromNegativeZ
        ? core::Vec3{CanonicalZero(-Raw.GravityDir.x), Raw.GravityDir.y, CanonicalZero(-Raw.GravityDir.z)}
        : Raw.GravityDir;
    Desc.DragForce = Raw.DragForce;
    Desc.MaxAngleRad = Raw.MaxAngleRad;
    Desc.Rigid = Raw.Rigid;
    Desc.PosePull = Raw.PosePull;
    return Desc;
}

}  // namespace

VrmRawSpringBoneData ExtractVrmSpringBones(const nlohmann::json& RawGltfJson) {
    VrmRawSpringBoneData Out{};
    if (!RawGltfJson.is_object() || !RawGltfJson.contains("extensions") || !RawGltfJson["extensions"].is_object()) {
        return Out;
    }
    const auto& RootExts = RawGltfJson["extensions"];
    if (RootExts.contains("VRMC_springBone") && RootExts["VRMC_springBone"].is_object()) {
        ExtractVrm1SpringBones(RawGltfJson, RootExts["VRMC_springBone"], Out);
        return Out;
    }
    if (RootExts.contains("VRM") && RootExts["VRM"].is_object() && RootExts["VRM"].contains("secondaryAnimation") &&
        RootExts["VRM"]["secondaryAnimation"].is_object()) {
        ExtractVrm0SecondaryAnimation(RootExts["VRM"]["secondaryAnimation"], Out);
    }
    return Out;
}

asset::SpringBoneSetDesc BuildCookedSpringBones(
    const VrmRawSpringBoneData& Raw,
    const asset::SkeletonAssetData& UnifiedSkeleton,
    const std::unordered_map<usize, u32>& NodeToUnifiedJointIndex,
    bool NormalizedFromNegativeZ
) {
    asset::SpringBoneSetDesc Out{};
    if (Raw.IsEmpty() || UnifiedSkeleton.Joints.empty()) {
        return Out;
    }
    const usize JointCount = UnifiedSkeleton.Joints.size();

    const auto FindJoint = [&](i32 NodeIndex) -> i32 {
        if (NodeIndex < 0) {
            return -1;
        }
        const auto Found = NodeToUnifiedJointIndex.find(static_cast<usize>(NodeIndex));
        if (Found == NodeToUnifiedJointIndex.end() || Found->second >= JointCount) {
            return -1;
        }
        return static_cast<i32>(Found->second);
    };

    // Colliders attached to nodes outside the cooked skeleton are dropped (indices remapped).
    std::vector<i32> ColliderRemap(Raw.Colliders.size(), -1);
    for (usize Idx = 0; Idx < Raw.Colliders.size(); ++Idx) {
        const VrmRawSpringCollider& Src = Raw.Colliders[Idx];
        const i32 JointIdx = FindJoint(Src.NodeIndex);
        if (JointIdx < 0) {
            continue;
        }
        asset::SpringBoneColliderDesc Dst{};
        Dst.JointIndex = JointIdx;
        Dst.JointName = UnifiedSkeleton.Joints[static_cast<usize>(JointIdx)].Name;
        Dst.Shape = Src.Shape;
        Dst.Offset = Src.Offset;
        Dst.Tail = (Src.Shape == asset::SpringBoneColliderShape::Capsule) ? Src.Tail : Src.Offset;
        Dst.Radius = Src.Radius;
        ColliderRemap[Idx] = static_cast<i32>(Out.Colliders.size());
        Out.Colliders.push_back(std::move(Dst));
    }

    // Collider groups keep their source indices so spring references stay valid.
    Out.ColliderGroups.reserve(Raw.ColliderGroups.size());
    for (const VrmRawSpringColliderGroup& Src : Raw.ColliderGroups) {
        asset::SpringBoneColliderGroupDesc Dst{};
        Dst.Name = Src.Name;
        for (const u32 RawIdx : Src.ColliderIndices) {
            if (RawIdx < ColliderRemap.size() && ColliderRemap[RawIdx] >= 0) {
                Dst.ColliderIndices.push_back(static_cast<u32>(ColliderRemap[RawIdx]));
            }
        }
        Out.ColliderGroups.push_back(std::move(Dst));
    }

    std::vector<std::vector<u32>> Children(JointCount);
    for (usize JIdx = 0; JIdx < JointCount; ++JIdx) {
        const i32 Parent = UnifiedSkeleton.Joints[JIdx].ParentIndex;
        if (Parent >= 0 && std::cmp_less(Parent, JointCount)) {
            Children[static_cast<usize>(Parent)].push_back(static_cast<u32>(JIdx));
        }
    }

    // Every skeleton joint is simulated by at most one chain.
    std::vector<u8> JointUsed(JointCount, 0u);

    const auto FillSpringCommon = [&](const VrmRawSpring& Src, asset::SpringBoneSpringDesc& Dst) {
        for (const u32 GroupIdx : Src.ColliderGroupIndices) {
            if (GroupIdx < Out.ColliderGroups.size()) {
                Dst.ColliderGroupIndices.push_back(GroupIdx);
            }
        }
        if (const i32 CenterJoint = FindJoint(Src.CenterNodeIndex); CenterJoint >= 0) {
            Dst.CenterJointIndex = CenterJoint;
            Dst.CenterJointName = UnifiedSkeleton.Joints[static_cast<usize>(CenterJoint)].Name;
        }
    };

    for (const VrmRawSpring& Src : Raw.Springs) {
        if (!Src.ExpandDescendants) {
            // VRM 1.0: explicit chain. Stop at the first joint missing from the cooked skeleton; a
            // missing final tail node directly below the previous joint becomes a virtual tail.
            asset::SpringBoneSpringDesc Dst{};
            Dst.Name = Src.Name;
            FillSpringCommon(Src, Dst);
            for (usize Idx = 0; Idx < Src.Joints.size(); ++Idx) {
                const VrmRawSpringJoint& RawJoint = Src.Joints[Idx];
                const i32 JointIdx = FindJoint(RawJoint.NodeIndex);
                if (JointIdx < 0) {
                    if (Idx + 1u == Src.Joints.size() && !Dst.Joints.empty()) {
                        Dst.EndTailLocalOffset = RawJoint.NodeLocalTranslation;
                    }
                    break;
                }
                const auto JointU = static_cast<usize>(JointIdx);
                if (JointUsed[JointU] != 0u) {
                    break;
                }
                // Chains must follow the skeleton hierarchy (each joint a child of the previous one).
                if (!Dst.Joints.empty() && UnifiedSkeleton.Joints[JointU].ParentIndex != Dst.Joints.back().JointIndex) {
                    break;
                }
                JointUsed[JointU] = 1u;
                Dst.Joints.push_back(MakeJointDesc(
                    RawJoint,
                    UnifiedSkeleton.Joints[JointU].Name,
                    static_cast<u32>(JointU),
                    NormalizedFromNegativeZ
                ));
                for (const i32 SideNode : RawJoint.SideNodeIndices) {
                    if (const i32 SideJoint = FindJoint(SideNode); SideJoint >= 0) {
                        Dst.Joints.back().SideJointNames.push_back(
                            UnifiedSkeleton.Joints[static_cast<usize>(SideJoint)].Name
                        );
                    }
                }
            }
            const bool HasVirtualTail = glm::dot(Dst.EndTailLocalOffset, Dst.EndTailLocalOffset) > 1e-12f;
            if (Dst.Joints.size() >= 2u || (Dst.Joints.size() == 1u && HasVirtualTail)) {
                Out.Springs.push_back(std::move(Dst));
            }
            continue;
        }

        // VRM 0.x: every descendant of each root bone is a spring joint swinging toward its first child
        // (leaf bones toward a virtual 7 cm tail). Branches are split into separate linear chains.
        usize ChainOrdinal = 0;
        for (const VrmRawSpringJoint& RawRoot : Src.Joints) {
            const i32 RootJoint = FindJoint(RawRoot.NodeIndex);
            if (RootJoint < 0) {
                continue;
            }
            std::vector<u32> PendingChainStarts{static_cast<u32>(RootJoint)};
            usize PendingCursor = 0;
            while (PendingCursor < PendingChainStarts.size()) {
                u32 Cursor = PendingChainStarts[PendingCursor++];
                asset::SpringBoneSpringDesc Dst{};
                Dst.Name = std::format("{}#{}", Src.Name, ChainOrdinal);
                FillSpringCommon(Src, Dst);
                while (JointUsed[Cursor] == 0u) {
                    JointUsed[Cursor] = 1u;
                    Dst.Joints.push_back(
                        MakeJointDesc(RawRoot, UnifiedSkeleton.Joints[Cursor].Name, Cursor, NormalizedFromNegativeZ)
                    );
                    const std::vector<u32>& Kids = Children[Cursor];
                    if (Kids.empty()) {
                        break;
                    }
                    for (usize KidIdx = 1; KidIdx < Kids.size(); ++KidIdx) {
                        PendingChainStarts.push_back(Kids[KidIdx]);
                    }
                    Cursor = Kids[0];
                }
                if (Dst.Joints.empty()) {
                    continue;
                }
                const auto LastU = static_cast<usize>(Dst.Joints.back().JointIndex);
                if (Children[LastU].empty()) {
                    // Extend the parent -> leaf direction by 7 cm, expressed in the leaf joint's local frame.
                    const asset::SkeletonJointDesc& Leaf = UnifiedSkeleton.Joints[LastU];
                    const core::Vec3 DirInParent = SafeDirection(Leaf.BindTranslation, core::Vec3{0.0f, -1.0f, 0.0f});
                    const core::Vec3 DirLocal = glm::inverse(Leaf.BindRotation) * DirInParent;
                    Dst.EndTailLocalOffset = DirLocal * Vrm0VirtualTailLengthM;
                }
                ++ChainOrdinal;
                Out.Springs.push_back(std::move(Dst));
            }
        }
    }

    if (Out.Springs.empty()) {
        return asset::SpringBoneSetDesc{};
    }
    return Out;
}

}  // namespace plana::cooker
