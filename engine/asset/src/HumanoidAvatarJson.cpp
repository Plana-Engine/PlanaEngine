#include <algorithm>
#include <array>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "plana/asset/HumanoidTypes.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/JsonObjectReader.h"

namespace plana::asset {

namespace {

[[nodiscard]] core::Json Vec3ToJson(const core::Vec3& Value) {
    return core::Json::MakeArray({Value.x, Value.y, Value.z});
}

[[nodiscard]] core::Json QuatToJsonWxyz(const core::Quat& Value) {
    return core::Json::MakeArray({Value.w, Value.x, Value.y, Value.z});
}

void ReadQuatWxyz(core::JsonObjectReader& Reader, std::string_view Key, core::Quat& OutQuat) {
    std::optional<core::Vec4> Wxyz;
    Reader.Read(Key, Wxyz);
    if (Wxyz) {
        OutQuat = core::SafeNormalizeQuat(core::Quat{Wxyz->x, Wxyz->y, Wxyz->z, Wxyz->w});
    }
}

[[nodiscard]] f32 NonNegativeOr(f32 Value, f32 Fallback) noexcept {
    return Value >= 0.0f ? Value : Fallback;
}

core::Json SerializeSpringBonesToJson(const SpringBoneSetDescription& Set) {
    core::Json CollidersArray = core::Json::MakeArray();
    for (const SpringBoneColliderDescription& Collider : Set.Colliders) {
        core::Json Object{
            {"joint_name", Collider.JointName},
            {"joint_index", Collider.JointIndex},
            {"shape", Collider.Shape == SpringBoneColliderShape::Capsule ? "capsule" : "sphere"},
            {"offset", Vec3ToJson(Collider.Offset)},
            {"radius", Collider.Radius},
        };
        if (Collider.Shape == SpringBoneColliderShape::Capsule) {
            Object["tail"] = Vec3ToJson(Collider.Tail);
        }
        CollidersArray.PushBack(std::move(Object));
    }

    core::Json GroupsArray = core::Json::MakeArray();
    for (const SpringBoneColliderGroupDescription& Group : Set.ColliderGroups) {
        GroupsArray.PushBack({
            {"name", Group.Name},
            {"colliders", Group.ColliderIndices},
        });
    }

    core::Json SpringsArray = core::Json::MakeArray();
    for (const SpringBoneSpringDescription& Spring : Set.Springs) {
        core::Json JointsArray = core::Json::MakeArray();
        for (const SpringBoneJointDescription& Joint : Spring.Joints) {
            core::Json JointJson{
                {"joint_name", Joint.JointName},
                {"joint_index", Joint.JointIndex},
                {"hit_radius", Joint.HitRadius},
                {"stiffness", Joint.Stiffness},
                {"gravity_power", Joint.GravityPower},
                {"gravity_direction", Vec3ToJson(Joint.GravityDirection)},
                {"drag_force", Joint.DragForce},
            };
            if (Joint.MaxAngleRad > 0.0f) {
                JointJson["max_angle_rad"] = Joint.MaxAngleRad;
            }
            if (Joint.TurnsWithParent) {
                JointJson["rigid"] = true;
            }
            if (Joint.PullTowardPose > 0.0f) {
                JointJson["pose_pull"] = Joint.PullTowardPose;
            }
            if (!Joint.SideJointNames.empty()) {
                JointJson["side_joints"] = Joint.SideJointNames;
            }
            JointsArray.PushBack(std::move(JointJson));
        }
        SpringsArray.PushBack({
            {"name", Spring.Name},
            {"center_joint_name", Spring.CenterJointName},
            {"center_joint_index", Spring.CenterJointIndex},
            {"collider_groups", Spring.ColliderGroupIndices},
            {"end_tail_local_offset", Vec3ToJson(Spring.EndTailLocalOffset)},
            {"joints", std::move(JointsArray)},
        });
    }

    return core::Json{
        {"colliders", std::move(CollidersArray)},
        {"collider_groups", std::move(GroupsArray)},
        {"springs", std::move(SpringsArray)},
    };
}

void ReadSpringCollider(core::JsonObjectReader& Reader, SpringBoneColliderDescription& Out) {
    Reader.Read("joint_name", Out.JointName);
    Reader.Read("joint_index", Out.JointIndex);
    std::string Shape = "sphere";
    Reader.Read("shape", Shape);
    if (Shape != "sphere" && Shape != "capsule") {
        Reader.Fail("shape", "must be sphere or capsule");
    }
    Out.Shape = Shape == "capsule" ? SpringBoneColliderShape::Capsule : SpringBoneColliderShape::Sphere;
    Reader.Read("offset", Out.Offset);
    Out.Tail = Out.Offset;
    Reader.Read("tail", Out.Tail);
    Reader.Read("radius", Out.Radius);
    Out.Radius = NonNegativeOr(Out.Radius, 0.0f);
}

void ReadSpringJoint(core::JsonObjectReader& Reader, SpringBoneJointDescription& Out) {
    Reader.Read("joint_name", Out.JointName);
    Reader.Read("joint_index", Out.JointIndex);
    Reader.Read("hit_radius", Out.HitRadius);
    Reader.Read("stiffness", Out.Stiffness);
    Reader.Read("gravity_power", Out.GravityPower);
    Reader.Read("gravity_direction", Out.GravityDirection);
    Reader.Read("drag_force", Out.DragForce);
    Reader.Read("max_angle_rad", Out.MaxAngleRad);
    Reader.Read("rigid", Out.TurnsWithParent);
    Reader.Read("pose_pull", Out.PullTowardPose);
    Reader.Read("side_joints", Out.SideJointNames);
    Out.HitRadius = NonNegativeOr(Out.HitRadius, 0.0f);
    Out.Stiffness = NonNegativeOr(Out.Stiffness, 1.0f);
    Out.DragForce = std::clamp(Out.DragForce, 0.0f, 1.0f);
    Out.MaxAngleRad = NonNegativeOr(Out.MaxAngleRad, 0.0f);
    Out.PullTowardPose = std::clamp(Out.PullTowardPose, 0.0f, 1.0f);
}

void ReadSpring(core::JsonObjectReader& Reader, SpringBoneSpringDescription& Out) {
    Reader.Read("name", Out.Name);
    Reader.Read("center_joint_name", Out.CenterJointName);
    Reader.Read("center_joint_index", Out.CenterJointIndex);
    if (Out.CenterJointName.empty()) {
        Out.CenterJointIndex = -1;
    }
    Reader.Read("end_tail_local_offset", Out.EndTailLocalOffset);
    Reader.Read("collider_groups", Out.ColliderGroupIndices);
    Reader.ReadArray("joints", Out.Joints, ReadSpringJoint);
}

void ReadSpringBones(core::JsonObjectReader& Reader, SpringBoneSetDescription& OutSet) {
    SpringBoneSetDescription Source;
    Reader.ReadArray("colliders", Source.Colliders, ReadSpringCollider);
    Reader.ReadArray("collider_groups", Source.ColliderGroups, [](core::JsonObjectReader& Group, auto& Parsed) {
        Group.Read("name", Parsed.Name);
        Group.Read("colliders", Parsed.ColliderIndices);
    });
    Reader.ReadArray("springs", Source.Springs, ReadSpring);
    if (Reader.HasError()) {
        return;
    }

    SpringBoneSetDescription Set;
    std::vector<i32> ColliderRemap(Source.Colliders.size(), -1);
    for (usize Index = 0; Index < Source.Colliders.size(); ++Index) {
        if (!Source.Colliders[Index].JointName.empty()) {
            ColliderRemap[Index] = static_cast<i32>(Set.Colliders.size());
            Set.Colliders.push_back(std::move(Source.Colliders[Index]));
        }
    }
    const auto Remap = [](const std::vector<u32>& Raw, const std::vector<i32>& Table, std::vector<u32>& Out) {
        Out.clear();
        for (const u32 Index : Raw) {
            if (Index < Table.size() && Table[Index] >= 0) {
                Out.push_back(static_cast<u32>(Table[Index]));
            }
        }
    };
    std::vector<i32> GroupRemap(Source.ColliderGroups.size(), -1);
    for (usize Index = 0; Index < Source.ColliderGroups.size(); ++Index) {
        SpringBoneColliderGroupDescription Group = std::move(Source.ColliderGroups[Index]);
        const std::vector<u32> RawColliders = std::move(Group.ColliderIndices);
        Remap(RawColliders, ColliderRemap, Group.ColliderIndices);
        GroupRemap[Index] = static_cast<i32>(Set.ColliderGroups.size());
        Set.ColliderGroups.push_back(std::move(Group));
    }
    for (SpringBoneSpringDescription& Spring : Source.Springs) {
        const std::vector<u32> RawGroups = std::move(Spring.ColliderGroupIndices);
        Remap(RawGroups, GroupRemap, Spring.ColliderGroupIndices);
        std::erase_if(Spring.Joints, [](const SpringBoneJointDescription& Joint) {
            return Joint.JointName.empty();
        });
        if (!Spring.Joints.empty()) {
            Set.Springs.push_back(std::move(Spring));
        }
    }
    OutSet = std::move(Set);
}

[[nodiscard]] core::Json BonesToJson(const HumanoidAvatarData& Avatar) {
    core::Json BonesObject = core::Json::MakeObject();
    for (usize Index = 0; Index < HumanoidBoneCount; ++Index) {
        const HumanoidBoneMapping& Entry = Avatar.Bones[Index];
        if (!Entry.IsMapped() && Entry.JointName.empty()) {
            continue;
        }
        const auto BoneId = static_cast<HumanoidBoneId>(Index);
        BonesObject[HumanoidBoneIdToVrmName(BoneId)] = {
            {"joint_index", Entry.JointIndex},
            {"joint_name", Entry.JointName},
            {"bind_model_rotation", QuatToJsonWxyz(Entry.BindModelRotation)},
            {"tpose_model_rotation", QuatToJsonWxyz(Entry.TPoseModelRotation)},
        };
    }
    return BonesObject;
}

[[nodiscard]] core::Json SocketsToJson(const HumanoidAvatarData& Avatar) {
    core::Json SocketsArray = core::Json::MakeArray();
    for (const BoneSocketDescription& Socket : Avatar.Sockets) {
        core::Json SocketObject{
            {"name", Socket.Name},
            {"joint_name", Socket.JointName},
            {"joint_index", Socket.JointIndex},
            {"local_offset", Vec3ToJson(Socket.LocalOffset)},
            {"local_rotation", QuatToJsonWxyz(Socket.LocalRotation)},
            {"local_scale", Vec3ToJson(Socket.LocalScale)},
        };
        if (Socket.ParentBone != HumanoidBoneId::Invalid) {
            SocketObject["parent_bone"] = HumanoidBoneIdToVrmName(Socket.ParentBone);
        }
        SocketsArray.PushBack(std::move(SocketObject));
    }
    return SocketsArray;
}

[[nodiscard]] core::Json ExpressionsToJson(const HumanoidAvatarData& Avatar) {
    core::Json ExpressionsArray = core::Json::MakeArray();
    for (const ExpressionBindingDescription& Expression : Avatar.Expressions) {
        core::Json BindsArray = core::Json::MakeArray();
        for (const MorphTargetBindDescription& Bind : Expression.MorphBinds) {
            BindsArray.PushBack({
                {"mesh", Bind.MeshLogicalPath},
                {"morph_name", Bind.MorphTargetName},
                {"morph_index", Bind.MorphTargetIndex},
                {"weight_scale", Bind.WeightScale},
            });
        }
        ExpressionsArray.PushBack({
            {"preset",
             Expression.Preset != ExpressionPresetId::Invalid
                 ? std::string(ExpressionPresetIdToString(Expression.Preset))
                 : Expression.CustomName},
            {"is_binary", Expression.IsBinary},
            {"morph_binds", std::move(BindsArray)},
        });
    }
    return ExpressionsArray;
}

[[nodiscard]] core::Json BodyShapesToJson(const HumanoidAvatarData& Avatar) {
    core::Json ShapesArray = core::Json::MakeArray();
    for (const BodyShapeDescription& Shape : Avatar.BodyShapes) {
        ShapesArray.PushBack({
            {"bone", HumanoidBoneIdToVrmName(Shape.Bone)},
            {"start_m", Vec3ToJson(Shape.StartM)},
            {"end_m", Vec3ToJson(Shape.EndM)},
            {"start_radius_m", Shape.StartRadiusM},
            {"end_radius_m", Shape.EndRadiusM},
            {"flat_ends", Shape.FlatEnds},
        });
    }
    return ShapesArray;
}

void ReadBodyShape(core::JsonObjectReader& Shape, BodyShapeDescription& Out) {
    std::string Bone;
    Shape.ReadRequired("bone", Bone);
    Out.Bone = ParseHumanoidBoneId(Bone);
    if (!Bone.empty() && Out.Bone == HumanoidBoneId::Invalid) {
        Shape.Fail("bone", "is not a humanoid bone name");
    }
    Shape.Read("start_m", Out.StartM);
    Shape.Read("end_m", Out.EndM);
    Shape.Read("start_radius_m", Out.StartRadiusM);
    Shape.Read("end_radius_m", Out.EndRadiusM);
    Shape.Read("flat_ends", Out.FlatEnds);
}

void ReadBones(core::JsonObjectReader& Bones, std::array<HumanoidBoneMapping, HumanoidBoneCount>& OutBones) {
    for (const std::string& Key : Bones.Keys()) {
        const HumanoidBoneId BoneId = ParseHumanoidBoneId(Key);
        if (BoneId == HumanoidBoneId::Invalid) {
            Bones.Fail(Key, "is not a humanoid bone name");
            return;
        }
        HumanoidBoneMapping& Entry = OutBones[static_cast<usize>(BoneId)];
        const core::Json* Value = Bones.Find(Key);
        if (Value != nullptr && Value->IsString()) {
            Bones.Read(Key, Entry.JointName);
            continue;
        }
        Bones.ReadObject(Key, [&Entry](core::JsonObjectReader& Bone) {
            Bone.Read("joint_index", Entry.JointIndex);
            Bone.Read("joint_name", Entry.JointName);
            ReadQuatWxyz(Bone, "bind_model_rotation", Entry.BindModelRotation);
            Entry.TPoseModelRotation = Entry.BindModelRotation;
            ReadQuatWxyz(Bone, "tpose_model_rotation", Entry.TPoseModelRotation);
        });
    }
}

void ReadSocket(core::JsonObjectReader& Socket, BoneSocketDescription& Out) {
    Socket.ReadRequired("name", Out.Name);
    std::string ParentBone;
    Socket.Read("parent_bone", ParentBone);
    Out.ParentBone = ParseHumanoidBoneId(ParentBone);
    if (!ParentBone.empty() && Out.ParentBone == HumanoidBoneId::Invalid) {
        Socket.Fail("parent_bone", "is not a humanoid bone name");
    }
    Socket.Read("joint_name", Out.JointName);
    Socket.Read("joint_index", Out.JointIndex);
    Socket.Read("local_offset", Out.LocalOffset);
    ReadQuatWxyz(Socket, "local_rotation", Out.LocalRotation);
    Socket.Read("local_scale", Out.LocalScale);
}

void ReadExpression(core::JsonObjectReader& Expression, ExpressionBindingDescription& Out) {
    Expression.Read("preset", Out.CustomName);
    Out.Preset = ParseExpressionPresetId(Out.CustomName);
    Expression.Read("is_binary", Out.IsBinary);
    Expression.ReadArray("morph_binds", Out.MorphBinds, [](core::JsonObjectReader& Bind, auto& BindOut) {
        Bind.Read("mesh", BindOut.MeshLogicalPath);
        Bind.Read("morph_name", BindOut.MorphTargetName);
        Bind.Read("morph_index", BindOut.MorphTargetIndex);
        Bind.Read("weight_scale", BindOut.WeightScale);
    });
}

}  // namespace

std::string HumanoidAvatarToJsonText(const HumanoidAvatarData& Avatar) {
    core::Json Root{
        {"schema_version", 1},
        {"skeleton_path", Avatar.SkeletonLogicalPath},
        {"reference_hips_height_m", Avatar.ReferenceHipsHeightM},
        {"total_height_m", Avatar.TotalHeightM},
        {"turned_to_engine_forward", Avatar.TurnedToEngineForward},
        {"arm_spread_deg", Avatar.ArmSpreadDeg},
        {"bones", BonesToJson(Avatar)},
        {"sockets", SocketsToJson(Avatar)},
        {"expressions", ExpressionsToJson(Avatar)},
    };
    if (!Avatar.SpringBones.IsEmpty()) {
        Root["spring_bones"] = SerializeSpringBonesToJson(Avatar.SpringBones);
    }
    if (!Avatar.BodyShapes.empty()) {
        Root["body_shapes"] = BodyShapesToJson(Avatar);
    }
    return core::ToCanonicalJsonText(Root);
}

core::Result<HumanoidAvatarData> HumanoidAvatarFromJsonText(
    std::string_view JsonText,
    const SkeletonAssetData* OptionalSkeleton
) {
    const core::Result<core::Json> Root = core::Json::Parse(JsonText);
    if (!Root) {
        return core::Fail(Root.error().WithContext("avatar"));
    }
    core::JsonObjectReader Reader(*Root, "avatar");
    HumanoidAvatarData Parsed{};
    u32 SchemaVersion = 1;
    Reader.Read("schema_version", SchemaVersion);
    if (SchemaVersion != 1) {
        Reader.Fail("schema_version", "must be 1");
    }
    Reader.Read("skeleton_path", Parsed.SkeletonLogicalPath);
    Reader.Read("reference_hips_height_m", Parsed.ReferenceHipsHeightM);
    Reader.Read("total_height_m", Parsed.TotalHeightM);
    Reader.Read("turned_to_engine_forward", Parsed.TurnedToEngineForward);
    Reader.Read("arm_spread_deg", Parsed.ArmSpreadDeg);
    Parsed.ReferenceHipsHeightM = std::max(0.10f, Parsed.ReferenceHipsHeightM);
    Parsed.TotalHeightM = std::max(0.20f, Parsed.TotalHeightM);

    Reader.ReadObject("bones", [&Parsed](core::JsonObjectReader& Bones) {
        ReadBones(Bones, Parsed.Bones);
    });
    Reader.ReadArray("sockets", Parsed.Sockets, ReadSocket);
    Reader.ReadArray("expressions", Parsed.Expressions, ReadExpression);
    Reader.ReadArray("body_shapes", Parsed.BodyShapes, ReadBodyShape);
    Reader.ReadObject("spring_bones", [&Parsed](core::JsonObjectReader& SpringBones) {
        ReadSpringBones(SpringBones, Parsed.SpringBones);
    });

    if (core::Result<void> Read = Reader.Finish(); !Read) {
        return core::Fail(std::move(Read).error());
    }
    if (OptionalSkeleton != nullptr) {
        Parsed.ResolveJointIndices(*OptionalSkeleton);
    }
    PopulateDefaultHumanoidSockets(Parsed);
    return Parsed;
}

}  // namespace plana::asset
