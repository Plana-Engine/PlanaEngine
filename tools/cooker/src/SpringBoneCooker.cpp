#include "plana/cooker/SpringBoneCooker.h"

#include <algorithm>
#include <cmath>
#include <format>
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
            Plana.Read("rigid", Out.Rigid);
            Plana.Read("posePull", Out.PosePull);
            Plana.Read("sideJoints", Out.SideNodeIndices);
        });
    });
    Out.HitRadius = std::max(0.0f, Out.HitRadius);
    Out.Stiffness = std::max(0.0f, Out.Stiffness);
    Out.GravityDirection = core::SafeNormalize(Out.GravityDirection, -core::Axis::Up);
    Out.DragForce = std::clamp(Out.DragForce, 0.0f, 1.0f);
    Out.MaxAngleRad = std::max(0.0f, Out.MaxAngleRad);
    Out.PosePull = std::clamp(Out.PosePull, 0.0f, 1.0f);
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
    Description.Rigid = Raw.Rigid;
    Description.PosePull = Raw.PosePull;
    return Description;
}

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
                if (JointIndex < 0 && Index + 1u == Source.Joints.size() && !Destination.Joints.empty()) {
                    Destination.EndTailLocalOffset = RawJoint.NodeLocalTranslation;
                    break;
                }
                const std::string_view CutReason = [&]() -> std::string_view {
                    if (JointIndex < 0) {
                        return "is not in the cooked skeleton";
                    }
                    if (JointUsed[static_cast<usize>(JointIndex)] != 0u) {
                        return "is already in another spring";
                    }
                    if (!Destination.Joints.empty() &&
                        UnifiedSkeleton.Joints[static_cast<usize>(JointIndex)].ParentIndex !=
                            Destination.Joints.back().JointIndex) {
                        return "is not a child of the joint before it";
                    }
                    return {};
                }();
                if (!CutReason.empty()) {
                    PLANA_LOG_WARN(
                        "Spring '{}' ends before joint {}: node {} {}",
                        Source.Name,
                        Index,
                        RawJoint.NodeIndex,
                        CutReason
                    );
                    break;
                }
                const auto JointU = static_cast<usize>(JointIndex);
                JointUsed[JointU] = 1u;
                Destination.Joints.push_back(MakeJointDescription(
                    RawJoint,
                    UnifiedSkeleton.Joints[JointU].Name,
                    static_cast<u32>(JointU),
                    TurnedToEngineForward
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
                        TurnedToEngineForward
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
                    const asset::SkeletonJointDescription& Leaf = UnifiedSkeleton.Joints[LastU];
                    const core::Vec3 DirectionInParent = core::SafeNormalize(Leaf.BindTranslation, -core::Axis::Up);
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
