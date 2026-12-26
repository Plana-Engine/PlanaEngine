#include "HumanoidBoneRows.h"

#include <algorithm>
#include <array>
#include <format>
#include <utility>

#include "DialogPanel.h"
#include "EditorContext.h"
#include "EntityRows.h"
#include "EntitySelection.h"
#include "plana/agent/EditSource.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/asset/AssetManager.h"
#include "plana/core/Log.h"
#include "plana/core/Result.h"
#include "plana/world/Components.h"
#include "plana/world/World.h"

namespace plana::editor {

namespace {

constexpr std::string_view Section = "Humanoid Bones";

struct BoneGroup {
    std::string_view Name;
    std::string_view LabelKey;
    asset::HumanoidBoneId First;
    asset::HumanoidBoneId Last;
};
constexpr std::array<BoneGroup, 3> Groups = {{
    {.Name = "Body",
     .LabelKey = "editor.bones.body",
     .First = asset::HumanoidBoneId::Hips,
     .Last = asset::HumanoidBoneId::RightHand},
    {
        .Name = "Left Fingers",
        .LabelKey = "editor.bones.left_fingers",
        .First = asset::HumanoidBoneId::LeftThumbMetacarpal,
        .Last = asset::HumanoidBoneId::LeftLittleDistal,
    },
    {
        .Name = "Right Fingers",
        .LabelKey = "editor.bones.right_fingers",
        .First = asset::HumanoidBoneId::RightThumbMetacarpal,
        .Last = asset::HumanoidBoneId::RightLittleDistal,
    },
}};

// "leftUpperArm" is "Left Upper Arm".
std::string BoneLabel(asset::HumanoidBoneId Bone) {
    std::string Name = asset::HumanoidBoneIdToVrmName(Bone);
    Name.front() = static_cast<char>(Name.front() - 'a' + 'A');
    return SpaceWords(Name);
}

// The skinned model that Mesh, a cooked model or one of its meshes, is cooked from; empty for any other mesh.
std::string FindSkinnedModel(const asset::AssetManager& Assets, const std::string& Mesh) {
    for (const std::string& Path : {Mesh, Mesh.substr(0, Mesh.rfind('/'))}) {
        const asset::CookedModelEntry* const Model = Path.empty() ? nullptr : Assets.FindCookedModel(Path);
        if (Model != nullptr && !Model->SkeletonLogicalPath.empty()) {
            return Path;
        }
    }
    return {};
}

// The model of the character at or under Selected; empty when there are characters of several models.
std::string FindCharacterModel(
    const asset::AssetManager& Assets,
    const world::World& WorldRef,
    world::EntityId Selected
) {
    std::vector<std::string> Models;
    WorldRef.Each<world::MeshComponent>([&](world::EntityId Entity, const world::MeshComponent& Mesh) {
        if (!IsUnder(WorldRef, Entity, Selected)) {
            return;
        }
        std::string Model = FindSkinnedModel(Assets, Mesh.MeshAssetPath.GetPath());
        if (!Model.empty() && !std::ranges::contains(Models, Model)) {
            Models.push_back(std::move(Model));
        }
    });
    return Models.size() == 1u ? std::move(Models.front()) : std::string();
}

}  // namespace

void HumanoidBoneRows::Inspect(const std::string& Model) {
    const u64 Revision = Editor.RuntimePtr->GetAssetManager().GetManifestRevision();
    if (Model == InspectedModel && Revision == InspectedRevision) {
        return;
    }
    InspectedModel = Model;
    InspectedRevision = Revision;
    core::Result<core::Json> Found = Editor.Commands->Invoke(
        "humanoid_inspect",
        {{"model", Model}, {"include_joints", true}},
        agent::EditSource::Human()
    );
    Bones = core::Json::MakeObject();
    if (Found) {
        Bones = *std::move(Found);
    } else if (Found.error().Code != core::ErrorCode::NotFound) {
        PLANA_LOG_WARN("The bones of '{}' cannot be shown: {}", Model, Found.error().Message);
    }
}

std::string HumanoidBoneRows::FindJoint(asset::HumanoidBoneId Bone) const {
    const std::string Name = asset::HumanoidBoneIdToVrmName(Bone);
    const core::Json& Set = Bones["set_in_file"];
    return Set.Contains(Name) ? Set.StringOr(Name) : Bones["bones"].StringOr(Name);
}

void HumanoidBoneRows::AddBone(FieldRows& Shown, asset::HumanoidBoneId Bone) const {
    const std::string Name = asset::HumanoidBoneIdToVrmName(Bone);
    const std::string Joint = FindJoint(Bone);
    Shown.AddButton(FieldOwnerKind::HumanoidBone, Name, FieldButton::Pick, BoneLabel(Bone));
    EditorFieldItem& Item = Shown.Items.back();
    Item.Template = FieldRowFile("pick");
    Item.Tip = Name;
    Item.Value = Joint.empty() ? Editor.Translate("editor.bones.none") : Joint;
    if (Bones["set_in_file"].Contains(Name)) {
        const bool Cooked = Bones["bones"].StringOr(Name) == Joint;
        Item.Value =
            Editor.Translate(Cooked ? "editor.bones.set_by_hand" : "editor.bones.not_cooked", {{"joint", Item.Value}});
    }
}

void HumanoidBoneRows::AddRows(FieldRows& Shown, const FieldSections& Sections) {
    const std::string Model = FindCharacterModel(
        Editor.RuntimePtr->GetAssetManager(),
        Editor.RuntimePtr->GetWorld(),
        Editor.Selection.GetActive()
    );
    if (Model.empty()) {
        return;
    }
    Inspect(Model);
    if (Bones.IsEmpty()) {
        return;
    }
    std::vector<asset::HumanoidBoneId> Missing;
    // A model with no humanoid bone at all is most likely an animal or a prop, which lacks nothing.
    if (!Bones["bones"].IsEmpty()) {
        for (const core::Json& Name : Bones["missing_required_bones"].Elements()) {
            const asset::HumanoidBoneId Bone = asset::ParseHumanoidBoneId(*Name.AsString());
            if (FindJoint(Bone).empty()) {
                Missing.push_back(Bone);
            }
        }
    }
    const bool Open = Shown.AddHeader(Section, Editor.Translate("editor.bones.title"), Sections);
    Shown.Items.back().Note = Missing.empty() ? std::string(FileName(Model))
                                              : Editor.Translate("editor.bones.missing", {{"count", Missing.size()}});
    if (!Open) {
        return;
    }
    for (const asset::HumanoidBoneId Bone : Missing) {
        AddBone(Shown, Bone);
        Shown.Items.back().LabelStyle = "editor_error";
    }
    for (const BoneGroup& Group : Groups) {
        if (!Shown.AddGroup(std::format("{}/{}", Section, Group.Name), Editor.Translate(Group.LabelKey), Sections)) {
            continue;
        }
        for (u8 Index = static_cast<u8>(Group.First); Index <= static_cast<u8>(Group.Last); ++Index) {
            const auto Bone = static_cast<asset::HumanoidBoneId>(Index);
            if (!std::ranges::contains(Missing, Bone)) {
                AddBone(Shown, Bone);
            }
        }
    }
}

std::string HumanoidBoneRows::GetPickTitle() const {
    return Editor.Translate("editor.bones.pick", {{"bone", BoneLabel(PickedBone)}});
}

void HumanoidBoneRows::SaveJoint(const core::Json& Joint) {
    const core::Json Params{
        {"model", InspectedModel},
        {"bones", {{asset::HumanoidBoneIdToVrmName(PickedBone), Joint}}},
    };
    const core::Result<core::Json> Saved = Editor.InvokeAsPerson("humanoid_save", Params);
    if (!Saved) {
        return;
    }
    Editor.StatusBanner = Editor.Translate(
        InspectedModel.starts_with("engine://") ? "editor.bones.saved_engine" : "editor.bones.saved_game",
        {{"file", Saved->StringOr("file")}}
    );
    InspectedModel.clear();
}

std::vector<DialogChoice> HumanoidBoneRows::ListJointChoices() {
    std::vector<DialogChoice> Choices = {
        {
            .Label = Editor.Translate("editor.bones.find"),
            .Detail = Editor.Translate("editor.bones.find_note"),
            .Run =
                [this] {
                    SaveJoint(nullptr);
                },
        },
        {
            .Label = Editor.Translate("editor.bones.none"),
            .Detail = Editor.Translate("editor.bones.none_note"),
            .Run = [this] {
                SaveJoint("");
            },
        },
    };
    for (const core::Json& Joint : Bones["joints"].Elements()) {
        const std::string& Name = *Joint.AsString();
        std::string UsedBy;
        for (u8 Index = 0; Index < asset::HumanoidBoneCount; ++Index) {
            const auto Bone = static_cast<asset::HumanoidBoneId>(Index);
            if (FindJoint(Bone) == Name) {
                UsedBy = BoneLabel(Bone);
            }
        }
        Choices.push_back(
            DialogChoice{
                .Label = Name,
                .Detail = std::move(UsedBy),
                .Run = [this, Name] {
                    SaveJoint(Name);
                },
            }
        );
    }
    return Choices;
}

}  // namespace plana::editor
