#pragma once

#include <array>
#include <optional>
#include <string>
#include <vector>

#include "PanelRows.h"
#include "ShellPanel.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/GameResource.h"

namespace plana::editor {

struct EditorContext;

struct EditorOutputLogResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    // Output Log: the newest log lines (Label the line, Style its level) and the note beside Clear.
    std::vector<EditorReportItem> Rows;
    std::string Note;
    // The page's tab, with how many errors came since it was last open.
    std::string TabLabel;
    std::string TabStyle = "editor_body";
    // The whole text of the picked line, or of what is wrong with the files.
    std::string Detail;
    bool DetailShown = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The Output Log page of the bottom panel: the newest log lines.
class OutputLogPanel {
public:
    explicit OutputLogPanel(EditorContext& InEditor)
        : Editor(InEditor) {}

    [[nodiscard]] static ShellPanel DescribePanel();
    static constexpr std::array Actions = {
        "editor.output_log_clear"_id,
        "editor.output_log_pick"_id,
        "editor.output_log_problems"_id,
        "editor.output_log_search"_id,
    };

    // Rewrites the page's rows when there are new lines.
    void Update();
    void RunAction(const ui::UiRequestedAction& Action);

private:
    void ShowDetail(std::string Text);

    EditorContext& Editor;
    // Lines after this log sequence are shown, and the last sequence shown.
    u64 ClearedAfter = 0;
    std::optional<u64> ShownSequence;
    std::optional<u64> FirstShown;
    u64 SeenSequence = 0;
    std::string Search;
    std::vector<std::string> ShownMessages;
};

}  // namespace plana::editor
