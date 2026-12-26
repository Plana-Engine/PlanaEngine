#include "PreferencesPanel.h"

#include <array>
#include <cmath>
#include <format>
#include <utility>

#include "EditorContext.h"
#include "EditorPreferences.h"
#include "plana/core/AsciiText.h"
#include "plana/core/Log.h"
#include "plana/platform/FileUtility.h"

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
            .Field("PreferenceRows", &EditorPreferencesResource::PreferenceRows)
            .Field("KeyRows", &EditorPreferencesResource::KeyRows)
            .Field("Note", &EditorPreferencesResource::Note)
            .Build();
    return Descriptor;
}

namespace {

constexpr std::string_view HeadingRow = "engine://editor/ui/key_rows/heading.ui.json";
// A day; whoever wants longer types 0.
constexpr u32 MaxIdleEngineExitMinutes = 1440u;

[[nodiscard]] bool ContainsText(std::string_view Text, std::string_view Search) {
    return core::ToLowerAscii(Text).find(core::ToLowerAscii(Search)) != std::string::npos;
}

[[nodiscard]] std::string_view DescribeGroup(ShortcutGroup Group) {
    switch (Group) {
        case ShortcutGroup::General:
            return "editor.shortcut_group.general";
        case ShortcutGroup::Edit:
            return "editor.shortcut_group.edit";
        case ShortcutGroup::Play:
            return "editor.shortcut_group.play";
        case ShortcutGroup::View:
            return "editor.shortcut_group.view";
    }
    std::unreachable();
}

// The options are EditorShell::Languages in their order.
[[nodiscard]] EditorFieldItem MakeLanguageRow(const EditorContext& Editor) {
    EditorFieldItem Row{
        .Template = FieldRowFile("enum"),
        .Label = Editor.Translate("editor.preferences.language"),
        .Tip = Editor.Translate("editor.preferences.language_tip"),
    };
    for (const auto& [Code, Name] : EditorShell::Languages) {
        if (Code == Editor.Shell.GetLanguage()) {
            Row.Selected = static_cast<u32>(Row.Options.size());
        }
        Row.Options.emplace_back(Name);
    }
    Row.Value = Row.Options[Row.Selected];
    return Row;
}

[[nodiscard]] EditorFieldItem MakeIdleEngineExitRow(const EditorContext& Editor) {
    return {
        .Label = Editor.Translate("editor.preferences.idle_engine_exit"),
        .Tip = Editor.Translate("editor.preferences.idle_engine_exit_tip"),
        .Value = std::format("{}", Editor.Preferences.IdleEngineExitMinutes.value_or(0u)),
    };
}

}  // namespace

ShellPanel PreferencesPanel::DescribePanel() {
    return {
        .Screen = "engine://editor/ui/panels/preferences.ui.json",
        .Parent = "root",
        .RegisterResource = &RegisterPanelResource<EditorPreferencesResource>,
    };
}

void PreferencesPanel::Start(std::filesystem::path InFile, std::vector<std::string> InOsLanguages) {
    File = std::move(InFile);
    OsLanguages = std::move(InOsLanguages);
    Read();
    ShowLanguage();
    if (!BrokenFile.empty()) {
        Editor.ShowStatus(DescribeBrokenFile());
    }
}

std::string PreferencesPanel::DescribeBrokenFile() const {
    return Editor.Translate("editor.preferences.broken_file", {{"path", BrokenFile}});
}

void PreferencesPanel::Read() {
    if (File.empty()) {
        return;
    }
    const core::Result<EditorPreferences> Read = ReadEditorPreferences(File);
    if (!Read) {
        PLANA_LOG_WARN("Editor preferences are not read: {}", Read.error().Message);
        if (Read.error().Code == core::ErrorCode::InvalidData) {
            SetBrokenFileAside();
        }
        return;
    }
    Editor.Preferences = *Read;
    ShowLanguage();
}

void PreferencesPanel::SetBrokenFileAside() {
    std::filesystem::path Aside = File;
    Aside += ".broken";
    std::error_code Error;
    std::filesystem::rename(File, Aside, Error);
    if (!Error) {
        BrokenFile = platform::PathToUtf8(Aside);
    }
}

void PreferencesPanel::ShowLanguage() {
    std::vector<std::string> Supported;
    Supported.reserve(EditorShell::Languages.size());
    for (const auto& [Code, Name] : EditorShell::Languages) {
        Supported.emplace_back(Code);
    }
    const std::string Picked = ui::PickStartLanguage({
                                                         .Chosen = Editor.Preferences.Language,
                                                         .OsLanguages = OsLanguages,
                                                         .SupportedLanguages = Supported,
                                                         .DefaultLanguage = Supported.front(),
                                                     })
                                   .Language;
    if (Picked == Editor.Shell.GetLanguage()) {
        return;
    }
    if (const core::Result<void> Set = Editor.Shell.SetLanguage(Picked); !Set) {
        PLANA_LOG_ERROR("Editor language: {}", Set.error().Message);
        return;
    }
    PLANA_LOG_INFO("Editor language: {}", Picked);
}

void PreferencesPanel::ChangeLanguage(usize Option) {
    if (Option >= EditorShell::Languages.size()) {
        return;
    }
    Editor.Preferences.Language = EditorShell::Languages[Option].first;
    Note.clear();
    ShowLanguage();
    Save();
}

void PreferencesPanel::ChangeIdleEngineExit(std::string_view Text) {
    const std::optional<f64> Minutes = ParseNumber(Text);
    if (!Minutes.has_value() || *Minutes < 0.0 || *Minutes > MaxIdleEngineExitMinutes ||
        *Minutes != std::floor(*Minutes)) {
        Note = Editor.Translate(
            "editor.preferences.idle_engine_exit_refused",
            {{"maximum", std::format("{}", MaxIdleEngineExitMinutes)}}
        );
        return;
    }
    const std::optional<u32> Asked = *Minutes == 0.0 ? std::nullopt : std::optional(static_cast<u32>(*Minutes));
    Note.clear();
    if (Editor.Preferences.IdleEngineExitMinutes != Asked) {
        Editor.Preferences.IdleEngineExitMinutes = Asked;
        Save();
    }
}

void PreferencesPanel::Save() {
    if (File.empty()) {
        return;
    }
    if (const core::Result<void> Saved = WriteEditorPreferences(File, Editor.Preferences); !Saved) {
        Note = Editor.Translate("editor.preferences.not_saved", {{"reason", Saved.error().Message}});
        PLANA_LOG_ERROR("Editor preferences: {}", Saved.error().Message);
    }
}

void PreferencesPanel::Reset() {
    CapturingKey.reset();
    KeysBeforeReset.reset();
    Note.clear();
}

void PreferencesPanel::ChangeKey(usize Row, KeyChord Chord) {
    KeysBeforeReset.reset();
    ShowKeyChange(Row, Chord, Editor.Preferences.Keys.SetChord(Row, Chord));
}

void PreferencesPanel::ShowKeyChange(usize Row, KeyChord Chord, const KeyChange& Change) {
    if (!Change.Refused.empty()) {
        Note = Editor.Translate(
            Change.Refused,
            {{"keys", KeyChordLabel(Chord)},
             {"action", Editor.Translate(EditorShortcuts[Change.KeptBy.value_or(Row)].Action)}}
        );
        return;
    }
    Note = Change.LostKey.has_value()
        ? Editor.Translate(
              "editor.preferences.key_taken",
              {{"keys", KeyChordLabel(Chord)}, {"action", Editor.Translate(EditorShortcuts[*Change.LostKey].Action)}}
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
        if (WasUnusableKeyPressed(Keys)) {
            Note = Editor.Translate("editor.preferences.key_unusable");
        }
        return true;
    }
    const usize Row = *CapturingKey;
    CapturingKey.reset();
    Note.clear();
    // Escape alone cancels; it can be nobody's key.
    if (*Pressed != KeyChord{.Key = platform::KeyCode::Escape}) {
        ChangeKey(Row, *Pressed);
    }
    return true;
}

void PreferencesPanel::Update() {
    auto& State = Editor.Shell.GetResource<EditorPreferencesResource>();
    State.Shown = Editor.OpenWindow == EditorWindow::Preferences;
    State.Note = Note.empty() && !BrokenFile.empty() ? DescribeBrokenFile() : Note;
    State.PreferenceRows.clear();
    State.KeyRows.clear();
    ShownKeyRows.clear();
    if (!State.Shown) {
        return;
    }
    State.PreferenceRows.push_back(MakeLanguageRow(Editor));
    State.PreferenceRows.push_back(MakeIdleEngineExitRow(Editor));
    for (const ShortcutGroup Group : core::EnumValues<ShortcutGroup>) {
        bool HeadingShown = false;
        for (usize Row = 0; Row < EditorShortcuts.size(); ++Row) {
            const EditorShortcut& Shortcut = EditorShortcuts[Row];
            const std::string Keys = KeyChordLabel(Editor.Preferences.Keys.GetChord(Row));
            const std::string Does = Editor.Translate(Shortcut.Action);
            if (Shortcut.Group != Group || !(ContainsText(Does, Search) || ContainsText(Keys, Search))) {
                continue;
            }
            if (!HeadingShown) {
                State.KeyRows.push_back(
                    EditorKeyItem{.Template = std::string(HeadingRow), .Action = Editor.Translate(DescribeGroup(Group))}
                );
                ShownKeyRows.emplace_back();
                HeadingShown = true;
            }
            const bool Capturing = CapturingKey == Row;
            State.KeyRows.push_back(
                EditorKeyItem{
                    .Action = Does,
                    .Keys = Capturing  ? Editor.Translate("editor.preferences.press_key")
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

void PreferencesPanel::RunRowAction(const ui::UiRequestedAction& Action) {
    if (Action.Action == "editor.field_enum"_id) {
        ChangeLanguage(static_cast<usize>(Action.Input));
    } else if (Action.Action == "editor.field_text"_id && Action.Input != ui::TextInputTyped) {
        ChangeIdleEngineExit(Action.Text);
    }
}

void PreferencesPanel::RunAction(const ui::UiRequestedAction& Action) {
    if (Action.Action == "editor.preferences_search"_id) {
        Search = Action.Text;
    } else if (Action.Action == "editor.key_reset_all"_id) {
        CapturingKey.reset();
        if (KeysBeforeReset.has_value()) {
            Editor.Preferences.Keys = *KeysBeforeReset;
            KeysBeforeReset.reset();
            Note = Editor.Translate("editor.preferences.keys_restored");
        } else {
            KeysBeforeReset = Editor.Preferences.Keys;
            Editor.Preferences.Keys.ResetAll();
            Note = Editor.Translate("editor.preferences.keys_reset");
        }
        Save();
        return;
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
        Note = CapturingKey.has_value() ? Editor.Translate("editor.preferences.press_new_key") : std::string();
    } else if (Action.Action == "editor.key_clear"_id) {
        CapturingKey.reset();
        ChangeKey(Row, KeyChord{});
    } else if (Action.Action == "editor.key_reset"_id) {
        CapturingKey.reset();
        KeysBeforeReset.reset();
        ShowKeyChange(Row, EditorShortcuts[Row].Chord, Editor.Preferences.Keys.ResetChord(Row));
    }
}

}  // namespace plana::editor
