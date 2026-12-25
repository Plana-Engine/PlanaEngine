#pragma once

#include <optional>
#include <string>
#include <vector>

#include "PanelRows.h"
#include "ShellPanel.h"
#include "plana/core/Reflection.h"
#include "plana/core/Types.h"

namespace plana::editor {

struct EditorContext;

struct EditorOutputLogResource {
    static constexpr std::string_view ResourceName = "EditorOutputLog";

    // Output Log: the newest log lines (Label the line, Style its level) and the note beside Clear.
    std::vector<EditorReportItem> Rows;
    std::string Note;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The Output Log page of the bottom panel: the newest log lines.
class OutputLogPanel {
public:
    explicit OutputLogPanel(EditorContext& InEditor)
        : Editor(InEditor) {}

    [[nodiscard]] static ShellPanel DescribePanel();

    // Rewrites the page's rows when there are new lines.
    void Update();
    // Shows only the lines that come after now.
    void Clear();

private:
    EditorContext& Editor;
    // Lines after this log sequence are shown, and the last sequence shown.
    u64 ClearedAfter = 0;
    std::optional<u64> ShownSequence;
};

}  // namespace plana::editor
