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
#include "plana/core/Reflection.h"

namespace plana::asset {

namespace {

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
            {"JointName", Collider.JointName},
            {"JointIndex", Collider.JointIndex},
            {"Shape", Collider.Shape == SpringBoneColliderShape::Capsule ? "capsule" : "sphere"},
            {"Offset", core::FieldCodec<core::Vec3>::ToJson(Collider.Offset)},
            {"Radius", Collider.Radius},
        };
        if (Collider.Shape == SpringBoneColliderShape::Capsule) {
            Object["Tail"] = core::FieldCodec<core::Vec3>::ToJson(Collider.Tail);
        }
        CollidersArray.PushBack(std::move(Object));
    }

    core::Json GroupsArray = core::Json::MakeArray();
    for (const SpringBoneColliderGroupDescription& Group : Set.ColliderGroups) {
        GroupsArray.PushBack({
            {"Name", Group.Name},
            {"Colliders", Group.ColliderIndices},
        });
    }

    core::Json SpringsArray = core::Json::MakeArray();
    for (const SpringBoneSpringDescription& Spring : Set.Springs) {
        core::Json JointsArray = core::Json::MakeArray();
        for (const SpringBoneJointDescription& Joint : Spring.Joints) {
            core::Json JointJson{
                {"JointName", Joint.JointName},
                {"JointIndex", Joint.JointIndex},
                {"HitRadius", Joint.HitRadius},
                {"Stiffness", Joint.Stiffness},
                {"GravityPower", Joint.GravityPower},
                {"GravityDirection", core::FieldCodec<core::Vec3>::ToJson(Joint.GravityDirection)},
                {"DragForce", Joint.DragForce},
            };
            if (Joint.MaxAngleRad > 0.0f) {
                JointJson["MaxAngleRad"] = Joint.MaxAngleRad;
            }
            if (Joint.TurnsWithParent) {
                JointJson["Rigid"] = true;
            }
            if (Joint.PullTowardPose > 0.0f) {
                JointJson["PosePull"] = Joint.PullTowardPose;
            }
            if (!Joint.SideJointNames.empty()) {
                JointJson["SideJoints"] = Joint.SideJointNames;
            }
            JointsArray.PushBack(std::move(JointJson));
        }
        SpringsArray.PushBack({
            {"Name", Spring.Name},
            {"CenterJointName", Spring.CenterJointName},
            {"CenterJointIndex", Spring.CenterJointIndex},
            {"ColliderGroups", Spring.ColliderGroupIndices},
            {"EndTailLocalOffset", core::FieldCodec<core::Vec3>::ToJson(Spring.EndTailLocalOffset)},
            {"Joints", std::move(JointsArray)},
        });
    }

    return core::Json{
        {"Colliders", std::move(CollidersArray)},
        {"ColliderGroups", std::move(GroupsArray)},
        {"Springs", std::move(SpringsArray)},
    };
}

void ReadSpringCollider(core::JsonObjectReader& Reader, SpringBoneColliderDescription& Out) {
    Reader.Read("JointName", Out.JointName);
    Reader.Read("JointIndex", Out.JointIndex);
    std::string Shape = "sphere";
    Reader.Read("Shape", Shape);
    if (Shape != "sphere" && Shape != "capsule") {
        Reader.Fail("Shape", "must be sphere or capsule");
    }
    Out.Shape = Shape == "capsule" ? SpringBoneColliderShape::Capsule : SpringBoneColliderShape::Sphere;
    Reader.Read("Offset", Out.Offset);
    Out.Tail = Out.Offset;
    Reader.Read("Tail", Out.Tail);
    Reader.Read("Radius", Out.Radius);
    Out.Radius = NonNegativeOr(Out.Radius, 0.0f);
}

void ReadSpringJoint(core::JsonObjectReader& Reader, SpringBoneJointDescription& Out) {
    Reader.Read("JointName", Out.JointName);
    Reader.Read("JointIndex", Out.JointIndex);
    Reader.Read("HitRadius", Out.HitRadius);
    Reader.Read("Stiffness", Out.Stiffness);
    Reader.Read("GravityPower", Out.GravityPower);
    Reader.Read("GravityDirection", Out.GravityDirection);
    Reader.Read("DragForce", Out.DragForce);
    Reader.Read("MaxAngleRad", Out.MaxAngleRad);
    Reader.Read("Rigid", Out.TurnsWithParent);
    Reader.Read("PosePull", Out.PullTowardPose);
    Reader.Read("SideJoints", Out.SideJointNames);
    Out.HitRadius = NonNegativeOr(Out.HitRadius, 0.0f);
    Out.Stiffness = NonNegativeOr(Out.Stiffness, 1.0f);
    Out.DragForce = std::clamp(Out.DragForce, 0.0f, 1.0f);
    Out.MaxAngleRad = NonNegativeOr(Out.MaxAngleRad, 0.0f);
    Out.PullTowardPose = std::clamp(Out.PullTowardPose, 0.0f, 1.0f);
}

void ReadSpring(core::JsonObjectReader& Reader, SpringBoneSpringDescription& Out) {
    Reader.Read("Name", Out.Name);
    Reader.Read("CenterJointName", Out.CenterJointName);
    Reader.Read("CenterJointIndex", Out.CenterJointIndex);
    if (Out.CenterJointName.empty()) {
        Out.CenterJointIndex = -1;
    }
    Reader.Read("EndTailLocalOffset", Out.EndTailLocalOffset);
    Reader.Read("ColliderGroups", Out.ColliderGroupIndices);
    Reader.ReadArray("Joints", Out.Joints, ReadSpringJoint);
}

void ReadSpringBones(core::JsonObjectReader& Reader, SpringBoneSetDescription& OutSet) {
    SpringBoneSetDescription Source;
    Reader.ReadArray("Colliders", Source.Colliders, ReadSpringCollider);
    Reader.ReadArray("ColliderGroups", Source.ColliderGroups, [](core::JsonObjectReader& Group, auto& Parsed) {
        Group.Read("Name", Parsed.Name);
        Group.Read("Colliders", Parsed.ColliderIndices);
    });
    Reader.ReadArray("Springs", Source.Springs, ReadSpring);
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
            {"JointIndex", Entry.JointIndex},
            {"JointName", Entry.JointName},
            {"BindModelRotation", QuatToJsonWxyz(Entry.BindModelRotation)},
            {"TPoseModelRotation", QuatToJsonWxyz(Entry.TPoseModelRotation)},
        };
    }
    return BonesObject;
}

[[nodiscard]] core::Json SocketsToJson(const HumanoidAvatarData& Avatar) {
    core::Json SocketsArray = core::Json::MakeArray();
    for (const BoneSocketDescription& Socket : Avatar.Sockets) {
        core::Json SocketObject{
            {"Name", Socket.Name},
            {"JointName", Socket.JointName},
            {"JointIndex", Socket.JointIndex},
            {"LocalOffset", core::FieldCodec<core::Vec3>::ToJson(Socket.LocalOffset)},
            {"LocalRotation", QuatToJsonWxyz(Socket.LocalRotation)},
            {"LocalScale", core::FieldCodec<core::Vec3>::ToJson(Socket.LocalScale)},
        };
        if (Socket.ParentBone != HumanoidBoneId::Invalid) {
            SocketObject["ParentBone"] = HumanoidBoneIdToVrmName(Socket.ParentBone);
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
                {"Mesh", Bind.MeshLogicalPath},
                {"MorphName", Bind.MorphTargetName},
                {"MorphIndex", Bind.MorphTargetIndex},
                {"WeightScale", Bind.WeightScale},
            });
        }
        ExpressionsArray.PushBack({
            {"Preset",
             Expression.Preset != ExpressionPresetId::Invalid
                 ? std::string(ExpressionPresetIdToString(Expression.Preset))
                 : Expression.CustomName},
            {"IsBinary", Expression.IsBinary},
            {"MorphBinds", std::move(BindsArray)},
        });
    }
    return ExpressionsArray;
}

[[nodiscard]] core::Json BodyShapesToJson(const HumanoidAvatarData& Avatar) {
    core::Json ShapesArray = core::Json::MakeArray();
    for (const BodyShapeDescription& Shape : Avatar.BodyShapes) {
        ShapesArray.PushBack({
            {"Bone", HumanoidBoneIdToVrmName(Shape.Bone)},
            {"StartM", core::FieldCodec<core::Vec3>::ToJson(Shape.StartM)},
            {"EndM", core::FieldCodec<core::Vec3>::ToJson(Shape.EndM)},
            {"StartRadiusM", Shape.StartRadiusM},
            {"EndRadiusM", Shape.EndRadiusM},
            {"FlatEnds", Shape.FlatEnds},
        });
    }
    return ShapesArray;
}

void ReadBodyShape(core::JsonObjectReader& Shape, BodyShapeDescription& Out) {
    std::string Bone;
    Shape.ReadRequired("Bone", Bone);
    Out.Bone = ParseHumanoidBoneId(Bone);
    if (!Bone.empty() && Out.Bone == HumanoidBoneId::Invalid) {
        Shape.Fail("Bone", "is not a humanoid bone name");
    }
    Shape.Read("StartM", Out.StartM);
    Shape.Read("EndM", Out.EndM);
    Shape.Read("StartRadiusM", Out.StartRadiusM);
    Shape.Read("EndRadiusM", Out.EndRadiusM);
    Shape.Read("FlatEnds", Out.FlatEnds);
}

void ReadBones(core::JsonObjectReader& Bones, std::array<HumanoidBoneMapping, HumanoidBoneCount>& OutBones) {
    for (const std::string& Key : Bones.Keys()) {
        const HumanoidBoneId BoneId = ParseHumanoidBoneId(Key);
        if (BoneId == HumanoidBoneId::Invalid) {
            Bones.Fail(Key, "is not a humanoid bone name");
            return;
        }
        HumanoidBoneMapping& Entry = OutBones[static_cast<usize>(BoneId)];
        const core::Json* Value = Bones.Take(Key);
        if (Value != nullptr && Value->IsString()) {
            Bones.Read(Key, Entry.JointName);
            continue;
        }
        Bones.ReadObject(Key, [&Entry](core::JsonObjectReader& Bone) {
            Bone.Read("JointIndex", Entry.JointIndex);
            Bone.Read("JointName", Entry.JointName);
            ReadQuatWxyz(Bone, "BindModelRotation", Entry.BindModelRotation);
            Entry.TPoseModelRotation = Entry.BindModelRotation;
            ReadQuatWxyz(Bone, "TPoseModelRotation", Entry.TPoseModelRotation);
        });
    }
}

void ReadSocket(core::JsonObjectReader& Socket, BoneSocketDescription& Out) {
    Socket.ReadRequired("Name", Out.Name);
    std::string ParentBone;
    Socket.Read("ParentBone", ParentBone);
    Out.ParentBone = ParseHumanoidBoneId(ParentBone);
    if (!ParentBone.empty() && Out.ParentBone == HumanoidBoneId::Invalid) {
        Socket.Fail("ParentBone", "is not a humanoid bone name");
    }
    Socket.Read("JointName", Out.JointName);
    Socket.Read("JointIndex", Out.JointIndex);
    Socket.Read("LocalOffset", Out.LocalOffset);
    ReadQuatWxyz(Socket, "LocalRotation", Out.LocalRotation);
    Socket.Read("LocalScale", Out.LocalScale);
}

void ReadExpression(core::JsonObjectReader& Expression, ExpressionBindingDescription& Out) {
    Expression.Read("Preset", Out.CustomName);
    Out.Preset = ParseExpressionPresetId(Out.CustomName);
    Expression.Read("IsBinary", Out.IsBinary);
    Expression.ReadArray("MorphBinds", Out.MorphBinds, [](core::JsonObjectReader& Bind, auto& BindOut) {
        Bind.Read("Mesh", BindOut.MeshLogicalPath);
        Bind.Read("MorphName", BindOut.MorphTargetName);
        Bind.Read("MorphIndex", BindOut.MorphTargetIndex);
        Bind.Read("WeightScale", BindOut.WeightScale);
    });
}

}  // namespace

std::string HumanoidAvatarToJsonText(const HumanoidAvatarData& Avatar) {
    core::Json Root{
        {"SchemaVersion", 1},
        {"SkeletonPath", Avatar.SkeletonLogicalPath},
        {"ReferenceHipsHeightM", Avatar.ReferenceHipsHeightM},
        {"TotalHeightM", Avatar.TotalHeightM},
        {"TurnedToEngineForward", Avatar.TurnedToEngineForward},
        {"Bones", BonesToJson(Avatar)},
        {"Sockets", SocketsToJson(Avatar)},
        {"Expressions", ExpressionsToJson(Avatar)},
    };
    if (!Avatar.SpringBones.IsEmpty()) {
        Root["SpringBones"] = SerializeSpringBonesToJson(Avatar.SpringBones);
    }
    if (!Avatar.BodyShapes.empty()) {
        Root["BodyShapes"] = BodyShapesToJson(Avatar);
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
    Reader.Read("SchemaVersion", SchemaVersion);
    if (SchemaVersion != 1) {
        Reader.Fail("SchemaVersion", "must be 1");
    }
    Reader.Read("SkeletonPath", Parsed.SkeletonLogicalPath);
    Reader.Read("ReferenceHipsHeightM", Parsed.ReferenceHipsHeightM);
    Reader.Read("TotalHeightM", Parsed.TotalHeightM);
    Reader.Read("TurnedToEngineForward", Parsed.TurnedToEngineForward);
    Parsed.ReferenceHipsHeightM = std::max(0.10f, Parsed.ReferenceHipsHeightM);
    Parsed.TotalHeightM = std::max(0.20f, Parsed.TotalHeightM);

    Reader.ReadObject("Bones", [&Parsed](core::JsonObjectReader& Bones) {
        ReadBones(Bones, Parsed.Bones);
    });
    Reader.ReadArray("Sockets", Parsed.Sockets, ReadSocket);
    Reader.ReadArray("Expressions", Parsed.Expressions, ReadExpression);
    Reader.ReadArray("BodyShapes", Parsed.BodyShapes, ReadBodyShape);
    Reader.ReadObject("SpringBones", [&Parsed](core::JsonObjectReader& SpringBones) {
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
