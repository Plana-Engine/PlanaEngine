#pragma once

#include <array>
#include <set>
#include <string>
#include <string_view>
#include <vector>

#include "ShellPanel.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/platform/InputFrame.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/EntityRef.h"
#include "plana/world/World.h"

namespace plana::editor {

struct EditorContext;
struct OpenParticleEffect;

// One row of the Outliner: the entity's name, set in by Indent ("14px") under its parent, the arrow that shows or hides
// the entities under it, and string keys of the icon for its kind and of its eye (shown or hidden).
struct EditorEntityItem {
    // The click target and the label travel together when rows move.
    world::EntityRef Target;
    std::string Name;
    std::string Text;
    std::string TextStyle = "editor_body";
    std::string Style = "row";
    // What a drag of the row carries: the entity's uuid.
    std::string Dragged;
    // False for a row that a search lists only because a match is under it.
    bool Matches = true;
    std::string Indent = "0px";
    bool HasChildren = false;
    std::string Arrow = "editor.icon.closed";
    std::string KindIcon = "editor.icon.entity";
    std::string VisibilityIcon = "editor.icon.eye";

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct EditorOutlinerResource {
    static constexpr std::string_view ResourceName = "EditorOutliner";

    std::vector<EditorEntityItem> Entities;
    // The line over the Outliner's rows: the scene and how many entities it lists.
    std::string Count;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The Outliner page: the scene's entities as a tree, or the emitters of the particle effect that is open by itself.
class OutlinerPanel {
public:
    explicit OutlinerPanel(EditorContext& InEditor)
        : Editor(InEditor) {}

    [[nodiscard]] static ShellPanel DescribePanel();
    static constexpr std::array Actions = {
        "editor.toggle_children"_id,
        "editor.outliner_search"_id,
    };

    void Update();
    void Update(const OpenParticleEffect& Effect);
    // The search field and the rows' arrows.
    void RunAction(const ui::UiRequestedAction& Action);
    [[nodiscard]] const EditorEntityItem* FindRow(const ui::UiRequestedAction& Action) const;
    // The keys held say whether the row is selected alone or added to the selection.
    void SelectRow(usize Row, const platform::InputFrame& Keys);
    // The eye of an entity's row: hides the entity or shows it again, through entity_patch.
    void ToggleVisibility(const EditorEntityItem& Row);
    // A scene just opened starts with its first entity selected, unless the person or a command chose first.
    void SelectFirstEntity(bool Wanted) noexcept {
        InitialSelectionDone = !Wanted;
    }

private:
    // On a newly selected entity: opens the entities above it and scrolls to its row.
    void OpenAncestorsOfNewSelection();
    void ScrollToNewSelection();
    void ToggleChildren(const ui::UiRequestedAction& Action);

    EditorContext& Editor;
    // What the search field holds; empty shows everything.
    std::string Search;
    // The entities whose children are listed, by uuid so they stay open when Stop or a load replaces the entities. A
    // search lists them all.
    std::set<core::Uuid> OpenEntities;
    // The active entity last scrolled to.
    world::EntityId RevealedEntity{};
    bool InitialSelectionDone = false;
};

}  // namespace plana::editor
