#include "EditHistoryPanel.h"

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

constexpr std::string_view HistoryRowTemplate = "engine://ui/editor/history_rows/step.ui.json";
constexpr std::string_view ActivityStepTemplate = "engine://ui/editor/history_rows/activity_step.ui.json";
constexpr std::string_view ActivityChangeTemplate = "engine://ui/editor/history_rows/change.ui.json";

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

[[nodiscard]] const char* SourceIcon(const agent::UndoStep& Step) {
    return Step.GetSource().GetKind() == agent::EditSource::Kind::Agent ? "editor.icon.ai_chat" : "editor.icon.person";
}

}  // namespace

void EditHistoryPanel::Update(
    const agent::EditorCommandRegistry& Commands,
    EditorShellResource& State,
    bool HistoryShown,
    bool ActivityShown
) {
    const agent::UndoStack& Undo = Commands.GetUndoStack();
    const Shown Now{
        .Steps = Undo.GetSteps().size(),
        .Undone = Undo.GetUndone().size(),
        .NewestGroup = Undo.GetSteps().empty() ? 0u : Undo.GetSteps().back().GetGroup(),
    };
    if (HistoryShown && HistoryShownFor != Now) {
        HistoryShownFor = Now;
        WriteHistoryRows(Commands, State);
    }
    if (ActivityShown && ActivityShownFor != Now) {
        ActivityShownFor = Now;
        WriteActivityRows(Commands, State);
    }
}

void EditHistoryPanel::WriteHistoryRows(const agent::EditorCommandRegistry& Commands, EditorShellResource& State) {
    const agent::UndoStack& Undo = Commands.GetUndoStack();
    const runtime::Runtime& TargetRuntime = Commands.GetRuntime();
    HistoryRows.clear();
    State.HistoryRows.clear();
    // Oldest first, the newest done step marked; what Undo took back follows, next redo first.
    const std::vector<agent::UndoStep>& Steps = Undo.GetSteps();
    for (usize Index = 0; Index < Steps.size(); ++Index) {
        HistoryRows.push_back(HistoryRow{.Undone = false, .Index = Index});
        State.HistoryRows.push_back(
            EditorReportItem{
                .Template = std::string(HistoryRowTemplate),
                .Label = SummarizeStep(Steps[Index], TargetRuntime),
                .Value = SourceIcon(Steps[Index]),
                .Style = Index + 1u == Steps.size() ? "editor_heading" : "editor_body",
            }
        );
    }
    const std::vector<agent::UndoStep>& Undone = Undo.GetUndone();
    for (usize Index = Undone.size(); Index-- > 0u;) {
        HistoryRows.push_back(HistoryRow{.Undone = true, .Index = Index});
        State.HistoryRows.push_back(
            EditorReportItem{
                .Template = std::string(HistoryRowTemplate),
                .Label = SummarizeStep(Undone[Index], TargetRuntime),
                .Value = SourceIcon(Undone[Index]),
                .Style = "editor_muted",
            }
        );
    }
    State.HistoryNote = Steps.empty() && Undone.empty() ? "No edits yet" : "Click a step to undo or redo up to it";
}

void EditHistoryPanel::WriteActivityRows(const agent::EditorCommandRegistry& Commands, EditorShellResource& State) {
    const agent::UndoStack& Undo = Commands.GetUndoStack();
    const runtime::Runtime& TargetRuntime = Commands.GetRuntime();
    ActivityRows.clear();
    State.ActivityRows.clear();
    const std::vector<agent::UndoStep>& Steps = Undo.GetSteps();
    for (usize Index = Steps.size(); Index-- > 0u;) {
        const agent::UndoStep& Step = Steps[Index];
        if (Step.GetSource().GetKind() != agent::EditSource::Kind::Agent) {
            continue;
        }
        const bool Open = OpenDiffs.contains(Index);
        ActivityRows.emplace_back(Index);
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
            ActivityRows.emplace_back(std::nullopt);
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

bool EditHistoryPanel::RunAction(
    const ui::UiRequestedAction& Action,
    agent::EditorCommandRegistry& Commands,
    std::string& Status
) {
    const bool Pick = Action.Action == "editor.history_pick"_id;
    const bool Diff = Action.Action == "editor.activity_diff"_id;
    const bool Revert = Action.Action == "editor.activity_revert"_id;
    if (!Pick && !Diff && !Revert) {
        return false;
    }
    const agent::EditSource Person = agent::EditSource::Human();
    const agent::UndoStack& Undo = Commands.GetUndoStack();
    if (Pick && Action.Item.has_value() && *Action.Item < HistoryRows.size()) {
        // Undo until the picked step is the newest done one, or redo until it is done again.
        const HistoryRow Row = HistoryRows[*Action.Item];
        const usize Moves = Row.Undone ? Undo.GetUndone().size() - Row.Index : Undo.GetSteps().size() - 1u - Row.Index;
        for (usize Move = 0; Move < Moves; ++Move) {
            if (const core::Result<core::Json> Done =
                    Commands.Invoke(Row.Undone ? "edit_redo" : "edit_undo", core::Json::MakeObject(), Person);
                !Done) {
                Status = std::format("Undo History: {}", Done.error().Message);
                break;
            }
        }
    } else if (
        const std::optional<usize> Step =
            Action.Item.has_value() && *Action.Item < ActivityRows.size() ? ActivityRows[*Action.Item] : std::nullopt;
        Step.has_value()
    ) {
        if (Diff) {
            if (OpenDiffs.erase(*Step) == 0u) {
                OpenDiffs.insert(*Step);
            }
        } else {
            const core::Result<core::Json> Done = Commands.Invoke("edit_revert", core::Json{{"step", *Step}}, Person);
            Status = Done ? std::format("Reverted the AI's edit: {}", Done->StringOr("summary"))
                          : std::format("Revert: {}", Done.error().Message);
            OpenDiffs.clear();
        }
    }
    HistoryShownFor.reset();
    ActivityShownFor.reset();
    return true;
}

}  // namespace plana::editor
