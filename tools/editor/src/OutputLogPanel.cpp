#include "OutputLogPanel.h"

#include <algorithm>
#include <array>
#include <format>
#include <utility>

#include "EditorContext.h"
#include "FieldRows.h"
#include "plana/core/Log.h"
#include "plana/core/LogHistory.h"
#include "plana/core/Reflection.h"
#include "plana/platform/FileUtility.h"

namespace plana::editor {

const core::TypeDescriptor& EditorOutputLogResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorOutputLogResource>("What the Output Log page shows")
            .Field("Rows", &EditorOutputLogResource::Rows)
            .Field("TabLabel", &EditorOutputLogResource::TabLabel)
            .Field("TabStyle", &EditorOutputLogResource::TabStyle)
            .Field("Note", &EditorOutputLogResource::Note)
            .Field("Detail", &EditorOutputLogResource::Detail)
            .Field("DetailShown", &EditorOutputLogResource::DetailShown)
            .Build();
    return Descriptor;
}

ShellPanel OutputLogPanel::DescribePanel() {
    return {
        .Screen = "engine://editor/ui/panels/output_log.ui.json",
        .Parent = "tools",
        .RegisterResource = &RegisterPanelResource<EditorOutputLogResource>,
    };
}

void OutputLogPanel::Update() {
    const core::LogHistory& History = Editor.RuntimePtr->GetLogHistory();
    const u64 Last = History.GetLastSequence();
    auto& State = Editor.Shell.GetResource<EditorOutputLogResource>();
    if (Editor.Shell.GetResource().BottomPanelShown && Editor.Shell.GetSelectedTab("tools") == "output_log"_id) {
        SeenSequence = Last;
    }
    const u64 NewErrors = History.CountOfLevelAfter(SeenSequence, core::LogLevel::Error) +
        History.CountOfLevelAfter(SeenSequence, core::LogLevel::Fatal);
    State.TabLabel = Editor.Translate("editor.panel.output_log");
    if (NewErrors > 0u) {
        State.TabLabel += std::format(" ({})", NewErrors);
    }
    State.TabStyle = NewErrors > 0u ? "editor_error" : "editor_body";
    if (ShownSequence == Last) {
        return;
    }
    ShownSequence = Last;
    // A search looks through everything kept, not only the newest lines.
    // While a person reads further up, the first line stays, so that new lines do not push the others away.
    const bool ReadsAbove = FirstShown.has_value() && !Editor.Shell.IsScrolledToEnd("output_log_rows");
    const u64 After = ReadsAbove ? std::max(ClearedAfter, *FirstShown - 1u) : ClearedAfter;
    const usize ShownLines = Search.empty() && !ReadsAbove ? 500u : core::LogHistory::DefaultCapacity;
    const core::LogHistoryReadResult Read = History.Read(After, core::LogLevel::Info, ShownLines);
    FirstShown = Read.Entries.empty() ? std::nullopt : std::optional(Read.Entries.front().Sequence);
    State.Rows.clear();
    ShownMessages.clear();
    State.Rows.reserve(Read.Entries.size());
    for (const core::LogHistoryEntry& Entry : Read.Entries) {
        std::string Line = std::format(
            "{} [{}] {}",
            platform::ShowLocalTimeOfDay(Entry.TimestampNs),
            core::Logger::CategoryToString(Entry.Category),
            Entry.Message
        );
        if (!MatchesSearch(std::format("{} {}", core::EnumName(Entry.Level), Line), Search)) {
            continue;
        }
        ShownMessages.push_back(Line);
        std::ranges::replace(Line, '\n', ' ');
        const char* Style = Entry.Level >= core::LogLevel::Error ? "editor_error"
            : Entry.Level == core::LogLevel::Warn                ? "editor_question"
                                                                 : "editor_body";
        State.Rows.push_back(EditorReportItem{.Label = std::move(Line), .Style = Style});
    }
    const u64 Older = Read.OverLimitCount + Read.EvictedCount;
    State.Note =
        Older > 0u ? Editor.Translate("editor.output_log.newest", {{"count", State.Rows.size()}}) : std::string();
}

void OutputLogPanel::ShowDetail(std::string Text) {
    auto& State = Editor.Shell.GetResource<EditorOutputLogResource>();
    // A second click on the same line closes it.
    State.DetailShown = !Text.empty() && !(State.DetailShown && State.Detail == Text);
    State.Detail = std::move(Text);
}

void OutputLogPanel::RunAction(const ui::UiRequestedAction& Action) {
    if (Action.Action == "editor.output_log_clear"_id) {
        ClearedAfter = Editor.RuntimePtr->GetLogHistory().GetLastSequence();
        FirstShown.reset();
        ShownSequence.reset();
        ShowDetail({});
        return;
    }
    if (Action.Action == "editor.output_log_search"_id) {
        Search = Action.Text;
        FirstShown.reset();
        ShownSequence.reset();
        return;
    }
    if (Action.Action == "editor.output_log_pick"_id) {
        const usize Row = Action.Item.value_or(ShownMessages.size());
        ShowDetail(Row < ShownMessages.size() ? ShownMessages[Row] : std::string());
        return;
    }
    if (Action.Action == "editor.output_log_problems"_id) {
        std::string Text;
        for (const auto& [Path, Problem] : Editor.RuntimePtr->GetFileProblems()) {
            Text += std::format("{}{}\n{}", Text.empty() ? "" : "\n\n", Path, Problem);
        }
        Editor.Shell.SelectPage("page_output_log");
        ShowDetail(std::move(Text));
    }
}

}  // namespace plana::editor
