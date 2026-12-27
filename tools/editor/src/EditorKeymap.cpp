#include "EditorKeymap.h"

#include <array>
#include <optional>
#include <string>
#include <string_view>

#include "plana/core/Log.h"

namespace plana::editor {

EditorKeymap::EditorKeymap() {
    ResetAll();
}

void EditorKeymap::ResetAll() {
    for (usize Row = 0; Row < Chords.size(); ++Row) {
        Chords[Row] = EditorShortcuts[Row].Chord;
    }
}

std::optional<usize> EditorKeymap::FindRow(KeyChord Chord) const noexcept {
    for (usize Row = 0; Row < Chords.size(); ++Row) {
        if (Chord.IsBound() && Chords[Row] == Chord) {
            return Row;
        }
    }
    return std::nullopt;
}

KeyChange EditorKeymap::SetChord(usize Row, KeyChord Chord) {
    KeyChange Change;
    Change.Refused = ExplainRefusedChord(EditorShortcuts[Row], Chord);
    if (!Change.Refused.empty()) {
        return Change;
    }
    const std::optional<usize> Before = FindRow(Chord);
    if (Before.has_value() && *Before != Row) {
        if (EditorShortcuts[*Before].Required) {
            Change.Refused = "editor.preferences.key_kept";
            Change.KeptBy = Before;
            return Change;
        }
        Chords[*Before] = KeyChord{};
        Change.LostKey = Before;
    }
    Chords[Row] = Chord;
    return Change;
}

KeyChange EditorKeymap::ResetChord(usize Row) {
    const KeyChord Given = Chords[Row];
    KeyChange Change = SetChord(Row, EditorShortcuts[Row].Chord);
    if (Change.Refused.empty() && Given.IsBound() && !FindRow(Given).has_value()) {
        const auto Owner = std::ranges::find(EditorShortcuts, Given, &EditorShortcut::Chord);
        if (Owner != EditorShortcuts.end()) {
            KeyChord& Lost = Chords[static_cast<usize>(Owner - EditorShortcuts.begin())];
            Lost = Lost.IsBound() ? Lost : Given;
        }
    }
    return Change;
}

std::string EditorKeymap::LabelFor(ShortcutCommand Command) const {
    for (usize Row = 0; Row < Chords.size(); ++Row) {
        if (EditorShortcuts[Row].Command == Command && Chords[Row].IsBound()) {
            return KeyChordLabel(Chords[Row]);
        }
    }
    return {};
}

std::string EditorKeymap::DescribeFor(ShortcutCommand Command, std::string_view NoKey) const {
    const std::string Label = LabelFor(Command);
    return Label.empty() ? std::string(NoKey) : Label;
}

std::string EditorKeymap::DescribeInGame(ShortcutCommand Command, std::string_view NoKey) const {
    for (usize Row = 0; Row < EditorShortcuts.size(); ++Row) {
        if (EditorShortcuts[Row].Command == Command && EditorShortcuts[Row].WhileGameHasInput &&
            Chords[Row].IsBound()) {
            return KeyChordLabel(Chords[Row]);
        }
    }
    return std::string(NoKey);
}

core::Json EditorKeymap::ToJson() const {
    core::Json Changed = core::Json::MakeObject();
    for (usize Row = 0; Row < Chords.size(); ++Row) {
        if (IsChanged(Row)) {
            Changed[EditorShortcuts[Row].Name] = KeyChordLabel(Chords[Row]);
        }
    }
    return Changed;
}

void EditorKeymap::FromJson(const core::Json& Changed) {
    std::array<std::optional<KeyChord>, EditorShortcuts.size()> Chosen;
    for (const auto& [Name, Value] : Changed.Members()) {
        const std::optional<usize> Row = FindShortcutRow(Name);
        const std::string* const Label = Value.AsString();
        const std::optional<KeyChord> Chord = Label == nullptr ? std::nullopt
            : Label->empty()                                   ? std::optional(KeyChord{})
                                                               : ParseKeyChord(*Label);
        if (!Row.has_value() || !Chord.has_value() || !ExplainRefusedChord(EditorShortcuts[*Row], *Chord).empty()) {
            PLANA_LOG_WARN("Editor preferences: the key of '{}' cannot be used and is skipped", Name);
            continue;
        }
        Chosen[*Row] = Chord;
    }
    // A key two rows want goes to the row that always needs one, then to the row the person chose it for; a row whose
    // starting key someone else has now is left without a key.
    ResetAll();
    const std::array<KeyChord, EditorShortcuts.size()> Defaults = Chords;
    Chords.fill(KeyChord{});
    for (const bool Required : {true, false}) {
        for (const bool Changing : {true, false}) {
            for (usize Row = 0; Row < Chords.size(); ++Row) {
                if (EditorShortcuts[Row].Required != Required || Chosen[Row].has_value() != Changing) {
                    continue;
                }
                const KeyChord Wanted = Chosen[Row].value_or(Defaults[Row]);
                Chords[Row] = FindRow(Wanted).has_value() ? KeyChord{} : Wanted;
            }
        }
    }
    for (usize Row = 0; Row < Chords.size(); ++Row) {
        if (EditorShortcuts[Row].Required && !Chords[Row].IsBound()) {
            PLANA_LOG_WARN("Editor preferences: two commands that always need a key share one; every key is reset");
            ResetAll();
            return;
        }
    }
}

std::optional<usize> FindShortcutRow(std::string_view Name) noexcept {
    for (usize Row = 0; Row < EditorShortcuts.size(); ++Row) {
        if (EditorShortcuts[Row].Name == Name) {
            return Row;
        }
    }
    return std::nullopt;
}

}  // namespace plana::editor
