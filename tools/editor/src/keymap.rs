//! The keys of one person: those the shortcuts start with, and the ones that the person changed.

use log::warn;
use plana_core::json::Json;

use crate::shortcuts::{KeyChord, SHORTCUTS, ShortcutCommand, find_shortcut};

/// Why a shortcut did not get a key.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct RefusedKey {
    /// A string key.
    pub reason: &'static str,
    /// The row that keeps the key, where that is the reason.
    pub kept_by: Option<usize>,
}

/// A key belongs to one row of `SHORTCUTS` at most, so giving it to a row takes it from another.
#[derive(Clone, Debug, PartialEq)]
pub struct Keymap {
    chords: Vec<Option<KeyChord>>,
}

impl Default for Keymap {
    fn default() -> Self {
        let first = SHORTCUTS.iter().map(|shortcut| Some(shortcut.first_chord));
        Self {
            chords: first.collect(),
        }
    }
}

impl Keymap {
    pub fn chord(&self, row: usize) -> Option<KeyChord> {
        self.chords[row]
    }
    pub fn is_changed(&self, row: usize) -> bool {
        self.chords[row] != Some(SHORTCUTS[row].first_chord)
    }
    fn find_row(&self, chord: KeyChord) -> Option<usize> {
        self.chords.iter().position(|taken| *taken == Some(chord))
    }

    /// Returns the row that had the key before.
    pub fn set_chord(
        &mut self,
        row: usize,
        chord: Option<KeyChord>,
    ) -> Result<Option<usize>, RefusedKey> {
        if let Some(reason) = SHORTCUTS[row].refuses(chord) {
            return Err(RefusedKey {
                reason,
                kept_by: None,
            });
        }
        let before = chord
            .and_then(|chord| self.find_row(chord))
            .filter(|before| *before != row);
        if let Some(before) = before {
            if SHORTCUTS[before].is_required {
                return Err(RefusedKey {
                    reason: "editor.preferences.key_kept",
                    kept_by: Some(before),
                });
            }
            self.chords[before] = None;
        }
        self.chords[row] = chord;
        Ok(before)
    }

    /// The key that the row had goes back to the shortcut it was taken from. Returns the row that lost its key.
    pub fn reset_chord(&mut self, row: usize) -> Result<Option<usize>, RefusedKey> {
        let given = self.chords[row];
        let lost = self.set_chord(row, Some(SHORTCUTS[row].first_chord))?;
        if let Some(given) = given.filter(|given| self.find_row(*given).is_none()) {
            let owner = SHORTCUTS.iter().position(|own| own.first_chord == given);
            if let Some(owner) = owner {
                self.chords[owner].get_or_insert(given);
            }
        }
        Ok(lost)
    }

    /// The first key that runs the command.
    pub fn find_chord(&self, command: ShortcutCommand) -> Option<KeyChord> {
        self.find_where(|row| SHORTCUTS[row].command == command)
    }
    /// The key that also works while the game has the input.
    pub fn find_chord_in_game(&self, command: ShortcutCommand) -> Option<KeyChord> {
        self.find_where(|row| SHORTCUTS[row].command == command && SHORTCUTS[row].works_in_game)
    }
    fn find_where(&self, is_wanted: impl Fn(usize) -> bool) -> Option<KeyChord> {
        let mut rows = self.chords.iter().enumerate();
        rows.find_map(|(row, chord)| chord.filter(|_| is_wanted(row)))
    }

    /// The changed rows, with an empty text for a removed key.
    pub fn to_json(&self) -> Json {
        let mut changed = Json::object();
        for (row, chord) in self.chords.iter().enumerate() {
            if self.is_changed(row) {
                let label = chord.map_or_else(String::new, |chord| chord.to_string());
                changed.set(SHORTCUTS[row].name, label);
            }
        }
        changed
    }

    /// Entries that this Editor cannot use are logged and skipped.
    pub fn from_json(changed: &Json) -> Self {
        let mut chosen = vec![None; SHORTCUTS.len()];
        for (name, label) in changed.members() {
            let chord = match label.as_str() {
                Some("") => Some(None),
                Some(label) => KeyChord::parse(label).map(Some),
                None => None,
            };
            let row = find_shortcut(name);
            match (row, chord) {
                (Some(row), Some(chord)) if SHORTCUTS[row].refuses(chord).is_none() => {
                    chosen[row] = Some(chord);
                }
                _ => warn!("Editor preferences: the key of '{name}' cannot be used and is skipped"),
            }
        }
        // A key that two rows want goes to the row that always needs one, then to the row the person chose it for.
        let mut keys = Self {
            chords: vec![None; SHORTCUTS.len()],
        };
        let mut rows: Vec<_> = (0..SHORTCUTS.len()).collect();
        rows.sort_by_key(|row| (!SHORTCUTS[*row].is_required, chosen[*row].is_none()));
        for row in rows {
            let wanted = chosen[row].unwrap_or(Some(SHORTCUTS[row].first_chord));
            keys.chords[row] = wanted.filter(|chord| keys.find_row(*chord).is_none());
        }
        let lacks_key = |(row, chord): (usize, &Option<KeyChord>)| {
            chord.is_none() && SHORTCUTS[row].is_required
        };
        if keys.chords.iter().enumerate().any(lacks_key) {
            warn!(
                "Editor preferences: two commands that always need a key share one; every key is reset"
            );
            return Self::default();
        }
        keys
    }
}
