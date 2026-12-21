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

// The Activity page of the bottom panel: the AI's steps on the agent::UndoStack the person and the agents share,
// newest first. Diff opens the fields one changed (before and now) and Revert takes back only that step (edit_revert),
// run as the person.
class ActivityPanel {
public:
    // Rewrites the rows when the history changed or a Diff opened or closed.
    void Update(const agent::EditorCommandRegistry& Commands, EditorShellResource& State, bool Shown);
    // editor.activity_diff and editor.activity_revert; false for any other action. Status: what happened, for the
    // status bar.
    [[nodiscard]] bool RunAction(
        const ui::UiRequestedAction& Action,
        agent::EditorCommandRegistry& Commands,
        std::string& Status
    );

private:
    struct Snapshot {
        usize Steps = 0;
        usize Undone = 0;
        u64 NewestGroup = 0;
        bool operator==(const Snapshot&) const = default;
    };

    void WriteRows(const agent::EditorCommandRegistry& Commands, EditorShellResource& State);

    // Per row: the step it heads, or nothing for a changed-field line under an open Diff.
    std::vector<std::optional<usize>> Rows;
    std::set<usize> OpenDiffs;
    std::optional<Snapshot> ShownFor;
};

}  // namespace plana::editor
