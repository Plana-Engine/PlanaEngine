#pragma once

#include <optional>
#include <set>
#include <string>
#include <vector>

#include "plana/core/Types.h"
#include "plana/ui/UiWorld.h"

namespace plana::agent {
class EditorCommandRegistry;
}

namespace plana::editor {

struct EditorShellResource;

// The Undo History and Activity pages of the bottom panel, both over the one agent::UndoStack the person and the
// agents share. Undo History lists every step, oldest first, and the undone ones after them; a click undoes or redoes
// up to that step. Activity lists the AI's steps, newest first; Diff opens the fields one changed (before and now) and
// Revert takes back only that step (edit_revert). Every change runs a registry command as the person.
class EditHistoryPanel {
public:
    // Rewrites the rows of the shown pages when the history changed or a Diff opened or closed.
    void Update(
        const agent::EditorCommandRegistry& Commands,
        EditorShellResource& State,
        bool HistoryShown,
        bool ActivityShown
    );
    // editor.history_pick, editor.activity_diff and editor.activity_revert; false for any other action. Status: what
    // happened, for the status bar.
    [[nodiscard]] bool RunAction(
        const ui::UiRequestedAction& Action,
        agent::EditorCommandRegistry& Commands,
        std::string& Status
    );

private:
    struct HistoryRow {
        bool Undone = false;
        usize Index = 0;  // in GetSteps(), or in GetUndone() when Undone
    };
    struct Shown {
        usize Steps = 0;
        usize Undone = 0;
        u64 NewestGroup = 0;
        bool operator==(const Shown&) const = default;
    };

    void WriteHistoryRows(const agent::EditorCommandRegistry& Commands, EditorShellResource& State);
    void WriteActivityRows(const agent::EditorCommandRegistry& Commands, EditorShellResource& State);

    std::vector<HistoryRow> HistoryRows;
    // Per Activity row: the step it heads, or nothing for a changed-field line under an open Diff.
    std::vector<std::optional<usize>> ActivityRows;
    std::set<usize> OpenDiffs;
    std::optional<Shown> HistoryShownFor;
    std::optional<Shown> ActivityShownFor;
};

}  // namespace plana::editor
