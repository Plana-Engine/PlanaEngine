#pragma once

#include <array>
#include <string_view>
#include <vector>

#include "HelpTopics.h"
#include "PanelRows.h"
#include "ShellPanel.h"
#include "plana/core/Reflection.h"
#include "plana/core/Result.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/GameResource.h"

namespace plana::editor {

struct EditorContext;

struct EditorHelpResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    // The engine help: its topics (Label the title, Style the row's panel) and the open topic's lines (Label, Style).
    bool Shown = false;
    std::vector<EditorReportItem> Topics;
    std::vector<EditorReportItem> Lines;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The engine help window, read from GetHelpFile.
class HelpPanel {
public:
    explicit HelpPanel(EditorContext& InEditor)
        : Editor(InEditor) {}

    [[nodiscard]] static ShellPanel DescribePanel();
    static constexpr std::array Actions = {
        "editor.help_topic"_id,
    };

    // Reads the topics in the shown language.
    [[nodiscard]] core::Result<void> Open();
    void Update();
    void RunAction(const ui::UiRequestedAction& Action);

private:
    EditorContext& Editor;
    std::vector<HelpTopic> Topics;
    usize ShownTopic = 0;
};

}  // namespace plana::editor
