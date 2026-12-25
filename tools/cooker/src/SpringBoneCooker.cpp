#include "plana/cooker/SpringBoneCooker.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/cooker/SourceConventions.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"
#include "plana/core/Log.h"

namespace plana::cooker {

namespace {

// VRM 0.x specification: leaf spring bones swing toward a virtual tail 7 cm past the bone.
constexpr f32 Vrm0VirtualTailLengthM = 0.07f;

// VRM 0.x writes vectors as Unity style objects `{x, y, z}`; a missing component keeps the default.
void ReadUnityVec3(core::JsonObjectReader& Reader, std::string_view Key, core::Vec3& InOutValue) {
    Reader.ReadObject(Key, [&InOutValue](core::JsonObjectReader& Vector) {
        Vector.Read("x", InOutValue.x);
        Vector.Read("y", InOutValue.y);
        Vector.Read("z", InOutValue.z);
    });
}

void KeepIndicesBelow(std::vector<u32>& Indices, usize Count) {
    std::erase_if(Indices, [Count](u32 Index) {
        return Index >= Count;
    });
}

struct GltfNodeTransform {
    std::vector<f32> Matrix;
    core::Vec3 Translation{0.0f, 0.0f, 0.0f};
};

void ReadGltfNodeTransform(core::JsonObjectReader& Reader, GltfNodeTransform& Out) {
    Reader.Read("matrix", Out.Matrix);
    Reader.Read("translation", Out.Translation);
}

core::Vec3 NodeLocalTranslation(std::span<const GltfNodeTransform> Nodes, i32 NodeIndex) {
    if (NodeIndex < 0 || std::cmp_greater_equal(NodeIndex, Nodes.size())) {
        return core::Vec3{0.0f, 0.0f, 0.0f};
    }
    const GltfNodeTransform& Node = Nodes[static_cast<usize>(NodeIndex)];
    if (Node.Matrix.size() == 16u) {
        return core::Vec3{Node.Matrix[12], Node.Matrix[13], Node.Matrix[14]};
    }
    return Node.Translation;
}

void ReadVrm1Collider(core::JsonObjectReader& Reader, VrmRawSpringCollider& Out) {
    Reader.Read("node", Out.NodeIndex);
    bool HasShape = false;
    Reader.ReadObject("shape", [&Out, &HasShape](core::JsonObjectReader& Shape) {
        Shape.ReadObject("capsule", [&Out, &HasShape](core::JsonObjectReader& Capsule) {
            HasShape = true;
            Out.Shape = asset::SpringBoneColliderShape::Capsule;
            Capsule.Read("offset", Out.Offset);
            Out.Tail = Out.Offset;
            Capsule.Read("tail", Out.Tail);
            Capsule.Read("radius", Out.Radius);
        });
        if (HasShape) {
            return;
        }
        Shape.ReadObject("sphere", [&Out, &HasShape](core::JsonObjectReader& Sphere) {
            HasShape = true;
            Sphere.Read("offset", Out.Offset);
            Out.Tail = Out.Offset;
            Sphere.Read("radius", Out.Radius);
        });
    });
    Out.Radius = std::max(0.0f, Out.Radius);
    if (!HasShape) {
        Out.NodeIndex = -1;
    }
}

void ReadVrm1Joint(core::JsonObjectReader& Reader, VrmRawSpringJoint& Out) {
    Reader.Read("node", Out.NodeIndex);
    Reader.Read("hitRadius", Out.HitRadius);
    Reader.Read("stiffness", Out.Stiffness);
    Reader.Read("gravityPower", Out.GravityPower);
    Reader.Read("gravityDir", Out.GravityDirection);
    Reader.Read("dragForce", Out.DragForce);
    Reader.ReadObject("extras", [&Out](core::JsonObjectReader& Extras) {
        Extras.ReadObject("plana", [&Out](core::JsonObjectReader& Plana) {
            Plana.Read("maxAngle", Out.MaxAngleRad);
            Plana.Read("rigid", Out.TurnsWithParent);
            Plana.Read("posePull", Out.PullTowardPose);
            Plana.Read("sideJoints", Out.SideNodeIndices);
        });
    });
    Out.HitRadius = std::max(0.0f, Out.HitRadius);
    Out.Stiffness = std::max(0.0f, Out.Stiffness);
    Out.GravityDirection = core::SafeNormalize(Out.GravityDirection, -core::Axis::Up);
    Out.DragForce = std::clamp(Out.DragForce, 0.0f, 1.0f);
    Out.MaxAngleRad = std::max(0.0f, Out.MaxAngleRad);
    Out.PullTowardPose = std::clamp(Out.PullTowardPose, 0.0f, 1.0f);
}

void ReadVrm1Spring(core::JsonObjectReader& Reader, VrmRawSpring& Out) {
    Reader.Read("name", Out.Name);
    Reader.Read("center", Out.CenterNodeIndex);
    Reader.Read("colliderGroups", Out.ColliderGroupIndices);
    Reader.ReadArray("joints", Out.Joints, ReadVrm1Joint);
}

void ReadVrm1SpringBones(
    core::JsonObjectReader& Reader,
    std::span<const GltfNodeTransform> Nodes,
    VrmRawSpringBoneData& Out
) {
    Reader.ReadArray("colliders", Out.Colliders, ReadVrm1Collider);
    Reader.ReadArray("colliderGroups", Out.ColliderGroups, [](core::JsonObjectReader& Group, auto& Parsed) {
        Group.Read("name", Parsed.Name);
        Group.Read("colliders", Parsed.ColliderIndices);
    });
    Reader.ReadArray("springs", Out.Springs, ReadVrm1Spring);
    for (VrmRawSpringColliderGroup& Group : Out.ColliderGroups) {
        KeepIndicesBelow(Group.ColliderIndices, Out.Colliders.size());
    }
    for (VrmRawSpring& Spring : Out.Springs) {
        KeepIndicesBelow(Spring.ColliderGroupIndices, Out.ColliderGroups.size());
        std::erase_if(Spring.Joints, [](const VrmRawSpringJoint& Joint) {
            return Joint.NodeIndex < 0;
        });
        for (VrmRawSpringJoint& Joint : Spring.Joints) {
            Joint.NodeLocalTranslation = NodeLocalTranslation(Nodes, Joint.NodeIndex);
        }
    }
    std::erase_if(Out.Springs, [](const VrmRawSpring& Spring) {
        return Spring.Joints.empty();
    });
}

// One VRM 0.x collider group is one node carrying N sphere colliders.
struct Vrm0ColliderGroup {
    i32 NodeIndex = -1;
    std::vector<VrmRawSpringCollider> Colliders;
};

struct Vrm0BoneGroup {
    std::string Comment;
    i32 CenterNodeIndex = -1;
    std::vector<i32> Bones;
    std::vector<u32> ColliderGroupIndices;
    VrmRawSpringJoint Params;
};

void ReadVrm0ColliderGroup(core::JsonObjectReader& Reader, Vrm0ColliderGroup& Out) {
    Reader.Read("node", Out.NodeIndex);
    Reader.ReadArray("colliders", Out.Colliders, [](core::JsonObjectReader& Collider, VrmRawSpringCollider& Parsed) {
        ReadUnityVec3(Collider, "offset", Parsed.Offset);
        Parsed.Offset = conventions::UnityVectorToGltf(Parsed.Offset);
        Parsed.Tail = Parsed.Offset;
        Collider.Read("radius", Parsed.Radius);
        Parsed.Radius = std::max(0.0f, Parsed.Radius);
    });
}

void ReadVrm0BoneGroup(core::JsonObjectReader& Reader, Vrm0BoneGroup& Out) {
    VrmRawSpringJoint& Params = Out.Params;
    Params.HitRadius = 0.02f;
    Params.DragForce = 0.4f;
    Reader.Read("comment", Out.Comment);
    Reader.Read("center", Out.CenterNodeIndex);
    Reader.Read("bones", Out.Bones);
    Reader.Read("colliderGroups", Out.ColliderGroupIndices);
    Reader.Read("hitRadius", Params.HitRadius);
    // "stiffiness" is the (misspelled) official VRM 0.x key.
    Reader.Read("stiffness", Params.Stiffness);
    Reader.Read("stiffiness", Params.Stiffness);
    Reader.Read("gravityPower", Params.GravityPower);
    ReadUnityVec3(Reader, "gravityDir", Params.GravityDirection);
    Reader.Read("dragForce", Params.DragForce);
    Params.HitRadius = std::max(0.0f, Params.HitRadius);
    Params.Stiffness = std::max(0.0f, Params.Stiffness);
    Params.GravityDirection =
        core::SafeNormalize(conventions::UnityVectorToGltf(Params.GravityDirection), -core::Axis::Up);
    Params.DragForce = std::clamp(Params.DragForce, 0.0f, 1.0f);
}

void ReadVrm0SecondaryAnimation(core::JsonObjectReader& Reader, VrmRawSpringBoneData& Out) {
    Out.FromVrm0 = true;
    std::vector<Vrm0ColliderGroup> ColliderGroups;
    std::vector<Vrm0BoneGroup> BoneGroups;
    Reader.ReadArray("colliderGroups", ColliderGroups, ReadVrm0ColliderGroup);
    Reader.ReadArray("boneGroups", BoneGroups, ReadVrm0BoneGroup);

    for (usize GroupIndex = 0; GroupIndex < ColliderGroups.size(); ++GroupIndex) {
        VrmRawSpringColliderGroup Group{};
        Group.Name = std::format("collider_group_{}", GroupIndex);
        if (ColliderGroups[GroupIndex].NodeIndex >= 0) {
            for (VrmRawSpringCollider& Collider : ColliderGroups[GroupIndex].Colliders) {
                Collider.NodeIndex = ColliderGroups[GroupIndex].NodeIndex;
                Group.ColliderIndices.push_back(static_cast<u32>(Out.Colliders.size()));
                Out.Colliders.push_back(Collider);
            }
        }
        Out.ColliderGroups.push_back(std::move(Group));
    }

    for (usize GroupIndex = 0; GroupIndex < BoneGroups.size(); ++GroupIndex) {
        Vrm0BoneGroup& Source = BoneGroups[GroupIndex];
        VrmRawSpring Spring{};
        Spring.Name = Source.Comment.empty() ? std::format("bone_group_{}", GroupIndex) : std::move(Source.Comment);
        Spring.CenterNodeIndex = Source.CenterNodeIndex;
        Spring.ExpandDescendants = true;
        Spring.ColliderGroupIndices = std::move(Source.ColliderGroupIndices);
        KeepIndicesBelow(Spring.ColliderGroupIndices, Out.ColliderGroups.size());
        for (const i32 Bone : Source.Bones) {
            if (Bone >= 0) {
                VrmRawSpringJoint Root = Source.Params;
                Root.NodeIndex = Bone;
                Spring.Joints.push_back(Root);
            }
        }
        if (!Spring.Joints.empty()) {
            Out.Springs.push_back(std::move(Spring));
        }
    }
}

asset::SpringBoneJointDescription MakeJointDescription(
    const VrmRawSpringJoint& Raw,
    const std::string& JointName,
    u32 JointIndex,
    bool TurnedToEngineForward
) {
    asset::SpringBoneJointDescription Description{};
    Description.JointName = JointName;
    Description.JointIndex = static_cast<i32>(JointIndex);
    Description.HitRadius = Raw.HitRadius;
    Description.Stiffness = Raw.Stiffness;
    Description.GravityPower = Raw.GravityPower;
    Description.GravityDirection =
        TurnedToEngineForward ? conventions::TurnToEngineForward(Raw.GravityDirection) : Raw.GravityDirection;
    Description.DragForce = Raw.DragForce;
    Description.MaxAngleRad = Raw.MaxAngleRad;
    Description.TurnsWithParent = Raw.TurnsWithParent;
    Description.PullTowardPose = Raw.PullTowardPose;
    return Description;
}

class SpringBoneBuild {
public:
    SpringBoneBuild(
        const VrmRawSpringBoneData& InRaw,
        const asset::SkeletonAssetData& InSkeleton,
        const std::unordered_map<usize, u32>& InNodeToJointIndex,
        bool InTurnedToEngineForward
    )
        : Raw(InRaw)
        , Skeleton(InSkeleton)
        , NodeToJointIndex(InNodeToJointIndex)
        , TurnedToEngineForward(InTurnedToEngineForward)
        , ChildJoints(InSkeleton.Joints.size())
        , JointIsInSpring(InSkeleton.Joints.size(), false) {
        for (usize Index = 0; Index < Skeleton.Joints.size(); ++Index) {
            const i32 Parent = Skeleton.Joints[Index].ParentIndex;
            if (Parent >= 0 && std::cmp_less(Parent, Skeleton.Joints.size())) {
                ChildJoints[static_cast<usize>(Parent)].push_back(static_cast<u32>(Index));
            }
        }
    }

    [[nodiscard]] asset::SpringBoneSetDescription Build() {
        AddColliders();
        for (const VrmRawSpring& Source : Raw.Springs) {
            if (Source.ExpandDescendants) {
                AddVrm0Springs(Source);
            } else {
                AddVrm1Spring(Source);
            }
        }
        return Out.Springs.empty() ? asset::SpringBoneSetDescription{} : std::move(Out);
    }

private:
    [[nodiscard]] std::optional<u32> FindJoint(i32 NodeIndex) const {
        const auto Found =
            NodeIndex >= 0 ? NodeToJointIndex.find(static_cast<usize>(NodeIndex)) : NodeToJointIndex.end();
        if (Found == NodeToJointIndex.end() || Found->second >= Skeleton.Joints.size()) {
            return std::nullopt;
        }
        return Found->second;
    }

    void AddColliders() {
        std::vector<std::optional<u32>> CookedColliderIndices(Raw.Colliders.size());
        for (usize Index = 0; Index < Raw.Colliders.size(); ++Index) {
            const VrmRawSpringCollider& Source = Raw.Colliders[Index];
            const std::optional<u32> Joint = FindJoint(Source.NodeIndex);
            if (!Joint.has_value()) {
                continue;
            }
            CookedColliderIndices[Index] = static_cast<u32>(Out.Colliders.size());
            asset::SpringBoneColliderDescription& Collider = Out.Colliders.emplace_back();
            Collider.JointIndex = static_cast<i32>(*Joint);
            Collider.JointName = Skeleton.Joints[*Joint].Name;
            Collider.Shape = Source.Shape;
            Collider.Offset = Source.Offset;
            Collider.Tail = (Source.Shape == asset::SpringBoneColliderShape::Capsule) ? Source.Tail : Source.Offset;
            Collider.Radius = Source.Radius;
        }
        for (const VrmRawSpringColliderGroup& Source : Raw.ColliderGroups) {
            asset::SpringBoneColliderGroupDescription& Group = Out.ColliderGroups.emplace_back();
            Group.Name = Source.Name;
            for (const u32 RawIndex : Source.ColliderIndices) {
                const std::optional<u32> CookedIndex =
                    RawIndex < CookedColliderIndices.size() ? CookedColliderIndices[RawIndex] : std::nullopt;
                if (CookedIndex.has_value()) {
                    Group.ColliderIndices.push_back(*CookedIndex);
                }
            }
        }
    }

    [[nodiscard]] asset::SpringBoneSpringDescription MakeSpringWithoutJoints(
        const VrmRawSpring& Source,
        std::string Name
    ) const {
        asset::SpringBoneSpringDescription Spring{};
        Spring.Name = std::move(Name);
        for (const u32 GroupIndex : Source.ColliderGroupIndices) {
            if (GroupIndex < Out.ColliderGroups.size()) {
                Spring.ColliderGroupIndices.push_back(GroupIndex);
            }
        }
        if (const std::optional<u32> Center = FindJoint(Source.CenterNodeIndex); Center.has_value()) {
            Spring.CenterJointIndex = static_cast<i32>(*Center);
            Spring.CenterJointName = Skeleton.Joints[*Center].Name;
        }
        return Spring;
    }

    void AddJoint(asset::SpringBoneSpringDescription& Spring, const VrmRawSpringJoint& RawJoint, u32 Joint) {
        JointIsInSpring[Joint] = true;
        Spring.Joints.push_back(
            MakeJointDescription(RawJoint, Skeleton.Joints[Joint].Name, Joint, TurnedToEngineForward)
        );
    }

    [[nodiscard]] std::string_view WhyJointEndsChain(
        const asset::SpringBoneSpringDescription& Spring,
        std::optional<u32> Joint
    ) const {
        if (!Joint.has_value()) {
            return "is not in the cooked skeleton";
        }
        if (JointIsInSpring[*Joint]) {
            return "is already in another spring";
        }
        if (!Spring.Joints.empty() && Skeleton.Joints[*Joint].ParentIndex != Spring.Joints.back().JointIndex) {
            return "is not a child of the joint before it";
        }
        return {};
    }

    // VRM 1.0 lists the joints of the chain. A last node that the cooked skeleton leaves out is the chain's tail.
    void AddVrm1Spring(const VrmRawSpring& Source) {
        asset::SpringBoneSpringDescription Spring = MakeSpringWithoutJoints(Source, Source.Name);
        for (usize Index = 0; Index < Source.Joints.size(); ++Index) {
            const VrmRawSpringJoint& RawJoint = Source.Joints[Index];
            const std::optional<u32> Joint = FindJoint(RawJoint.NodeIndex);
            const bool IsLast = Index + 1u == Source.Joints.size();
            if (!Joint.has_value() && IsLast && !Spring.Joints.empty()) {
                Spring.EndTailLocalOffset = RawJoint.NodeLocalTranslation;
                break;
            }
            if (const std::string_view Reason = WhyJointEndsChain(Spring, Joint);
                !Joint.has_value() || !Reason.empty()) {
                PLANA_LOG_WARN(
                    "Spring '{}' ends before joint {}: node {} {}",
                    Source.Name,
                    Index,
                    RawJoint.NodeIndex,
                    Reason
                );
                break;
            }
            AddJoint(Spring, RawJoint, *Joint);
            for (const i32 SideNode : RawJoint.SideNodeIndices) {
                if (const std::optional<u32> SideJoint = FindJoint(SideNode); SideJoint.has_value()) {
                    Spring.Joints.back().SideJointNames.push_back(Skeleton.Joints[*SideJoint].Name);
                }
            }
        }
        const bool HasVirtualTail = glm::dot(Spring.EndTailLocalOffset, Spring.EndTailLocalOffset) > 1e-12f;
        if (Spring.Joints.size() >= 2u || (Spring.Joints.size() == 1u && HasVirtualTail)) {
            Out.Springs.push_back(std::move(Spring));
        }
    }

    // VRM 0.x lists root bones: every descendant swings toward its first child, and each further child starts a chain.
    void AddVrm0Springs(const VrmRawSpring& Source) {
        usize ChainCount = 0;
        for (const VrmRawSpringJoint& RawRoot : Source.Joints) {
            std::vector<u32> ChainStarts;
            if (const std::optional<u32> Root = FindJoint(RawRoot.NodeIndex); Root.has_value()) {
                ChainStarts.push_back(*Root);
            }
            for (usize Next = 0; Next < ChainStarts.size(); ++Next) {
                asset::SpringBoneSpringDescription Spring =
                    MakeSpringWithoutJoints(Source, std::format("{}#{}", Source.Name, ChainCount));
                AddChainOfFirstChildren(Spring, RawRoot, ChainStarts[Next], ChainStarts);
                if (!Spring.Joints.empty()) {
                    ++ChainCount;
                    Out.Springs.push_back(std::move(Spring));
                }
            }
        }
    }

    void AddChainOfFirstChildren(
        asset::SpringBoneSpringDescription& Spring,
        const VrmRawSpringJoint& RawRoot,
        u32 FirstJoint,
        std::vector<u32>& InOutChainStarts
    ) {
        u32 Joint = FirstJoint;
        while (!JointIsInSpring[Joint]) {
            AddJoint(Spring, RawRoot, Joint);
            const std::vector<u32>& Children = ChildJoints[Joint];
            if (Children.empty()) {
                Spring.EndTailLocalOffset = Vrm0LeafTailOffset(Skeleton.Joints[Joint]);
                return;
            }
            InOutChainStarts.insert(InOutChainStarts.end(), Children.begin() + 1, Children.end());
            Joint = Children.front();
        }
    }

    [[nodiscard]] static core::Vec3 Vrm0LeafTailOffset(const asset::SkeletonJointDescription& Leaf) {
        const core::Vec3 DirectionInParent = core::SafeNormalize(Leaf.BindTranslation, -core::Axis::Up);
        return glm::inverse(Leaf.BindRotation) * DirectionInParent * Vrm0VirtualTailLengthM;
    }

    const VrmRawSpringBoneData& Raw;
    const asset::SkeletonAssetData& Skeleton;
    const std::unordered_map<usize, u32>& NodeToJointIndex;
    const bool TurnedToEngineForward;
    std::vector<std::vector<u32>> ChildJoints;
    std::vector<bool> JointIsInSpring;
    asset::SpringBoneSetDescription Out;
};

}  // namespace

core::Result<VrmRawSpringBoneData> ExtractVrmSpringBones(const core::Json& RawGltfJson) {
    // glTF and its VRM extensions carry many keys the cooker does not use.
    core::JsonObjectReader Gltf(RawGltfJson, "", core::JsonObjectReader::UnknownKeys::Allow);
    std::vector<GltfNodeTransform> Nodes;
    Gltf.ReadArray("nodes", Nodes, ReadGltfNodeTransform);
    VrmRawSpringBoneData Parsed{};
    Gltf.ReadObject("extensions", [&Nodes, &Parsed](core::JsonObjectReader& Extensions) {
        if (Extensions.Has("VRMC_springBone")) {
            Extensions.ReadObject("VRMC_springBone", [&Nodes, &Parsed](core::JsonObjectReader& SpringBone) {
                ReadVrm1SpringBones(SpringBone, Nodes, Parsed);
            });
            return;
        }
        Extensions.ReadObject("VRM", [&Parsed](core::JsonObjectReader& Vrm) {
            Vrm.ReadObject("secondaryAnimation", [&Parsed](core::JsonObjectReader& Secondary) {
                ReadVrm0SecondaryAnimation(Secondary, Parsed);
            });
        });
    });
    if (core::Result<void> Read = Gltf.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    return Parsed;
}

asset::SpringBoneSetDescription BuildCookedSpringBones(
    const VrmRawSpringBoneData& Raw,
    const asset::SkeletonAssetData& UnifiedSkeleton,
    const std::unordered_map<usize, u32>& NodeToUnifiedJointIndex,
    bool TurnedToEngineForward
) {
    if (Raw.IsEmpty() || UnifiedSkeleton.Joints.empty()) {
        return {};
    }
    return SpringBoneBuild(Raw, UnifiedSkeleton, NodeToUnifiedJointIndex, TurnedToEngineForward).Build();
}

}  // namespace plana::cooker
