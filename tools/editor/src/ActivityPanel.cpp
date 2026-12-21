#include "ActivityPanel.h"

#include <format>
#include <optional>
#include <string>
#include <vector>

#include "EditorShell.h"
#include "plana/agent/EditSource.h"
#include "plana/agent/EditorCommandRegistry.h"
#include "plana/agent/UndoStack.h"
#include "plana/core/Json.h"

namespace plana::editor {

namespace {

constexpr std::string_view ActivityStepTemplate = "engine://ui/editor/activity_rows/activity_step.ui.json";
constexpr std::string_view ActivityChangeTemplate = "engine://ui/editor/activity_rows/change.ui.json";

// "Post: Transform.position (+2 more)": the step's first change and how many follow.
[[nodiscard]] std::string SummarizeStep(const agent::UndoStep& Step, const runtime::Runtime& TargetRuntime) {
    const std::vector<agent::UndoChange> Changes = Step.ListChanges(TargetRuntime);
    if (Changes.empty()) {
        return "No change left";
    }
    std::string Text = std::format("{}: {}", Changes.front().Target, Changes.front().What);
    if (Changes.size() > 1u) {
        Text += std::format(" (+{} more)", Changes.size() - 1u);
    }
    return Text;
}

}  // namespace

void ActivityPanel::Update(const agent::EditorCommandRegistry& Commands, EditorShellResource& State, bool Shown) {
    const agent::UndoStack& Undo = Commands.GetUndoStack();
    const Snapshot Now{
        .Steps = Undo.GetSteps().size(),
        .Undone = Undo.GetUndone().size(),
        .NewestGroup = Undo.GetSteps().empty() ? 0u : Undo.GetSteps().back().GetGroup(),
    };
    if (Shown && ShownFor != Now) {
        ShownFor = Now;
        WriteRows(Commands, State);
    }
}

void ActivityPanel::WriteRows(const agent::EditorCommandRegistry& Commands, EditorShellResource& State) {
    const agent::UndoStack& Undo = Commands.GetUndoStack();
    const runtime::Runtime& TargetRuntime = Commands.GetRuntime();
    Rows.clear();
    State.ActivityRows.clear();
    const std::vector<agent::UndoStep>& Steps = Undo.GetSteps();
    for (usize Index = Steps.size(); Index-- > 0u;) {
        const agent::UndoStep& Step = Steps[Index];
        if (Step.GetSource().GetKind() != agent::EditSource::Kind::Agent) {
            continue;
        }
        const bool Open = OpenDiffs.contains(Index);
        Rows.emplace_back(Index);
        State.ActivityRows.push_back(
            EditorReportItem{
                .Template = std::string(ActivityStepTemplate),
                .Label = SummarizeStep(Step, TargetRuntime),
                .Value = Open ? "editor.activity.hide_diff" : "editor.activity.diff",
            }
        );
        if (!Open) {
            continue;
        }
        for (const agent::UndoChange& Change : Step.ListChanges(TargetRuntime)) {
            Rows.emplace_back(std::nullopt);
            State.ActivityRows.push_back(
                EditorReportItem{
                    .Template = std::string(ActivityChangeTemplate),
                    .Label = std::format("{}  {}", Change.Target, Change.What),
                    .Value = Change.Before,
                    .Third = Change.Now,
                }
            );
        }
    }
    State.ActivityNote = State.ActivityRows.empty() ? "The AI has made no edit yet" : "The AI's edits, newest first";
}

bool ActivityPanel::RunAction(
    const ui::UiRequestedAction& Action,
    agent::EditorCommandRegistry& Commands,
    std::string& Status
) {
    const bool Diff = Action.Action == "editor.activity_diff"_id;
    const bool Revert = Action.Action == "editor.activity_revert"_id;
    if (!Diff && !Revert) {
        return false;
    }
    const std::optional<usize> Step =
        Action.Item.has_value() && *Action.Item < Rows.size() ? Rows[*Action.Item] : std::nullopt;
    if (Step.has_value() && Diff) {
        if (OpenDiffs.erase(*Step) == 0u) {
            OpenDiffs.insert(*Step);
        }
    } else if (Step.has_value()) {
        const core::Result<core::Json> Done =
            Commands.Invoke("edit_revert", core::Json{{"step", *Step}}, agent::EditSource::Human());
        Status = Done ? std::format("Reverted the AI's edit: {}", Done->StringOr("summary"))
                      : std::format("Revert: {}", Done.error().Message);
        OpenDiffs.clear();
    }
    ShownFor.reset();
    return true;
}

}  // namespace plana::editor
