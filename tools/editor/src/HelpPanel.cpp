#include "HelpPanel.h"

#include <array>
#include <format>
#include <string>

#include "EditorContext.h"
#include "plana/platform/FileSystem.h"

namespace plana::editor {

const core::TypeDescriptor& EditorHelpResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorHelpResource>("What the engine help window shows")
            .Field("Shown", &EditorHelpResource::Shown)
            .Field("Topics", &EditorHelpResource::Topics)
            .Field("Lines", &EditorHelpResource::Lines)
            .Build();
    return Descriptor;
}

ShellPanel HelpPanel::DescribePanel() {
    static constexpr std::array Actions = {
        "editor.help_topic"_id,
        "editor.preferences_open"_id,
        "editor.window_close"_id,
    };
    return {
        .Screen = "engine://editor/ui/panels/help.ui.json",
        .Parent = "root",
        .RegisterResource = &RegisterPanelResource<EditorHelpResource>,
        .Actions = Actions,
    };
}

core::Result<void> HelpPanel::Open() {
    const core::Result<std::string> Text =
        Editor.RuntimePtr->GetVfs().ReadText(GetHelpFile(Editor.Shell.GetLanguage()));
    if (!Text) {
        return core::Fail(Text.error());
    }
    Topics = ParseHelpTopics(*Text);
    ShownTopic = ShownTopic < Topics.size() ? ShownTopic : 0u;
    return {};
}

void HelpPanel::Update() {
    auto& State = Editor.Shell.GetResource<EditorHelpResource>();
    State.Shown = Editor.OpenWindow == EditorWindow::Help && !Topics.empty();
    State.Topics.clear();
    State.Lines.clear();
    if (!State.Shown) {
        return;
    }
    for (usize Index = 0; Index < Topics.size(); ++Index) {
        State.Topics.push_back(
            EditorReportItem{
                .Label = Topics[Index].Title,
                .Style = Index == ShownTopic ? "editor_selected" : "row",
            }
        );
    }
    const std::string NoKey = std::format("({})", Editor.Translate("editor.shortcut.no_key"));
    for (const HelpLine& Line : Topics[ShownTopic].Lines) {
        const bool Bullet = Line.Shape == HelpLine::Kind::Bullet;
        State.Lines.push_back(
            EditorReportItem{
                .Label = (Bullet ? "•  " : "") + FillHelpKeys(Line.Text, Editor.Preferences.Keys, NoKey),
                .Style = Line.Shape == HelpLine::Kind::Heading ? "editor_heading" : "editor_body",
            }
        );
    }
}

void HelpPanel::RunAction(const ui::UiRequestedAction& Action) {
    if (Action.Action == "editor.help_topic"_id && Action.Item.has_value() && *Action.Item < Topics.size()) {
        ShownTopic = *Action.Item;
        Editor.Shell.ScrollIntoView("help_lines", 0.0f, 0.0f);
    }
}

}  // namespace plana::editor
