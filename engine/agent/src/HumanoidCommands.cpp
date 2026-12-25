#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "EditorCommandGroups.h"
#include "ModelSourceFiles.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/asset/AssetManager.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/CanonicalJson.h"
#include "plana/core/Json.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/platform/FileSystem.h"
#include "plana/runtime/Runtime.h"
#include "plana/world/World.h"

namespace plana::agent {

namespace {

struct HumanoidInspectParams {
    std::string Model;
    bool IncludeJoints = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<HumanoidInspectParams>()
                .Field("Model", &HumanoidInspectParams::Model)
                .Required()
                .Describe("A cooked model name, such as game://models/hero")
                .Field("IncludeJoints", &HumanoidInspectParams::IncludeJoints)
                .Describe("Also list every joint of the model")
                .Build();
        return Descriptor;
    }
};

struct HumanoidSaveParams {
    std::string Model;
    core::Json Bones;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType() {
        static const core::TypeDescriptor Descriptor =
            core::TypeBuilder<HumanoidSaveParams>()
                .Field("Model", &HumanoidSaveParams::Model)
                .Required()
                .Describe("A cooked model name, such as game://models/hero")
                .Field("Bones", &HumanoidSaveParams::Bones)
                .Required()
                .Describe(
                    "Humanoid bone -> joint of the model, such as {\"leftHand\": \"Paw_L\"}. \"\" says the model "
                    "has no such bone, null lets the cooker find it by name again"
                )
                .Build();
        return Descriptor;
    }
};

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

core::Result<core::Json> HandleHumanoidInspect(EditorCommandRegistry& Commands, const HumanoidInspectParams& Params) {
    runtime::Runtime& TargetRuntime = Commands.GetRuntime();
    asset::AssetManager& Assets = TargetRuntime.GetAssetManager();
    const core::Result<asset::SkeletonAssetPtr> Skeleton = LoadModelSkeleton(Assets, Params.Model);
    if (!Skeleton) {
        return core::Fail(Skeleton.error());
    }
    const asset::HumanoidAvatarPtr Avatar = Assets.FindOrLoadAvatar((*Skeleton)->LogicalPath);
    if (Avatar == nullptr) {
        return core::Fail(
            core::ErrorCode::NotFound,
            std::format("the model '{}' has no humanoid avatar", Params.Model)
        );
    }
    core::Json Bones = core::Json::MakeObject();
    for (usize Index = 0; Index < asset::HumanoidBoneCount; ++Index) {
        if (Avatar->Bones[Index].IsMapped()) {
            Bones[asset::HumanoidBoneIdToVrmName(static_cast<asset::HumanoidBoneId>(Index))] =
                Avatar->Bones[Index].JointName;
        }
    }
    core::Json Result{
        {"model", Params.Model},
        {"bones", std::move(Bones)},
        {"missing_required_bones", Avatar->ListMissingRequiredBones()},
    };
    if (const core::Result<std::string> File = FindSidecar(TargetRuntime, Params.Model)) {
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
    if (Params.IncludeJoints) {
        core::Json Joints = core::Json::MakeArray();
        for (const asset::SkeletonJointDescription& Joint : (*Skeleton)->Joints) {
            Joints.PushBack(Joint.Name);
        }
        Result["joints"] = std::move(Joints);
    }
    return Result;
}

// Merges Bones into the "humanoid_bones" of the model's .cook.json.
core::Result<core::Json> HandleHumanoidSave(EditorCommandRegistry& Commands, const HumanoidSaveParams& Params) {
    runtime::Runtime& TargetRuntime = Commands.GetRuntime();
    if (!Params.Bones.IsObject() || Params.Bones.IsEmpty()) {
        return core::Fail(core::ErrorCode::InvalidData, "bones must be a non-empty JSON object");
    }
    const core::Result<asset::SkeletonAssetPtr> Skeleton =
        LoadModelSkeleton(TargetRuntime.GetAssetManager(), Params.Model);
    if (!Skeleton) {
        return core::Fail(Skeleton.error());
    }
    const core::Result<std::string> File = FindSidecar(TargetRuntime, Params.Model);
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
    for (const auto& [Name, Joint] : Params.Bones.Members()) {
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
    return core::Json{{"model", Params.Model}, {"file", *File}, {"set_in_file", *std::move(Saved)}};
}

}  // namespace

std::vector<EditorCommand> ListHumanoidCommands(const world::World&) {
    return {
        MakeCommand<EditorCommandKind::Query, &HandleHumanoidInspect>(
            "humanoid_inspect",
            "Which bone of a cooked character model is which humanoid bone: bones (VRM 1.0 name -> joint), "
            "missing_required_bones (humanoid clips do not play right without them) and set_in_file (the bones its "
            ".cook.json names; the cooker found the rest by their names)"
        ),
        MakeCommand<EditorCommandKind::Control, &HandleHumanoidSave>(
            "humanoid_save",
            "Correct which bone of a character model is which humanoid bone: writes bones into the "
            "\"humanoid_bones\" of the model's .cook.json and keeps the others there. A game's model is cooked again "
            "right away (engine_state 'hot_reload' shows a failure), an engine model by the next build"
        ),
    };
}

}  // namespace plana::agent
