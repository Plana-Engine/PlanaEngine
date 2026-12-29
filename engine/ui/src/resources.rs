//! What the UI world holds once: the frame it draws, its input, and what the input asked for.

use plana_core::asset_path::SoundCuePath;
use plana_core::bail;
use plana_core::error::Result;
use plana_core::input::{KeyCode, PointerShape};
use plana_core::json::Json;
use plana_core::math::{Mat4, Vec2, WorldPosition};
use plana_core::string_id::StringId;
use plana_core::ui_control::{UiControlValue, UiRowPlace};
use plana_core::ui_draw::UiDrawList;
use plana_world::Resource;
use plana_world::entity::{EntityId, EntityRef};
use rustc_hash::FxHashMap;

use crate::UiKey;

#[derive(Clone, Copy, Debug, Default, Resource)]
#[resource(key = UiKey)]
pub struct UiTime {
    pub delta_sec: f64,
    pub elapsed_sec: f64,
    pub frame: u64,
}

#[derive(Clone, Copy, Debug, Default, Resource)]
#[resource(key = UiKey)]
pub struct UiViewport {
    pub width_pixels: u32,
    pub height_pixels: u32,
}

/// The camera of the game, where it has one.
#[derive(Clone, Copy, Debug, Default, Resource)]
#[resource(key = UiKey)]
pub struct UiWorldView(pub Option<UiCamera>);

#[derive(Clone, Copy, Debug)]
pub struct UiCamera {
    pub position: WorldPosition,
    pub relative_view_projection: Mat4,
}

/// Screens are made in reference pixels.
#[derive(Clone, Copy, Debug, Resource)]
#[resource(key = UiKey)]
pub struct UiScale {
    pub reference_width_pixels: f32,
    pub reference_height_pixels: f32,
    pub user_scale: f32,
    /// Display pixels per reference pixel.
    pub factor: f32,
}
impl Default for UiScale {
    fn default() -> Self {
        Self {
            reference_width_pixels: 1920.0,
            reference_height_pixels: 1080.0,
            user_scale: 1.0,
            factor: 1.0,
        }
    }
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Resource)]
#[resource(key = UiKey)]
pub struct UiSafeArea {
    pub left_pixels: f32,
    pub top_pixels: f32,
    pub right_pixels: f32,
    pub bottom_pixels: f32,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub enum UiEditKey {
    Type(String),
    Backspace,
    Delete,
    Left,
    Right,
    Home,
    End,
    SelectAll,
    Copy,
    Cut,
    Paste,
    Undo,
    Redo,
    /// Between the lines of a `multi_line` field.
    Up,
    Down,
    NewLine,
    Submit,
    Cancel,
    /// Goes on in the next text field, or in the one before with `extend`.
    NextField,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct UiEdit {
    pub key: UiEditKey,
    pub extend: bool,
    /// Moves or erases to the end of the word.
    pub by_word: bool,
}
impl From<UiEditKey> for UiEdit {
    fn from(key: UiEditKey) -> Self {
        Self {
            key,
            extend: false,
            by_word: false,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum UiDirection {
    Up,
    Down,
    Left,
    Right,
}
impl UiDirection {
    pub fn find(is_asked: impl Fn(Self) -> bool) -> Option<Self> {
        let all = [Self::Up, Self::Down, Self::Left, Self::Right];
        all.into_iter().find(|direction| is_asked(*direction))
    }
}

#[derive(Clone, Debug, Default, Resource)]
#[resource(key = UiKey)]
pub struct UiInput {
    pub pointer_pixels: Option<Vec2>,
    pub pointer_pressed: bool,
    pub pointer_down: bool,
    pub pointer_released: bool,
    pub pointer_extends: bool,
    /// The right button: opens the menu of the list row under the pointer.
    pub menu_pressed: bool,
    /// The window went behind another one: open menus close.
    pub focus_lost: bool,
    pub wheel_steps: f32,
    pub pressed_direction: Option<UiDirection>,
    /// Goes on from button to button after a while.
    pub held_direction: Option<UiDirection>,
    pub confirm_pressed: bool,
    pub cancel_pressed: bool,
    pub previous_tab_pressed: bool,
    pub next_tab_pressed: bool,
    /// How fast the shown text or list scrolls without a pointer: from -1, up, to 1, down.
    pub scroll_speed: f32,
    /// Every input action pressed in this frame, for the `ButtonShortcut`s.
    pub pressed_actions: Vec<StringId>,
    /// For a `KeyButton` that waits for one.
    pub pressed_key: Option<KeyCode>,
    /// A gamepad has no pointer to show what it would press, so while one is in use an open menu always has a focus.
    pub gamepad_in_use: bool,
    pub composing_text: String,
    /// In the order they came.
    pub edits: Vec<UiEdit>,
    pub clipboard_text: String,
}

#[derive(Clone, Copy, Debug, Default, Resource)]
#[resource(key = UiKey)]
pub struct InputFocus {
    pub focused: Option<EntityRef>,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct UiRequestedAction {
    pub action: StringId,
    pub value: UiControlValue,
    pub text: String,
    /// The list row that the control is in.
    pub row: Option<UiRowPlace>,
}

impl UiRequestedAction {
    /// Index of the list item whose row the control is in.
    pub fn item(&self) -> Option<usize> {
        self.row.map(|row| row.item as usize)
    }
}

#[derive(Clone, Debug, Default, Resource)]
#[resource(key = UiKey)]
pub struct UiInputResult {
    pub pointer_used: bool,
    /// The payload of the `DragSource` being dragged.
    pub dragged: Option<String>,
    /// For the edge that the pointer is on or drags.
    pub pointer_shape: PointerShape,
    /// A click here would go to the UI.
    pub pointer_over_ui: bool,
    pub wheel_used: bool,
    pub navigation_used: bool,
    /// The input action that pressed a `ButtonShortcut`.
    pub shortcut_used: Option<StringId>,
    /// The input action of a `KeyButton`, and the key that was pressed for it.
    pub chosen_key: Option<(StringId, KeyCode)>,
    pub all_input_used: bool,
    pub actions: Vec<UiRequestedAction>,
    pub sounds: Vec<SoundCuePath>,
    /// While a text is edited.
    pub text_area: Option<UiTextArea>,
    /// The field took the IME's unfinished text as typed, so the IME must drop its copy.
    pub composition_committed: bool,
    pub copied_text: Option<String>,
}

/// Where the edited text is, for the window of the IME.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct UiTextArea {
    pub min_pixels: Vec2,
    pub size_pixels: Vec2,
    pub caret_offset_pixels: f32,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq, plana_world::NamedEnum)]
pub enum UiInputMode {
    #[default]
    Game,
    Menu,
}

#[derive(Clone, Debug, Default)]
pub struct UiScreenLayer {
    pub path: String,
    pub input_mode: UiInputMode,
    pub cancel_action: Option<StringId>,
    pub roots: Vec<EntityRef>,
    pub saved_focus: Option<EntityRef>,
}

/// The open screens, the lowest first.
#[derive(Clone, Debug, Default, Resource)]
#[resource(key = UiKey)]
pub struct UiScreens {
    pub layers: Vec<UiScreenLayer>,
}

#[derive(Clone, Debug, Default, Resource)]
#[resource(key = UiKey)]
pub struct UiDrawOutput {
    pub draw_list: UiDrawList,
}

pub type UiStrings = FxHashMap<StringId, String>;

#[derive(Clone, Debug, Default, Resource)]
#[resource(key = UiKey)]
pub struct UiStringTable {
    pub strings: UiStrings,
    /// Of the default language, for a key that `strings` does not have.
    pub fallback_strings: UiStrings,
}

impl UiStringTable {
    pub fn read_strings(table: &Json) -> Result<UiStrings> {
        let Json::Object(table) = table else {
            bail!("a string table is one object of keys and strings");
        };
        table
            .iter()
            .map(|(key, text)| match text {
                Json::String(text) => Ok((StringId::new(key), text.clone())),
                _ => bail!("string table key '{key}': not a string"),
            })
            .collect()
    }
}

#[derive(Clone, Debug, Default, Resource)]
#[resource(key = UiKey)]
pub struct UiLocale {
    pub language: String,
    pub default_language: String,
}

/// The nodes as the last layout found them. Siblings are in the order in which they are laid out, not drawn.
#[derive(Clone, Debug, Default, Resource)]
#[resource(key = UiKey)]
pub(crate) struct NodeTree {
    pub roots: Vec<EntityId>,
    children: FxHashMap<EntityId, Vec<EntityId>>,
}

impl NodeTree {
    pub fn children(&self, parent: EntityId) -> &[EntityId] {
        self.children.get(&parent).map_or(&[], Vec::as_slice)
    }
    pub fn clear(&mut self) {
        self.roots.clear();
        self.children.clear();
    }
    pub fn add_child(&mut self, parent: EntityId, child: EntityId) {
        self.children.entry(parent).or_default().push(child);
    }
    pub fn siblings_mut(&mut self) -> impl Iterator<Item = (EntityId, &mut Vec<EntityId>)> {
        self.children
            .iter_mut()
            .map(|(parent, children)| (*parent, children))
    }
}

/// Where each entity of the open screens stands in its screen file.
#[derive(Clone, Debug, Default, Resource)]
#[resource(key = UiKey)]
pub(crate) struct FileOrder(pub FxHashMap<EntityId, usize>);
