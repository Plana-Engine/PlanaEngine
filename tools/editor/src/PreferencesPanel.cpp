#include "PreferencesPanel.h"

#include <array>
#include <format>
#include <utility>

#include "EditorContext.h"
#include "EditorPreferences.h"
#include "plana/core/AsciiText.h"
#include "plana/core/EnumNames.h"
#include "plana/core/Log.h"

namespace plana::editor {

const core::TypeDescriptor& EditorKeyItem::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorKeyItem>("One line of the key list in Editor Preferences")
            .Field("Template", &EditorKeyItem::Template)
            .Field("Action", &EditorKeyItem::Action)
            .Field("Keys", &EditorKeyItem::Keys)
            .Field("KeysStyle", &EditorKeyItem::KeysStyle)
            .Field("Changed", &EditorKeyItem::Changed)
            .Field("CanClear", &EditorKeyItem::CanClear)
            .Build();
    return Descriptor;
}

const core::TypeDescriptor& EditorPreferencesResource::DescribeType() {
    static const core::TypeDescriptor Descriptor =
        core::TypeBuilder<EditorPreferencesResource>("What the Editor Preferences window shows")
            .Field("Shown", &EditorPreferencesResource::Shown)
            .Field("KeyRows", &EditorPreferencesResource::KeyRows)
            .Field("Note", &EditorPreferencesResource::Note)
            .Build();
    return Descriptor;
}

namespace {

constexpr std::string_view HeadingRow = "engine://editor/ui/key_rows/heading.ui.json";

[[nodiscard]] bool ContainsText(std::string_view Text, std::string_view Search) {
    return core::ToLowerAscii(Text).find(core::ToLowerAscii(Search)) != std::string::npos;
}

}  // namespace

ShellPanel PreferencesPanel::DescribePanel() {
    static constexpr std::array Actions = {
        "editor.preferences_search"_id,
        "editor.key_change"_id,
        "editor.key_clear"_id,
        "editor.key_reset"_id,
        "editor.key_reset_all"_id,
        "editor.window_close"_id,
    };
    return {
        .Screen = "engine://editor/ui/panels/preferences.ui.json",
        .Parent = "root",
        .RegisterResource = &RegisterPanelResource<EditorPreferencesResource>,
        .Actions = Actions,
    };
}

void PreferencesPanel::SetFile(std::filesystem::path InFile) {
    File = std::move(InFile);
}

void PreferencesPanel::Read() {
    if (File.empty()) {
        return;
    }
    const core::Result<EditorPreferences> Read = ReadEditorPreferences(File);
    if (!Read) {
        PLANA_LOG_WARN("Editor preferences are not read: {}", Read.error().Message);
        return;
    }
    Editor.Preferences = *Read;
}

void PreferencesPanel::Save() {
    if (File.empty()) {
        return;
    }
    if (const core::Result<void> Saved = WriteEditorPreferences(File, Editor.Preferences); !Saved) {
        Note = std::format("Not saved: {}", Saved.error().Message);
        PLANA_LOG_ERROR("Editor preferences: {}", Saved.error().Message);
    }
}

void PreferencesPanel::Reset() {
    CapturingKey.reset();
    Note.clear();
}

void PreferencesPanel::ChangeKey(usize Row, KeyChord Chord) {
    const KeyChange Change = Editor.Preferences.Keys.SetChord(Row, Chord);
    if (!Change.Refused.empty()) {
        Note = Change.Refused;
        return;
    }
    Note = Change.LostKey.has_value() ? std::format(
                                            "{} was the key of \"{}\", which has no key now",
                                            KeyChordLabel(Chord),
                                            EditorShortcuts[*Change.LostKey].Action
                                        )
                                      : std::string();
    Save();
}

bool PreferencesPanel::TakeCapturedKey(const platform::InputFrame& Keys, bool Left) {
    if (!CapturingKey.has_value()) {
        return false;
    }
    if (Left) {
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

void PreferencesPanel::Update() {
    auto& State = Editor.Shell.GetResource<EditorPreferencesResource>();
    State.Shown = Editor.OpenWindow == EditorWindow::Preferences;
    State.Note = Note;
    State.KeyRows.clear();
    ShownKeyRows.clear();
    if (!State.Shown) {
        return;
    }
    for (const ShortcutGroup Group : core::EnumValues<ShortcutGroup>) {
        bool HeadingShown = false;
        for (usize Row = 0; Row < EditorShortcuts.size(); ++Row) {
            const EditorShortcut& Shortcut = EditorShortcuts[Row];
            const std::string Keys = KeyChordLabel(Editor.Preferences.Keys.GetChord(Row));
            if (Shortcut.Group != Group || !(ContainsText(Shortcut.Action, Search) || ContainsText(Keys, Search))) {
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
                    .KeysStyle = Capturing                       ? "editor_question"
                        : Editor.Preferences.Keys.IsChanged(Row) ? "editor_heading"
                                                                 : "editor_body",
                    .Changed = Editor.Preferences.Keys.IsChanged(Row),
                    .CanClear = !Shortcut.Required && !Keys.empty(),
                }
            );
            ShownKeyRows.emplace_back(Row);
        }
    }
}

void PreferencesPanel::RunAction(const ui::UiRequestedAction& Action) {
    if (Action.Action == "editor.preferences_search"_id) {
        Search = Action.Text;
    } else if (Action.Action == "editor.key_reset_all"_id) {
        CapturingKey.reset();
        Editor.Preferences.Keys.ResetAll();
        Note = "Every key is back to the one it starts with";
        Save();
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
        Note = CapturingKey.has_value() ? "Press the new key, with Ctrl, Shift or Alt held. Esc cancels." : "";
    } else if (Action.Action == "editor.key_clear"_id) {
        CapturingKey.reset();
        ChangeKey(Row, KeyChord{});
    } else if (Action.Action == "editor.key_reset"_id) {
        CapturingKey.reset();
        ChangeKey(Row, EditorShortcuts[Row].Chord);
    }
}

}  // namespace plana::editor
