#pragma once

#include <array>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "ShellPanel.h"
#include "Shortcuts.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/platform/InputFrame.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/Components.h"
#include "plana/world/EntityRef.h"
#include "plana/world/GameResource.h"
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
    std::string ButtonStyle = "editor_item";
    // What a drag of the row carries: the entity's uuid.
    std::string Dragged;
    // False for a row that a search lists only because a match is under it.
    bool Matches = true;
    std::string Indent = "0px";
    bool HasChildren = false;
    std::string Arrow = "editor.icon.closed";
    std::string ArrowStyle = "editor_icon_muted";
    std::string KindIcon = "editor.icon.entity";
    std::string VisibilityIcon = "editor.icon.eye";
    std::string VisibilityStyle = "editor_icon_muted";
    // The eye changes something: a sky or a sound has nothing to hide.
    bool HasEye = true;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct EditorOutlinerResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    std::vector<EditorEntityItem> Entities;
    std::string Search;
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
    // The search field and the rows' arrows. Enter in the search picks the first match.
    void RunAction(const ui::UiRequestedAction& Action);
    [[nodiscard]] const EditorEntityItem* FindRow(const ui::UiRequestedAction& Action) const;
    // The keys held say whether the row is selected alone or added to the selection.
    void SelectRow(usize Row, const platform::InputFrame& Keys);
    // Every listed row that the search found.
    void SelectAll();
    // The arrow keys, Home and End go from row to row as in a file list; Left and Right also close and open one.
    void WalkRows(const platform::InputFrame& Input, f64 DeltaSec);
    // The eye of an entity's row, or of every selected one when the row is among them.
    void ToggleVisibility(world::EntityId Entity);
    // Starts over for a scene that was just opened: no search, only the root of a prefab open.
    void ShowNewScene();

private:
    // On a newly selected entity: opens the entities above it and scrolls to its row.
    void OpenAncestorsOfNewSelection();
    void ScrollToNewSelection();
    void ToggleChildren(usize Row);
    [[nodiscard]] bool IsRowOpen(usize Row) const;
    void SetVisibility(world::EntityId Entity, bool Shown);
    // The row of the entity, or of the nearest one above it that is listed.
    [[nodiscard]] std::optional<usize> FindListedRow(world::EntityId Entity) const;

    EditorContext& Editor;
    // What the search field holds; empty shows everything.
    std::string Search;
    // The entities whose children are listed, by uuid so they stay open when Stop or a load replaces the entities. A
    // search lists them all.
    std::set<core::Uuid> OpenEntities;
    // The pick last scrolled to (EntitySelection::GetPickCount).
    u64 RevealedPick = 0;
    // What the eye hid, with the value it had, by uuid.
    std::map<core::Uuid, world::Visibility> ValueBeforeHiding;
    bool RootOpened = false;
    ChordRepeat UpKey;
    ChordRepeat DownKey;
};

}  // namespace plana::editor
