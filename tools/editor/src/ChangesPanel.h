#pragma once

#include <optional>
#include <string>
#include <vector>

#include "plana/core/Types.h"
#include "plana/core/Uuid.h"
#include "plana/ui/UiWorld.h"

namespace plana::agent {
class EditorCommandRegistry;
}

namespace plana::editor {

struct EditorShellResource;

// The Changes page of the bottom panel: what is not saved in the scene yet, one row per entity (scene_changes), each
// saved (scene_save with uuids) or discarded (scene_discard) on its own, run as the person.
class ChangesPanel {
public:
    // Rewrites the tab's count, and the rows while the page is shown, when the unsaved changes changed.
    void Update(agent::EditorCommandRegistry& Commands, EditorShellResource& State, bool Shown);
    // editor.changes_save, editor.changes_discard and editor.changes_discard_all; false for any other action. Status:
    // what happened, for the status bar.
    [[nodiscard]] bool RunAction(
        const ui::UiRequestedAction& Action,
        agent::EditorCommandRegistry& Commands,
        std::string& Status
    );
    // The entity of a row; nothing for a row that is gone.
    [[nodiscard]] std::optional<core::Uuid> FindEntity(const ui::UiRequestedAction& Action) const;

private:
    struct Snapshot {
        u64 SceneGeneration = 0;
        u64 RecordCount = 0;
        u64 FileRevision = 0;
        usize Entities = 0;
        usize UndoSteps = 0;
        bool operator==(const Snapshot&) const = default;
    };

    struct Row {
        core::Uuid Entity{};
        std::string Name;
    };

    std::vector<Row> Rows;
    std::optional<Snapshot> ShownFor;
};

}  // namespace plana::editor
