#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "FieldRows.h"
#include "plana/asset/HumanoidTypes.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"

namespace plana::editor {

struct DialogChoice;
struct EditorContext;

// The Humanoid Bones section of Details: which joint of the selected character's model is which humanoid bone, as
// humanoid_inspect tells it. A click on a bone picks another joint, which humanoid_save writes.
class HumanoidBoneRows {
public:
    explicit HumanoidBoneRows(EditorContext& InEditor)
        : Editor(InEditor) {}

    void AddRows(FieldRows& Shown, const FieldSections& Sections);
    // The bone whose joint the dialog asks for.
    void SetPickedBone(asset::HumanoidBoneId Bone) noexcept {
        PickedBone = Bone;
    }
    [[nodiscard]] std::string GetPickTitle() const;
    [[nodiscard]] std::vector<DialogChoice> ListJointChoices();

private:
    // Asks humanoid_inspect again only when the model or its cooked files changed.
    void Inspect(const std::string& Model);
    void AddBone(FieldRows& Shown, asset::HumanoidBoneId Bone) const;
    // The joint of Bone: what the .cook.json says, else what the cooker found; empty for none.
    [[nodiscard]] std::string FindJoint(asset::HumanoidBoneId Bone) const;
    void SaveJoint(const core::Json& Joint);

    EditorContext& Editor;
    std::string InspectedModel;
    u64 InspectedRevision = 0;
    // The answer of humanoid_inspect; empty while the model has no skeleton to show.
    core::Json Bones;
    asset::HumanoidBoneId PickedBone = asset::HumanoidBoneId::Invalid;
};

}  // namespace plana::editor
