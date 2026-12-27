//! Turns the keys that edit text into what a text field of the UI does.

use plana_platform::input::{KeyCode, TextEdit, TextInputFrame};
use plana_platform::platform::{Platform, TextInputArea, TextInputState};
use plana_ui::resources::{UiEdit, UiEditKey, UiInput, UiInputResult};

fn edit_of_control_key(key: KeyCode, shift: bool) -> Option<UiEditKey> {
    Some(match key {
        KeyCode::KeyA => UiEditKey::SelectAll,
        KeyCode::Insert | KeyCode::KeyC => UiEditKey::Copy,
        KeyCode::KeyX => UiEditKey::Cut,
        KeyCode::KeyV => UiEditKey::Paste,
        KeyCode::KeyZ if shift => UiEditKey::Redo,
        KeyCode::KeyZ => UiEditKey::Undo,
        KeyCode::KeyY => UiEditKey::Redo,
        _ => return None,
    })
}

fn edit_of_shift_key(key: KeyCode) -> Option<UiEditKey> {
    Some(match key {
        KeyCode::Insert => UiEditKey::Paste,
        KeyCode::Delete => UiEditKey::Cut,
        KeyCode::Enter => UiEditKey::NewLine,
        _ => return None,
    })
}

fn edit_of_key(key: KeyCode) -> Option<UiEditKey> {
    Some(match key {
        KeyCode::Backspace => UiEditKey::Backspace,
        KeyCode::Delete => UiEditKey::Delete,
        KeyCode::Left => UiEditKey::Left,
        KeyCode::Right => UiEditKey::Right,
        KeyCode::Up => UiEditKey::Up,
        KeyCode::Down => UiEditKey::Down,
        KeyCode::Home => UiEditKey::Home,
        KeyCode::End => UiEditKey::End,
        KeyCode::Enter => UiEditKey::Submit,
        KeyCode::Escape => UiEditKey::Cancel,
        KeyCode::Tab => UiEditKey::NextField,
        _ => return None,
    })
}

fn ui_edit(edit: TextEdit) -> Option<UiEdit> {
    let (key, shift, control, alt) = match edit {
        TextEdit::Typed(text) => return Some(UiEditKey::Type(text).into()),
        TextEdit::Key {
            key,
            shift,
            control,
            alt,
        } => (key, shift, control, alt),
    };
    let with_extend = |key| UiEdit {
        extend: shift,
        ..UiEdit::from(key)
    };
    if control && let Some(edit) = edit_of_control_key(key, shift) {
        return Some(with_extend(edit));
    }
    // With these, Ctrl or Alt makes a shortcut, such as Alt+Enter, that a text field leaves alone.
    let is_shortcut = (control || alt)
        && matches!(
            key,
            KeyCode::Enter | KeyCode::Tab | KeyCode::Up | KeyCode::Down
        );
    if is_shortcut {
        return None;
    }
    let of_shift = shift.then(|| edit_of_shift_key(key)).flatten();
    Some(UiEdit {
        by_word: control,
        ..with_extend(of_shift.or_else(|| edit_of_key(key))?)
    })
}

/// Gives a UI the text that a person typed.
pub fn add_text_input(platform: &Platform, text: TextInputFrame, input: &mut UiInput) {
    input.composing_text.push_str(&text.composition);
    input
        .edits
        .extend(text.edits.into_iter().filter_map(ui_edit));
    if input.edits.iter().any(|edit| edit.key == UiEditKey::Paste) {
        input.clipboard_text = platform.clipboard_text();
    }
}

/// Where the platform shows the window of the input method.
pub fn text_input_state(used: &UiInputResult) -> TextInputState {
    TextInputState {
        area: used.text_area.map(|area| TextInputArea {
            min_pixels: area.min_pixels,
            size_pixels: area.size_pixels,
            caret_offset_pixels: area.caret_offset_pixels,
        }),
        drop_composition: used.composition_committed,
    }
}
