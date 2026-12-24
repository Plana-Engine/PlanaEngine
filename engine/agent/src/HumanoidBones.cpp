#include "plana/agent/HumanoidBones.h"

#include <format>
#include <string>
#include <utility>

#include "ModelSourceFiles.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/CanonicalJson.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"

namespace plana::agent {

namespace {

constexpr std::string_view BonesKey = "humanoid_bones";

[[nodiscard]] core::Result<asset::SkeletonAssetPtr> LoadModelSkeleton(
    asset::AssetManager& Assets,
    std::string_view Model
) {
    const asset::CookedModelEntry* const Entry = Assets.FindModelPrefab(Model);
    if (Entry == nullptr) {
        return core::Fail(core::ErrorCode::NotFound, std::format("'{}' is not a cooked model", Model));
    }
    if (Entry->SkeletonLogicalPath.empty()) {
        return core::Fail(core::ErrorCode::NotFound, std::format("the model '{}' has no skeleton", Model));
    }
    const asset::SkeletonLease Lease = Assets.LoadSkeletonSync(Entry->SkeletonLogicalPath);
    asset::SkeletonAssetPtr Skeleton = Assets.GetSkeleton(Lease.Get());
    if (Skeleton == nullptr) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format("the skeleton '{}' does not load", Entry->SkeletonLogicalPath)
        );
    }
    return Skeleton;
}

// The .cook.json of the model; it need not exist yet.
[[nodiscard]] core::Result<std::string> FindSidecar(runtime::Runtime& TargetRuntime, std::string_view Model) {
    const std::optional<std::string> Source = FindModelSourceFile(TargetRuntime.GetVfs(), Model);
    if (!Source) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format("the file the model '{}' is cooked from is not in the content folders", Model)
        );
    }
    return CookSidecarPath(*Source);
}

[[nodiscard]] core::Result<core::Json> TakeBonesOfFile(const core::Json& Document, std::string_view File) {
    const core::Json* const Bones = Document.Find(BonesKey);
    if (Bones == nullptr) {
        return core::Json::MakeObject();
    }
    if (!Bones->IsObject()) {
        return core::Fail(core::ErrorCode::InvalidData, std::format("{}: \"{}\" is not an object", File, BonesKey));
    }
    return *Bones;
}

// The cooker refuses a file in which two bones use one joint.
[[nodiscard]] core::Result<void> CheckJointsUsedOnce(const core::Json& Bones) {
    for (const auto& [Bone, Joint] : Bones.Members()) {
        for (const auto& [Other, OtherJoint] : Bones.Members()) {
            if (Bone < Other && Joint == OtherJoint && Joint != core::Json("")) {
                return core::Fail(
                    core::ErrorCode::InvalidData,
                    std::format("{} and {} both use the joint {}", Bone, Other, core::ToCanonicalJsonText(Joint))
                );
            }
        }
    }
    return {};
}

[[nodiscard]] core::Result<void> SetBone(
    core::Json& Bones,
    std::string_view BoneName,
    const core::Json& Joint,
    const asset::SkeletonAssetData& Skeleton
) {
    const asset::HumanoidBoneId Bone = asset::ParseHumanoidBoneId(BoneName);
    if (Bone == asset::HumanoidBoneId::Invalid) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("'{}' is not a humanoid bone name (VRM 1.0, such as leftUpperArm)", BoneName)
        );
    }
    const std::string Name = asset::HumanoidBoneIdToVrmName(Bone);
    if (Joint.IsNull()) {
        Bones.Erase(Name);
        return {};
    }
    const std::string* const JointName = Joint.AsString();
    if (JointName == nullptr) {
        return core::Fail(
            core::ErrorCode::InvalidData,
            std::format("{} must be a joint name, \"\" (the model has no such bone) or null", Name)
        );
    }
    if (!JointName->empty() && Skeleton.FindJointIndexByName(*JointName) < 0) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format("{} names '{}', which is not a joint of the model", Name, *JointName)
        );
    }
    Bones[Name] = *JointName;
    return {};
}

}  // namespace

core::Result<core::Json> InspectHumanoidBones(
    runtime::Runtime& TargetRuntime,
    std::string_view Model,
    bool IncludeJoints
) {
    asset::AssetManager& Assets = TargetRuntime.GetAssetManager();
    const core::Result<asset::SkeletonAssetPtr> Skeleton = LoadModelSkeleton(Assets, Model);
    if (!Skeleton) {
        return core::Fail(Skeleton.error());
    }
    const asset::HumanoidAvatarPtr Avatar = Assets.FindOrLoadAvatar((*Skeleton)->LogicalPath);
    if (Avatar == nullptr) {
        return core::Fail(core::ErrorCode::NotFound, std::format("the model '{}' has no humanoid avatar", Model));
    }
    core::Json Bones = core::Json::MakeObject();
    for (usize Index = 0; Index < asset::HumanoidBoneCount; ++Index) {
        if (Avatar->Bones[Index].IsMapped()) {
            Bones[asset::HumanoidBoneIdToVrmName(static_cast<asset::HumanoidBoneId>(Index))] =
                Avatar->Bones[Index].JointName;
        }
    }
    core::Json Result{
        {"model", std::string(Model)},
        {"bones", std::move(Bones)},
        {"missing_required_bones", Avatar->ListMissingRequiredBones()},
    };
    if (const core::Result<std::string> File = FindSidecar(TargetRuntime, Model)) {
        const core::Result<core::Json> Document = ReadJsonObjectFile(TargetRuntime.GetVfs(), *File);
        if (!Document) {
            return core::Fail(Document.error());
        }
        core::Result<core::Json> Saved = TakeBonesOfFile(*Document, *File);
        if (!Saved) {
            return Saved;
        }
        Result["file"] = *File;
        Result["set_in_file"] = *std::move(Saved);
    }
    if (IncludeJoints) {
        core::Json Joints = core::Json::MakeArray();
        for (const asset::SkeletonJointDescription& Joint : (*Skeleton)->Joints) {
            Joints.PushBack(Joint.Name);
        }
        Result["joints"] = std::move(Joints);
    }
    return Result;
}

core::Result<core::Json> SaveHumanoidBones(
    runtime::Runtime& TargetRuntime,
    std::string_view Model,
    const core::Json& Bones
) {
    if (!Bones.IsObject() || Bones.IsEmpty()) {
        return core::Fail(core::ErrorCode::InvalidData, "bones must be a non-empty JSON object");
    }
    const core::Result<asset::SkeletonAssetPtr> Skeleton = LoadModelSkeleton(TargetRuntime.GetAssetManager(), Model);
    if (!Skeleton) {
        return core::Fail(Skeleton.error());
    }
    const core::Result<std::string> File = FindSidecar(TargetRuntime, Model);
    if (!File) {
        return core::Fail(File.error());
    }
    platform::VirtualFileSystem& Vfs = TargetRuntime.GetVfs();
    core::Result<core::Json> Document = ReadJsonObjectFile(Vfs, *File);
    if (!Document) {
        return Document;
    }
    core::Result<core::Json> Saved = TakeBonesOfFile(*Document, *File);
    if (!Saved) {
        return Saved;
    }
    for (const auto& [Name, Joint] : Bones.Members()) {
        if (const core::Result<void> Set = SetBone(*Saved, Name, Joint, **Skeleton); !Set) {
            return core::Fail(Set.error());
        }
    }
    if (const core::Result<void> Checked = CheckJointsUsedOnce(*Saved); !Checked) {
        return core::Fail(Checked.error());
    }
    if (Saved->IsEmpty()) {
        Document->Erase(BonesKey);
    } else {
        (*Document)[BonesKey] = *Saved;
    }
    if (core::Result<void> Written = Vfs.WriteTextAtomic(*File, core::ToCanonicalJsonText(*Document)); !Written) {
        return core::Fail(std::move(Written).error());
    }
    return core::Json{{"model", std::string(Model)}, {"file", *File}, {"set_in_file", *std::move(Saved)}};
}

}  // namespace plana::agent
