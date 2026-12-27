use crate::{NamedEnum, Reflect};

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, NamedEnum)]
pub enum UiTextEdit {
    #[default]
    Typed,
    Submitted,
    /// The player went to another control without Enter.
    Left,
    /// Up on the first line of a field. The player goes on typing.
    Above,
    /// Down on its last line. The player goes on typing.
    Below,
}

/// What the player set a UI control to; only the control's own kind has a value
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct UiControlValue {
    /// Checkbox
    pub checked: Option<bool>,
    /// Slider
    pub slider: Option<f32>,
    /// Dropdown: index of the chosen option
    pub option: Option<u32>,
    /// TextInput: a keystroke, Enter, or another control taking the focus
    pub text_edit: Option<UiTextEdit>,
}

impl UiControlValue {
    /// Whether a text field asked and the player is done with it.
    pub fn ends_text_edit(&self) -> bool {
        matches!(
            self.text_edit,
            Some(UiTextEdit::Submitted | UiTextEdit::Left)
        )
    }
}
