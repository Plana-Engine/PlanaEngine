#include "plana/cooker/SpringBoneCooker.h"

#include <cmath>
#include <format>
#include <nlohmann/json.hpp>
#include <string_view>
#include <utility>

#include "plana/cooker/SourceConventions.h"
#include "plana/core/JsonRead.h"

namespace plana::cooker {

namespace {

// VRM 0.x specification: leaf spring bones swing toward a virtual tail 7 cm past the bone.
constexpr f32 Vrm0VirtualTailLengthM = 0.07f;

// Accepts both glTF style arrays `[x, y, z]` (VRM 1.0) and Unity style objects `{x, y, z}` (VRM 0.x).
core::Vec3 Vec3Or(const nlohmann::json& Object, std::string_view Key, const core::Vec3& DefaultValue) {
    if (!Object.is_object()) {
        return DefaultValue;
    }
    const auto It = Object.find(Key);
    if (It == Object.end()) {
        return DefaultValue;
    }
    core::Vec3 Out = DefaultValue;
    if (It->is_array() && It->size() >= 3u) {
        for (usize Index = 0; Index < 3u; ++Index) {
            if (!(*It)[Index].is_number()) {
                return DefaultValue;
            }
            Out[static_cast<int>(Index)] = static_cast<f32>((*It)[Index].get<f64>());
        }
    } else if (It->is_object()) {
        Out = core::Vec3{
            core::JsonFloatOr(*It, "x", DefaultValue.x),
            core::JsonFloatOr(*It, "y", DefaultValue.y),
            core::JsonFloatOr(*It, "z", DefaultValue.z)
        };
    } else {
        return DefaultValue;
    }
    if (!std::isfinite(Out.x) || !std::isfinite(Out.y) || !std::isfinite(Out.z)) {
        return DefaultValue;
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

core::Vec3 SafeDirection(const core::Vec3& Direction, const core::Vec3& Fallback) {
    const f32 LengthSquared = glm::dot(Direction, Direction);
    if (!std::isfinite(LengthSquared) || LengthSquared <= 1e-12f) {
        return Fallback;
    }
    return Direction / std::sqrt(LengthSquared);
}

void ExtractVrm1SpringBones(
    const nlohmann::json& RawGltfJson,
    const nlohmann::json& Extension,
    VrmRawSpringBoneData& Out
) {
    // Colliders keep their source indices (invalid entries become NodeIndex == -1 placeholders) so
    // collider group references stay aligned.
    if (Extension.contains("colliders") && Extension["colliders"].is_array()) {
        for (const auto& ColorJson : Extension["colliders"]) {
            VrmRawSpringCollider Collider{};
            if (ColorJson.is_object()) {
                Collider.NodeIndex = core::JsonIntOr(ColorJson, "node", -1);
                if (ColorJson.contains("shape") && ColorJson["shape"].is_object()) {
                    const auto& Shape = ColorJson["shape"];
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

    if (Extension.contains("colliderGroups") && Extension["colliderGroups"].is_array()) {
        for (const auto& GroupJson : Extension["colliderGroups"]) {
            VrmRawSpringColliderGroup Group{};
            Group.Name = core::JsonStringOr(GroupJson, "name");
            core::JsonAppendIndices(GroupJson, "colliders", Out.Colliders.size(), Group.ColliderIndices);
            Out.ColliderGroups.push_back(std::move(Group));
        }
    }

    if (Extension.contains("springs") && Extension["springs"].is_array()) {
        for (const auto& SpringJson : Extension["springs"]) {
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
                Joint.GravityDirection = SafeDirection(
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
                for (const auto& ColorJson : GroupJson["colliders"]) {
                    if (!ColorJson.is_object()) {
                        continue;
                    }
                    VrmRawSpringCollider Collider{};
                    Collider.NodeIndex = NodeIndex;
                    Collider.Offset =
                        conventions::UnityVectorToGltf(Vec3Or(ColorJson, "offset", core::Vec3{0.0f, 0.0f, 0.0f}));
                    Collider.Tail = Collider.Offset;
                    Collider.Radius = std::max(0.0f, core::JsonFloatOr(ColorJson, "radius", 0.0f));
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
            Params.GravityDirection = SafeDirection(
                conventions::UnityVectorToGltf(Vec3Or(GroupJson, "gravityDir", core::Vec3{0.0f, -1.0f, 0.0f})),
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

asset::SpringBoneJointDescription MakeJointDescription(
    const VrmRawSpringJoint& Raw,
    const std::string& JointName,
    u32 JointIndex,
    bool NormalizedFromNegativeZ
) {
    asset::SpringBoneJointDescription Description{};
    Description.JointName = JointName;
    Description.JointIndex = static_cast<i32>(JointIndex);
    Description.HitRadius = Raw.HitRadius;
    Description.Stiffness = Raw.Stiffness;
    Description.GravityPower = Raw.GravityPower;
    Description.GravityDirection =
        NormalizedFromNegativeZ ? conventions::TurnToPositiveZ(Raw.GravityDirection) : Raw.GravityDirection;
    Description.DragForce = Raw.DragForce;
    Description.MaxAngleRad = Raw.MaxAngleRad;
    Description.Rigid = Raw.Rigid;
    Description.PosePull = Raw.PosePull;
    return Description;
}

}  // namespace

VrmRawSpringBoneData ExtractVrmSpringBones(const nlohmann::json& RawGltfJson) {
    VrmRawSpringBoneData Out{};
    if (!RawGltfJson.is_object() || !RawGltfJson.contains("extensions") || !RawGltfJson["extensions"].is_object()) {
        return Out;
    }
    const auto& RootExtensions = RawGltfJson["extensions"];
    if (RootExtensions.contains("VRMC_springBone") && RootExtensions["VRMC_springBone"].is_object()) {
        ExtractVrm1SpringBones(RawGltfJson, RootExtensions["VRMC_springBone"], Out);
        return Out;
    }
    if (RootExtensions.contains("VRM") && RootExtensions["VRM"].is_object() &&
        RootExtensions["VRM"].contains("secondaryAnimation") &&
        RootExtensions["VRM"]["secondaryAnimation"].is_object()) {
        ExtractVrm0SecondaryAnimation(RootExtensions["VRM"]["secondaryAnimation"], Out);
    }
    return Out;
}

asset::SpringBoneSetDescription BuildCookedSpringBones(
    const VrmRawSpringBoneData& Raw,
    const asset::SkeletonAssetData& UnifiedSkeleton,
    const std::unordered_map<usize, u32>& NodeToUnifiedJointIndex,
    bool NormalizedFromNegativeZ
) {
    asset::SpringBoneSetDescription Out{};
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
    for (usize Index = 0; Index < Raw.Colliders.size(); ++Index) {
        const VrmRawSpringCollider& Source = Raw.Colliders[Index];
        const i32 JointIndex = FindJoint(Source.NodeIndex);
        if (JointIndex < 0) {
            continue;
        }
        asset::SpringBoneColliderDescription Destination{};
        Destination.JointIndex = JointIndex;
        Destination.JointName = UnifiedSkeleton.Joints[static_cast<usize>(JointIndex)].Name;
        Destination.Shape = Source.Shape;
        Destination.Offset = Source.Offset;
        Destination.Tail = (Source.Shape == asset::SpringBoneColliderShape::Capsule) ? Source.Tail : Source.Offset;
        Destination.Radius = Source.Radius;
        ColliderRemap[Index] = static_cast<i32>(Out.Colliders.size());
        Out.Colliders.push_back(std::move(Destination));
    }

    // Collider groups keep their source indices so spring references stay valid.
    Out.ColliderGroups.reserve(Raw.ColliderGroups.size());
    for (const VrmRawSpringColliderGroup& Source : Raw.ColliderGroups) {
        asset::SpringBoneColliderGroupDescription Destination{};
        Destination.Name = Source.Name;
        for (const u32 RawIndex : Source.ColliderIndices) {
            if (RawIndex < ColliderRemap.size() && ColliderRemap[RawIndex] >= 0) {
                Destination.ColliderIndices.push_back(static_cast<u32>(ColliderRemap[RawIndex]));
            }
        }
        Out.ColliderGroups.push_back(std::move(Destination));
    }

    std::vector<std::vector<u32>> Children(JointCount);
    for (usize JIndex = 0; JIndex < JointCount; ++JIndex) {
        const i32 Parent = UnifiedSkeleton.Joints[JIndex].ParentIndex;
        if (Parent >= 0 && std::cmp_less(Parent, JointCount)) {
            Children[static_cast<usize>(Parent)].push_back(static_cast<u32>(JIndex));
        }
    }

    // Every skeleton joint is simulated by at most one chain.
    std::vector<u8> JointUsed(JointCount, 0u);

    const auto FillSpringCommon = [&](const VrmRawSpring& Source, asset::SpringBoneSpringDescription& Destination) {
        for (const u32 GroupIndex : Source.ColliderGroupIndices) {
            if (GroupIndex < Out.ColliderGroups.size()) {
                Destination.ColliderGroupIndices.push_back(GroupIndex);
            }
        }
        if (const i32 CenterJoint = FindJoint(Source.CenterNodeIndex); CenterJoint >= 0) {
            Destination.CenterJointIndex = CenterJoint;
            Destination.CenterJointName = UnifiedSkeleton.Joints[static_cast<usize>(CenterJoint)].Name;
        }
    };

    for (const VrmRawSpring& Source : Raw.Springs) {
        if (!Source.ExpandDescendants) {
            // VRM 1.0: explicit chain. Stop at the first joint missing from the cooked skeleton; a
            // missing final tail node directly below the previous joint becomes a virtual tail.
            asset::SpringBoneSpringDescription Destination{};
            Destination.Name = Source.Name;
            FillSpringCommon(Source, Destination);
            for (usize Index = 0; Index < Source.Joints.size(); ++Index) {
                const VrmRawSpringJoint& RawJoint = Source.Joints[Index];
                const i32 JointIndex = FindJoint(RawJoint.NodeIndex);
                if (JointIndex < 0) {
                    if (Index + 1u == Source.Joints.size() && !Destination.Joints.empty()) {
                        Destination.EndTailLocalOffset = RawJoint.NodeLocalTranslation;
                    }
                    break;
                }
                const auto JointU = static_cast<usize>(JointIndex);
                if (JointUsed[JointU] != 0u) {
                    break;
                }
                // Chains must follow the skeleton hierarchy (each joint a child of the previous one).
                if (!Destination.Joints.empty() &&
                    UnifiedSkeleton.Joints[JointU].ParentIndex != Destination.Joints.back().JointIndex) {
                    break;
                }
                JointUsed[JointU] = 1u;
                Destination.Joints.push_back(MakeJointDescription(
                    RawJoint,
                    UnifiedSkeleton.Joints[JointU].Name,
                    static_cast<u32>(JointU),
                    NormalizedFromNegativeZ
                ));
                for (const i32 SideNode : RawJoint.SideNodeIndices) {
                    if (const i32 SideJoint = FindJoint(SideNode); SideJoint >= 0) {
                        Destination.Joints.back().SideJointNames.push_back(
                            UnifiedSkeleton.Joints[static_cast<usize>(SideJoint)].Name
                        );
                    }
                }
            }
            const bool HasVirtualTail =
                glm::dot(Destination.EndTailLocalOffset, Destination.EndTailLocalOffset) > 1e-12f;
            if (Destination.Joints.size() >= 2u || (Destination.Joints.size() == 1u && HasVirtualTail)) {
                Out.Springs.push_back(std::move(Destination));
            }
            continue;
        }

        // VRM 0.x: every descendant of each root bone is a spring joint swinging toward its first child
        // (leaf bones toward a virtual 7 cm tail). Branches are split into separate linear chains.
        usize ChainOrdinal = 0;
        for (const VrmRawSpringJoint& RawRoot : Source.Joints) {
            const i32 RootJoint = FindJoint(RawRoot.NodeIndex);
            if (RootJoint < 0) {
                continue;
            }
            std::vector<u32> PendingChainStarts{static_cast<u32>(RootJoint)};
            usize PendingCursor = 0;
            while (PendingCursor < PendingChainStarts.size()) {
                u32 Cursor = PendingChainStarts[PendingCursor++];
                asset::SpringBoneSpringDescription Destination{};
                Destination.Name = std::format("{}#{}", Source.Name, ChainOrdinal);
                FillSpringCommon(Source, Destination);
                while (JointUsed[Cursor] == 0u) {
                    JointUsed[Cursor] = 1u;
                    Destination.Joints.push_back(MakeJointDescription(
                        RawRoot,
                        UnifiedSkeleton.Joints[Cursor].Name,
                        Cursor,
                        NormalizedFromNegativeZ
                    ));
                    const std::vector<u32>& Kids = Children[Cursor];
                    if (Kids.empty()) {
                        break;
                    }
                    for (usize KidIndex = 1; KidIndex < Kids.size(); ++KidIndex) {
                        PendingChainStarts.push_back(Kids[KidIndex]);
                    }
                    Cursor = Kids[0];
                }
                if (Destination.Joints.empty()) {
                    continue;
                }
                const auto LastU = static_cast<usize>(Destination.Joints.back().JointIndex);
                if (Children[LastU].empty()) {
                    // Extend the parent -> leaf direction by 7 cm, expressed in the leaf joint's local frame.
                    const asset::SkeletonJointDescription& Leaf = UnifiedSkeleton.Joints[LastU];
                    const core::Vec3 DirectionInParent =
                        SafeDirection(Leaf.BindTranslation, core::Vec3{0.0f, -1.0f, 0.0f});
                    const core::Vec3 DirectionLocal = glm::inverse(Leaf.BindRotation) * DirectionInParent;
                    Destination.EndTailLocalOffset = DirectionLocal * Vrm0VirtualTailLengthM;
                }
                ++ChainOrdinal;
                Out.Springs.push_back(std::move(Destination));
            }
        }
    }

    if (Out.Springs.empty()) {
        return asset::SpringBoneSetDescription{};
    }
    return Out;
}

}  // namespace plana::cooker
