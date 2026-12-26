#include "OutputLogPanel.h"

#include <algorithm>
#include <array>
#include <format>
#include <utility>

#include "EditorContext.h"
#include "plana/core/Log.h"
#include "plana/core/LogHistory.h"

namespace plana::editor {

const core::TypeDescriptor& EditorOutputLogResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorOutputLogResource>("What the Output Log page shows")
            .Field("Rows", &EditorOutputLogResource::Rows)
            .Field("Note", &EditorOutputLogResource::Note)
            .Field("Detail", &EditorOutputLogResource::Detail)
            .Field("DetailShown", &EditorOutputLogResource::DetailShown)
            .Build();
    return Descriptor;
}

ShellPanel OutputLogPanel::DescribePanel() {
    static constexpr std::array Actions = {
        "editor.output_log_clear"_id,
        "editor.output_log_pick"_id,
        "editor.output_log_problems"_id,
    };
    return {
        .Screen = "engine://editor/ui/panels/output_log.ui.json",
        .Parent = "tools",
        .RegisterResource = &RegisterPanelResource<EditorOutputLogResource>,
        .Actions = Actions,
    };
}

void OutputLogPanel::Update() {
    const core::LogHistory& History = Editor.RuntimePtr->GetLogHistory();
    const u64 Last = History.GetLastSequence();
    if (ShownSequence == Last) {
        return;
    }
    ShownSequence = Last;
    constexpr usize ShownLines = 500;
    const core::LogHistoryReadResult Read = History.Read(ClearedAfter, core::LogLevel::Info, ShownLines);
    auto& State = Editor.Shell.GetResource<EditorOutputLogResource>();
    State.Rows.clear();
    ShownMessages.clear();
    State.Rows.reserve(Read.Entries.size());
    for (const core::LogHistoryEntry& Entry : Read.Entries) {
        std::string Line = std::format("[{}] {}", core::Logger::CategoryToString(Entry.Category), Entry.Message);
        ShownMessages.push_back(Line);
        std::ranges::replace(Line, '\n', ' ');
        const char* Style = Entry.Level >= core::LogLevel::Error ? "editor_error"
            : Entry.Level == core::LogLevel::Warn                ? "editor_question"
                                                                 : "editor_body";
        State.Rows.push_back(EditorReportItem{.Label = std::move(Line), .Style = Style});
    }
    const u64 Older = Read.OmittedCount + Read.DroppedCount;
    State.Note =
        Older > 0u ? Editor.Translate("editor.output_log.newest", {{"count", State.Rows.size()}}) : std::string();
}

void OutputLogPanel::ShowDetail(std::string Text) {
    auto& State = Editor.Shell.GetResource<EditorOutputLogResource>();
    // A second click on the same line closes it.
    State.DetailShown = !Text.empty() && !(State.DetailShown && State.Detail == Text);
    State.Detail = std::move(Text);
}

bool OutputLogPanel::RunAction(const ui::UiRequestedAction& Action) {
    if (Action.Action == "editor.output_log_clear"_id) {
        ClearedAfter = Editor.RuntimePtr->GetLogHistory().GetLastSequence();
        ShownSequence.reset();
        ShowDetail({});
        return true;
    }
    if (Action.Action == "editor.output_log_pick"_id) {
        const usize Row = Action.Item.value_or(ShownMessages.size());
        ShowDetail(Row < ShownMessages.size() ? ShownMessages[Row] : std::string());
        return true;
    }
    if (Action.Action == "editor.output_log_problems"_id) {
        std::string Text;
        for (const auto& [Path, Problem] : Editor.RuntimePtr->GetFileProblems()) {
            Text += std::format("{}{}\n{}", Text.empty() ? "" : "\n\n", Path, Problem);
        }
        Editor.Shell.SelectPage("page_output_log");
        ShowDetail(std::move(Text));
        return true;
    }
    return false;
}

}  // namespace plana::editor
