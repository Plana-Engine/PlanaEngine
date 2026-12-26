#pragma once

#include <string>
#include <vector>

#include "FieldRows.h"
#include "HumanoidBoneRows.h"
#include "ShellPanel.h"
#include "plana/core/Reflection.h"
#include "plana/world/GameResource.h"
#include "plana/world/World.h"

namespace plana::editor {

struct DialogChoice;
struct EditorContext;

struct EditorDetailsResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    std::string Title;
    std::string Note;
    bool CanAdd = false;
    bool CanOpenPrefab = false;
    std::string Search;
    std::vector<EditorFieldItem> Rows;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The Details page: the selected entity's components, materials and humanoid bones, or the values of the particle
// effect that is open by itself (EditorSessionParticles.cpp). The session runs the rows' actions
// (EditorSessionFields.cpp).
class DetailsPanel {
public:
    explicit DetailsPanel(EditorContext& InEditor)
        : Editor(InEditor)
        , BoneRows(InEditor) {}

    [[nodiscard]] static ShellPanel DescribePanel();

    void Update();
    // Shows Shown, or what the search field leaves of it.
    void ShowRows(FieldRows Shown);
    [[nodiscard]] const FieldRows& GetRows() const noexcept {
        return Rows;
    }
    // The search field over the page, which the Env. Mixer page shares; empty shows everything.
    void SetSearch(const std::string& Text);
    [[nodiscard]] const std::string& GetSearch() const noexcept {
        return Search;
    }
    // Which sections of Details and Env. Mixer a person opened or closed.
    [[nodiscard]] FieldSections& GetSections() noexcept {
        return Sections;
    }
    // Row for each selected entity that has its component, the shown one first. Any other row stands for itself alone.
    [[nodiscard]] std::vector<FieldRowSource> ListEditedRows(const FieldRowSource& Row) const;
    // A person typed them into Row.
    void RememberAngles(const FieldRowSource& Row, const core::Json& Typed) {
        Angles.Remember(Row, Typed);
    }
    [[nodiscard]] HumanoidBoneRows& GetBoneRows() noexcept {
        return BoneRows;
    }
    // The components the active selected entity does not have, for the Add Component dialog.
    [[nodiscard]] std::vector<DialogChoice> ListAddableComponents();

private:
    // Scrolls to the section of a component that was just added.
    void RevealAddedSection();
    void AddToEditedEntities(const std::string& ComponentName);
    void AddMaterialRows(FieldRows& Shown);

    EditorContext& Editor;
    HumanoidBoneRows BoneRows;
    FieldRows Rows;
    std::string Search;
    std::string AddedSection;
    FieldSections Sections;
    TypedAngles Angles;
    // The active entity last shown; another one is shown from its top.
    world::EntityId ShownEntity{};
    // The selected entities when the rows were made, the active one first: a value typed before a click that selects
    // something else still goes to them.
    std::vector<core::Uuid> EditedEntities;
};

}  // namespace plana::editor
