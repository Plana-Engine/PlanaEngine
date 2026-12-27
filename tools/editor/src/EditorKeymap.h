#pragma once

#include <array>
#include <optional>
#include <string>
#include <string_view>

#include "Shortcuts.h"
#include "plana/core/Json.h"
#include "plana/core/Types.h"

namespace plana::editor {

// What giving a shortcut a key did. Refused is the string key of why nothing changed, KeptBy the row that keeps the key
// then, and LostKey the row that had the key before.
struct KeyChange {
    std::string_view Refused;
    std::optional<usize> KeptBy;
    std::optional<usize> LostKey;
};

// The keys one person uses: EditorShortcuts' own, with the ones they changed. A key belongs to one row at most, so
// giving it to a row takes it from the row that had it.
class EditorKeymap {
public:
    EditorKeymap();

    // The key of the row EditorShortcuts[Row]; not bound when the person removed it.
    [[nodiscard]] KeyChord GetChord(usize Row) const noexcept {
        return Chords[Row];
    }
    [[nodiscard]] bool IsChanged(usize Row) const noexcept {
        return Chords[Row] != EditorShortcuts[Row].Chord;
    }
    [[nodiscard]] KeyChange SetChord(usize Row, KeyChord Chord);
    // Back to the key it starts with; the key it had goes back to the command it was taken from.
    [[nodiscard]] KeyChange ResetChord(usize Row);
    void ResetAll();

    // The first key that runs Command, as text for a menu; empty when it has none.
    [[nodiscard]] std::string LabelFor(ShortcutCommand Command) const;
    // The same for a sentence: NoKey when it has none.
    // The key that works while the game has the input.
    [[nodiscard]] std::string DescribeInGame(ShortcutCommand Command, std::string_view NoKey) const;
    [[nodiscard]] std::string DescribeFor(ShortcutCommand Command, std::string_view NoKey) const;

    // The changed rows, {"save_scene": "Ctrl+Shift+S", "rename_selected": ""}: an empty text is a removed key.
    [[nodiscard]] core::Json ToJson() const;
    // Replaces every key. Entries this Editor cannot use are logged and skipped.
    void FromJson(const core::Json& Changed);

private:
    [[nodiscard]] std::optional<usize> FindRow(KeyChord Chord) const noexcept;

    std::array<KeyChord, EditorShortcuts.size()> Chords{};
};

[[nodiscard]] std::optional<usize> FindShortcutRow(std::string_view Name) noexcept;

}  // namespace plana::editor
