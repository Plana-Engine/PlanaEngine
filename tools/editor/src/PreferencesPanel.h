#pragma once

#include <array>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "EditorKeymap.h"
#include "FieldRows.h"
#include "ShellPanel.h"
#include "Shortcuts.h"
#include "plana/core/Reflection.h"
#include "plana/core/StringId.h"
#include "plana/core/Types.h"
#include "plana/platform/InputFrame.h"
#include "plana/ui/UiWorld.h"
#include "plana/world/GameResource.h"

namespace plana::editor {

struct EditorContext;

// One line of the key list in Editor Preferences: a shortcut with its key button, or a group heading (Template).
struct EditorKeyItem {
    std::string Template;
    std::string Action;
    std::string Keys;
    std::string KeysStyle = "editor_body";
    // It has another key than it starts with, so its Reset button shows.
    bool Changed = false;
    // Its key can be removed.
    bool CanClear = false;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

struct EditorPreferencesResource {
    static constexpr auto OnSceneLoad = world::SceneLoad::Reset;

    // Editor Preferences: its settings, the key list and the line under it.
    bool Shown = false;
    std::vector<EditorFieldItem> PreferenceRows;
    std::vector<EditorKeyItem> KeyRows;
    std::string Note;

    [[nodiscard]] static const core::TypeDescriptor& DescribeType();
};

// The Editor Preferences window: the language, the idle time of agents' engines and the key of every shortcut, kept in
// the person's preferences file.
class PreferencesPanel {
public:
    explicit PreferencesPanel(EditorContext& InEditor)
        : Editor(InEditor) {}

    [[nodiscard]] static ShellPanel DescribePanel();
    static constexpr std::array Actions = {
        "editor.preferences_search"_id,
        "editor.key_change"_id,
        "editor.key_clear"_id,
        "editor.key_reset"_id,
        "editor.key_reset_all"_id,
    };

    // InFile keeps the preferences; an empty path saves nothing. InOsLanguages are the person's system languages, best
    // first, which the Editor follows until a language is picked.
    void Start(std::filesystem::path InFile, std::vector<std::string> InOsLanguages);
    // Reads the file: at the start, and when a person comes back to this window, because another Editor may have
    // changed it.
    void Read();
    // Keeps what a person wrote: the next change writes a new file.
    void SetBrokenFileAside();
    [[nodiscard]] std::string DescribeBrokenFile() const;

    void Update();
    void RunAction(const ui::UiRequestedAction& Action);
    // The rows above the key list: the language and the idle engine's exit time.
    void RunRowAction(const ui::UiRequestedAction& Action);
    // Forgets the row that waits for a key and the line under the list.
    void Reset();
    [[nodiscard]] bool IsWaitingForKey() const noexcept {
        return CapturingKey.has_value();
    }
    // The key pressed while a row of the key list waits for one; true while a row waits, so keys are not shortcuts.
    // Left: the person went on to something else.
    [[nodiscard]] bool TakeCapturedKey(const platform::InputFrame& Keys, bool Left);

private:
    void Save();
    void ChangeKey(usize Row, KeyChord Chord);
    void ShowKeyChange(usize Row, KeyChord Chord, const KeyChange& Change);
    void ChangeLanguage(usize Option);
    void ChangeIdleEngineExit(std::string_view Text);
    void ShowLanguage();

    EditorContext& Editor;
    std::filesystem::path File;
    std::vector<std::string> OsLanguages;
    std::string Search;
    // The EditorShortcuts row of each shown line (nothing for a heading), and the row waiting for its new key.
    std::vector<std::optional<usize>> ShownKeyRows;
    std::optional<usize> CapturingKey;
    // The person's keys from before Reset All, which its next click brings back.
    std::optional<EditorKeymap> KeysBeforeReset;
    // The line under the list.
    std::string Note;
    // Where the file went that could not be read; empty when none was.
    std::string BrokenFile;
};

}  // namespace plana::editor
