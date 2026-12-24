#include <format>
#include <optional>
#include <string>
#include <string_view>

#include "EditorSessionState.h"
#include "plana/core/AsciiText.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Log.h"
#include "plana/platform/FileSystem.h"

namespace plana::editor {

namespace {

constexpr std::string_view HeadingRow = "engine://editor/ui/key_rows/heading.ui.json";

[[nodiscard]] bool ContainsText(std::string_view Text, std::string_view Search) {
    return core::ToLowerAscii(Text).find(core::ToLowerAscii(Search)) != std::string::npos;
}

}  // namespace

void EditorSession::ImplState::ShowWindow(EditorWindow Window) {
    OpenWindow = Window;
    CapturingKey.reset();
    AddingKeyTo.reset();
    ShownTuningRevisions.clear();
    PreferencesNote.clear();
    if (Window == EditorWindow::None) {
        return;
    }
    SetImmersive(false);
    ViewportFocused = false;
    if (Window == EditorWindow::Help && HelpTopics.empty()) {
        const core::Result<std::string> Text = RuntimePtr->GetVfs().ReadText(HelpFile);
        if (!Text) {
            StatusBanner = std::format("Engine help: {}", Text.error().Message);
            OpenWindow = EditorWindow::None;
            return;
        }
        HelpTopics = ParseHelpTopics(*Text);
    }
}

void EditorSession::ImplState::ReadPreferences() {
    if (PreferencesFile.empty()) {
        return;
    }
    const core::Result<EditorPreferences> Read = ReadEditorPreferences(PreferencesFile);
    if (!Read) {
        PLANA_LOG_WARN("Editor preferences are not read: {}", Read.error().Message);
        return;
    }
    Preferences = *Read;
}

void EditorSession::ImplState::SavePreferences() {
    if (PreferencesFile.empty()) {
        return;
    }
    if (const core::Result<void> Saved = WriteEditorPreferences(PreferencesFile, Preferences); !Saved) {
        PreferencesNote = std::format("Not saved: {}", Saved.error().Message);
        PLANA_LOG_ERROR("Editor preferences: {}", Saved.error().Message);
    }
}

void EditorSession::ImplState::ChangeKey(usize Row, KeyChord Chord) {
    const KeyChange Change = Preferences.Keys.SetChord(Row, Chord);
    if (!Change.Refused.empty()) {
        PreferencesNote = Change.Refused;
        return;
    }
    PreferencesNote = Change.LostKey.has_value() ? std::format(
                                                       "{} was the key of \"{}\", which has no key now",
                                                       KeyChordLabel(Chord),
                                                       EditorShortcuts[*Change.LostKey].Action
                                                   )
                                                 : std::string();
    SavePreferences();
}

bool EditorSession::ImplState::TakeCapturedKey(const platform::InputFrame& Keys) {
    if (!CapturingKey.has_value()) {
        return false;
    }
    if (ViewportFocused || IsTyping() || Dialog != EditorDialog::None) {
        CapturingKey.reset();
        return false;
    }
    const std::optional<KeyChord> Pressed = FindPressedChord(Keys);
    if (!Pressed.has_value()) {
        return true;
    }
    const usize Row = *CapturingKey;
    CapturingKey.reset();
    // Escape alone cancels; it can be nobody's key.
    if (*Pressed != KeyChord{.Key = platform::KeyCode::Escape}) {
        ChangeKey(Row, *Pressed);
    }
    return true;
}

void EditorSession::ImplState::UpdatePreferencesWindow() {
    EditorShellResource& State = Shell.GetResource();
    State.PreferencesShown = OpenWindow == EditorWindow::Preferences;
    State.PreferencesNote = PreferencesNote;
    State.KeyRows.clear();
    ShownKeyRows.clear();
    if (!State.PreferencesShown) {
        return;
    }
    for (const ShortcutGroup Group : core::EnumValues<ShortcutGroup>) {
        bool HeadingShown = false;
        for (usize Row = 0; Row < EditorShortcuts.size(); ++Row) {
            const EditorShortcut& Shortcut = EditorShortcuts[Row];
            const std::string Keys = KeyChordLabel(Preferences.Keys.GetChord(Row));
            if (Shortcut.Group != Group ||
                !(ContainsText(Shortcut.Action, PreferencesSearch) || ContainsText(Keys, PreferencesSearch))) {
                continue;
            }
            if (!HeadingShown) {
                State.KeyRows.push_back(
                    EditorKeyItem{.Template = std::string(HeadingRow), .Action = std::string(core::EnumName(Group))}
                );
                ShownKeyRows.emplace_back();
                HeadingShown = true;
            }
            const bool Capturing = CapturingKey == Row;
            State.KeyRows.push_back(
                EditorKeyItem{
                    .Action = Shortcut.Action,
                    .Keys = Capturing  ? "Press a key..."
                        : Keys.empty() ? "-"
                                       : Keys,
                    .KeysStyle = Capturing                ? "editor_question"
                        : Preferences.Keys.IsChanged(Row) ? "editor_heading"
                                                          : "editor_body",
                    .Changed = Preferences.Keys.IsChanged(Row),
                    .CanClear = !Shortcut.Required && !Keys.empty(),
                }
            );
            ShownKeyRows.emplace_back(Row);
        }
    }
}

void EditorSession::ImplState::RunPreferencesAction(const ui::UiRequestedAction& Action) {
    if (Action.Action == "editor.preferences_open"_id) {
        ShowWindow(EditorWindow::Preferences);
    } else if (Action.Action == "editor.window_close"_id) {
        ShowWindow(EditorWindow::None);
    } else if (Action.Action == "editor.preferences_search"_id) {
        PreferencesSearch = Action.Text;
    } else if (Action.Action == "editor.key_reset_all"_id) {
        CapturingKey.reset();
        Preferences.Keys.ResetAll();
        PreferencesNote = "Every key is back to the one it starts with";
        SavePreferences();
    }
    const std::optional<usize> Target =
        Action.Item.has_value() && *Action.Item < ShownKeyRows.size() ? ShownKeyRows[*Action.Item] : std::nullopt;
    if (!Target.has_value()) {
        return;
    }
    const usize Row = *Target;
    if (Action.Action == "editor.key_change"_id) {
        // A second click on the waiting button gives up.
        CapturingKey = CapturingKey == Row ? std::nullopt : std::optional(Row);
        PreferencesNote =
            CapturingKey.has_value() ? "Press the new key, with Ctrl, Shift or Alt held. Esc cancels." : "";
    } else if (Action.Action == "editor.key_clear"_id) {
        CapturingKey.reset();
        ChangeKey(Row, KeyChord{});
    } else if (Action.Action == "editor.key_reset"_id) {
        CapturingKey.reset();
        ChangeKey(Row, EditorShortcuts[Row].Chord);
    }
}

void EditorSession::ImplState::UpdateHelpWindow() {
    EditorShellResource& State = Shell.GetResource();
    State.HelpShown = OpenWindow == EditorWindow::Help && !HelpTopics.empty();
    State.HelpTopics.clear();
    State.HelpLines.clear();
    if (!State.HelpShown) {
        return;
    }
    for (usize Index = 0; Index < HelpTopics.size(); ++Index) {
        State.HelpTopics.push_back(
            EditorReportItem{
                .Label = HelpTopics[Index].Title,
                .Style = Index == HelpShownTopic ? "editor_selected" : "row",
            }
        );
    }
    for (const HelpLine& Line : HelpTopics[HelpShownTopic].Lines) {
        const bool Bullet = Line.Shape == HelpLine::Kind::Bullet;
        State.HelpLines.push_back(
            EditorReportItem{
                .Label = (Bullet ? "•  " : "") + FillHelpKeys(Line.Text, Preferences.Keys),
                .Style = Line.Shape == HelpLine::Kind::Heading ? "editor_heading" : "editor_body",
            }
        );
    }
}

void EditorSession::ImplState::RunHelpAction(const ui::UiRequestedAction& Action) {
    if (Action.Action == "editor.help_topic"_id && Action.Item.has_value() && *Action.Item < HelpTopics.size()) {
        HelpShownTopic = *Action.Item;
        Shell.ScrollIntoView("help_lines", 0.0f, 0.0f);
    }
}

}  // namespace plana::editor
