//! Typing in text fields.

use plana_core::math::Vec2;
use plana_core::ui_control::{UiControlValue, UiTextEdit};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::world::params::{Res, ResMut};

use crate::components::{
    Button, FollowedCaret, InteractionRuntime, Node, NodeRuntime, ScrollPosition, TextInput,
    TextInputPress, TextInputRuntime, TextInputState, TextRuntime, UiAction, UiCaretStop,
    UiInteraction,
};
use crate::links::Links;
use crate::resources::{
    InputFocus, NodeTree, UiEdit, UiEditKey, UiInput, UiInputMode, UiInputResult, UiScale,
    UiScreens, UiTextArea, UiTime,
};
use crate::scrolling::{find_scroller_around, scroll_into_view};
use crate::style::UiStyles;

const DOUBLE_CLICK_SEC: f64 = 0.4;
const DRAG_START_PIXELS: f32 = 3.0;
const TYPING_PAUSE_SEC: f64 = 1.0;
const MAX_UNDO_STATES: usize = 200;

/// The last stop at or before `byte`.
pub(crate) fn find_caret_stop(stops: &[UiCaretStop], byte: u32) -> UiCaretStop {
    let after = stops.partition_point(|stop| stop.byte <= byte);
    after
        .checked_sub(1)
        .map_or_else(UiCaretStop::default, |at| stops[at])
}

fn nearest_caret_byte(stops: &[UiCaretStop], x_pixels: f32, line: u32) -> u32 {
    let distance = |stop: &UiCaretStop| (stop.x_pixels - x_pixels).abs();
    stops
        .iter()
        .filter(|stop| stop.line == line)
        .min_by(|a, b| distance(a).total_cmp(&distance(b)))
        .map_or(0, |stop| stop.byte)
}

fn next_character(text: &str, byte: usize) -> usize {
    text.ceil_char_boundary(byte + 1)
}
fn previous_character(text: &str, byte: usize) -> usize {
    text.floor_char_boundary(byte.saturating_sub(1))
}

fn is_word_character(character: char) -> bool {
    character.is_ascii_alphanumeric() || character == '_' || !character.is_ascii()
}

/// Over what separates words, then to the end of the word.
fn next_word(text: &str, byte: usize) -> usize {
    let rest = &text[byte..];
    let start = rest.find(is_word_character).unwrap_or(rest.len());
    let end = rest[start..].find(|character| !is_word_character(character));
    byte + end.map_or(rest.len(), |end| start + end)
}
fn previous_word(text: &str, byte: usize) -> usize {
    text[..byte]
        .trim_end_matches(|character| !is_word_character(character))
        .trim_end_matches(is_word_character)
        .len()
}

fn line_start(text: &str, byte: usize) -> usize {
    text[..byte].rfind('\n').map_or(0, |end| end + 1)
}
fn line_end(text: &str, byte: usize) -> usize {
    text[byte..].find('\n').map_or(text.len(), |end| byte + end)
}

/// Tabs, and line ends in a field of one line, become a space, so pasted words stay apart; other control characters go.
fn clean_text(text: &str, most_characters: usize, keeps_lines: bool) -> String {
    text.chars()
        .filter_map(|character| match character {
            '\n' if keeps_lines => Some('\n'),
            '\n' | '\t' => Some(' '),
            '\0'..'\u{20}' | '\u{7F}' => None,
            _ => Some(character),
        })
        .take(most_characters)
        .collect()
}

impl TextInputRuntime {
    pub(crate) fn forget_edits(&mut self) {
        self.undo_states.clear();
        self.redo_states.clear();
        self.in_typing_run = false;
    }

    fn push_undo(&mut self, before: TextInputState) {
        if self.undo_states.len() == MAX_UNDO_STATES {
            self.undo_states.remove(0);
        }
        self.undo_states.push(before);
    }
    /// The field that is typed in got a text of `length` bytes in place of `before`.
    pub(crate) fn note_retyped(&mut self, before: String, length: usize, now_sec: f64) {
        self.push_undo(TextInputState {
            text: before,
            caret_byte: self.caret_byte,
            anchor_byte: self.anchor_byte,
        });
        self.redo_states.clear();
        self.start_editing(length, now_sec);
    }

    /// Starts typing with the caret at `caret`, or moves the caret of a field that is typed in.
    pub(crate) fn start_editing(&mut self, caret: usize, now_sec: f64) {
        if !self.editing {
            self.forget_edits();
            self.typed = false;
        }
        self.in_typing_run = false;
        self.editing = true;
        self.caret_byte = caret as u32;
        self.anchor_byte = self.caret_byte;
        self.composition.clear();
        self.caret_moved_sec = now_sec;
    }

    fn stop_editing(&mut self) {
        self.editing = false;
        self.composition.clear();
    }

    fn selection(&self) -> std::ops::Range<usize> {
        let (caret, anchor) = (self.caret_byte as usize, self.anchor_byte as usize);
        caret.min(anchor)..caret.max(anchor)
    }
    fn has_selection(&self) -> bool {
        self.caret_byte != self.anchor_byte
    }
    /// Selects nothing.
    fn place_caret(&mut self, byte: usize) {
        self.caret_byte = byte as u32;
        self.anchor_byte = self.caret_byte;
    }
    /// The key moves the caret there, or extends the selection to there.
    fn follow_key(&mut self, byte: usize, press: &UiEdit) {
        if press.extend {
            self.caret_byte = byte as u32;
        } else {
            self.place_caret(byte);
        }
    }
}

/// How typing in a field ended.
#[derive(Clone, Copy, PartialEq, Eq)]
enum EditEnd {
    Submitted,
    Cancelled,
    ToNextField,
    ToFieldBefore,
    Above,
    Below,
    PastedNoText,
}

#[derive(plana_world::SystemParam)]
pub(crate) struct FieldView<'w> {
    links: Links<'w>,
    buttons: Query<'w, &'static Button>,
    interactions: Query<'w, &'static InteractionRuntime>,
    actions: Query<'w, &'static UiAction>,
    placed: Query<'w, &'static NodeRuntime>,
    texts: Query<'w, &'static TextRuntime>,
    nodes: Query<'w, &'static Node>,
    tree: Res<'w, NodeTree>,
    input: Res<'w, UiInput>,
    screens: Res<'w, UiScreens>,
    scale: Res<'w, UiScale>,
    time: Res<'w, UiTime>,
}

impl FieldView<'_> {
    /// The text that shows what is typed in the field, and where it is.
    fn value_text(&self, field: EntityId) -> Option<(&TextRuntime, &NodeRuntime)> {
        find_value_text(&self.tree, &self.texts, &self.placed, field)
    }
}

fn find_value_text<'q>(
    tree: &NodeTree,
    texts: &'q Query<&TextRuntime>,
    placed: &'q Query<&NodeRuntime>,
    field: EntityId,
) -> Option<(&'q TextRuntime, &'q NodeRuntime)> {
    let mut children = tree.children(field).iter();
    children.find_map(|child| Some((texts.get(*child)?, placed.get(*child)?)))
}

/// One field, for one frame.
struct Field<'a, 'w> {
    view: &'a FieldView<'w>,
    result: &'a mut UiInputResult,
    entity: EntityId,
    input: &'a mut TextInput,
    state: &'a mut TextInputRuntime,
    changed: bool,
    /// An undo or redo changed it.
    restored: bool,
}

impl<'a, 'w> Field<'a, 'w> {
    fn new(
        view: &'a FieldView<'w>,
        result: &'a mut UiInputResult,
        entity: EntityId,
        input: &'a mut TextInput,
        state: &'a mut TextInputRuntime,
    ) -> Self {
        Self {
            view,
            result,
            entity,
            input,
            state,
            changed: false,
            restored: false,
        }
    }

    fn caret(&self) -> usize {
        self.state.caret_byte as usize
    }
    fn stops(&self) -> &[UiCaretStop] {
        let text = self.view.value_text(self.entity);
        text.map_or(&[], |(text, _)| &text.caret_stops)
    }

    /// The text goes along with the syllable that the IME has not finished, as the field shows it.
    fn ask(&mut self, edit: UiTextEdit) {
        let Some(action) = self.view.actions.get(self.entity) else {
            return;
        };
        let mut text = self.input.text.clone();
        text.insert_str(self.caret().min(text.len()), &self.state.composition);
        let value = UiControlValue::TextEdit(edit);
        let links = &self.view.links;
        let action = links.make_action(self.entity, action.name, value, text);
        self.result.actions.push(action);
    }

    fn capture(&self) -> TextInputState {
        TextInputState {
            text: self.input.text.clone(),
            caret_byte: self.state.caret_byte,
            anchor_byte: self.state.anchor_byte,
        }
    }
    fn restore(&mut self, kept: TextInputState) {
        self.input.text = kept.text;
        self.state.caret_byte = kept.caret_byte;
        self.state.anchor_byte = kept.anchor_byte;
        self.changed = true;
        self.restored = true;
    }

    fn erase(&mut self, range: std::ops::Range<usize>) {
        self.changed |= !range.is_empty();
        self.state.place_caret(range.start);
        self.input.text.replace_range(range, "");
    }
    fn erase_selection_or(&mut self, range: std::ops::Range<usize>) {
        self.erase(if self.state.has_selection() {
            self.state.selection()
        } else {
            range
        });
    }
    fn insert(&mut self, typed: &str) {
        self.erase(self.state.selection());
        let most = self.input.max_characters as usize;
        let room = most.saturating_sub(self.input.text.chars().count());
        let clean = clean_text(typed, room, self.input.multi_line);
        if !clean.is_empty() {
            let caret = self.caret();
            self.input.text.insert_str(caret, &clean);
            self.state.place_caret(caret + clean.len());
            self.changed = true;
        }
    }

    /// Up or Down between lines, by where the text was last laid out.
    fn move_to_line(&mut self, press: &UiEdit) -> Option<EditEnd> {
        let is_up = press.key == UiEditKey::Up;
        let stops = self.stops();
        let from = find_caret_stop(stops, self.state.caret_byte);
        let last_line = stops.last().map_or(0, |stop| stop.line);
        if is_up && from.line == 0 {
            return Some(EditEnd::Above);
        }
        if !is_up && from.line >= last_line {
            return Some(EditEnd::Below);
        }
        let line = if is_up { from.line - 1 } else { from.line + 1 };
        let byte = nearest_caret_byte(stops, from.x_pixels, line) as usize;
        let byte = self.input.text.floor_char_boundary(byte);
        self.state.follow_key(byte, press);
        None
    }

    fn move_sideways(&mut self, byte: usize, press: &UiEdit, end_of_selection: usize) {
        if self.state.has_selection() && !press.extend {
            self.state.place_caret(end_of_selection);
        } else {
            self.state.follow_key(byte, press);
        }
    }

    fn press_key(&mut self, press: &UiEdit) -> Option<EditEnd> {
        let caret = self.caret();
        let text = &self.input.text;
        let (previous, next) = if press.by_word {
            (previous_word(text, caret), next_word(text, caret))
        } else {
            (previous_character(text, caret), next_character(text, caret))
        };
        let selection = self.state.selection();
        match &press.key {
            UiEditKey::Type(typed) => self.insert(typed),
            UiEditKey::Up | UiEditKey::Down => return self.move_to_line(press),
            UiEditKey::NewLine => {
                if self.input.multi_line {
                    self.insert("\n");
                }
            }
            UiEditKey::Backspace => self.erase_selection_or(previous..caret),
            UiEditKey::Delete => self.erase_selection_or(caret..next),
            UiEditKey::Left => self.move_sideways(previous, press, selection.start),
            UiEditKey::Right => self.move_sideways(next, press, selection.end),
            UiEditKey::Home => {
                let start = if press.by_word {
                    0
                } else {
                    line_start(text, caret)
                };
                self.state.follow_key(start, press);
            }
            UiEditKey::End => {
                let end = if press.by_word {
                    text.len()
                } else {
                    line_end(text, caret)
                };
                self.state.follow_key(end, press);
            }
            UiEditKey::SelectAll => {
                self.state.caret_byte = text.len() as u32;
                self.state.anchor_byte = 0;
            }
            UiEditKey::Copy | UiEditKey::Cut => {
                if self.state.has_selection() {
                    self.result.copied_text = Some(text[selection.clone()].to_owned());
                    if press.key == UiEditKey::Cut {
                        self.erase(selection);
                    }
                }
            }
            UiEditKey::Paste => match self.result.copied_text.clone() {
                Some(copied_this_frame) => self.insert(&copied_this_frame),
                None if self.view.input.clipboard_text.is_empty() => {
                    return Some(EditEnd::PastedNoText);
                }
                None => self.insert(&self.view.input.clipboard_text),
            },
            UiEditKey::Undo => {
                if let Some(kept) = self.state.undo_states.pop() {
                    self.state.redo_states.push(self.capture());
                    self.restore(kept);
                }
            }
            UiEditKey::Redo => {
                if let Some(kept) = self.state.redo_states.pop() {
                    self.state.undo_states.push(self.capture());
                    self.restore(kept);
                    self.state.place_caret(self.caret());
                }
            }
            UiEditKey::Submit => return Some(EditEnd::Submitted),
            UiEditKey::Cancel => return Some(EditEnd::Cancelled),
            UiEditKey::NextField if press.extend => return Some(EditEnd::ToFieldBefore),
            UiEditKey::NextField => return Some(EditEnd::ToNextField),
        }
        None
    }

    fn apply_edits(&mut self) -> Option<EditEnd> {
        if self.input.read_only {
            return self.apply_edits_to_read_only();
        }
        let input = &*self.view.input;
        if !input.composing_text.is_empty() && self.state.has_selection() {
            self.erase(self.state.selection());
        }
        let is_type = |press: &UiEdit| matches!(press.key, UiEditKey::Type(_));
        // The IME finishes its text before it passes on an arrow key, often in the same frame.
        let ime_has_keys = !input.composing_text.is_empty()
            || (!self.state.composition.is_empty() && !input.edits.iter().any(is_type));
        self.state.composition = clean_text(&input.composing_text, usize::MAX, false);
        input
            .edits
            .iter()
            .filter(|press| {
                !ime_has_keys
                    || is_type(press)
                    || matches!(press.key, UiEditKey::Submit | UiEditKey::Cancel)
            })
            .find_map(|press| self.press_key(press))
            .or_else(|| self.end_by_gamepad())
    }

    /// The only edits that such a text takes: those that move in it, select, copy or leave it.
    fn apply_edits_to_read_only(&mut self) -> Option<EditEnd> {
        self.state.composition.clear();
        let edits = self.view.input.edits.iter();
        let harmless = edits.filter_map(|press| match press.key {
            UiEditKey::Type(_)
            | UiEditKey::NewLine
            | UiEditKey::Backspace
            | UiEditKey::Delete
            | UiEditKey::Paste
            | UiEditKey::Undo
            | UiEditKey::Redo => None,
            UiEditKey::Cut => Some(UiEdit {
                key: UiEditKey::Copy,
                ..press.clone()
            }),
            _ => Some(press.clone()),
        });
        harmless
            .collect::<Vec<_>>()
            .iter()
            .find_map(|press| self.press_key(press))
            .or_else(|| self.end_by_gamepad())
    }

    /// The keyboard sends edits for it instead.
    fn end_by_gamepad(&self) -> Option<EditEnd> {
        let input = &*self.view.input;
        if !input.gamepad_in_use {
            None
        } else if input.confirm_pressed {
            Some(EditEnd::Submitted)
        } else {
            input.cancel_pressed.then_some(EditEnd::Cancelled)
        }
    }

    fn keep_for_undo(&mut self, before: TextInputState) {
        let state = &mut *self.state;
        if !self.changed || self.restored {
            state.in_typing_run &= !self.restored && before.caret_byte == state.caret_byte;
            return;
        }
        let mut edits = self.view.input.edits.iter();
        let is_typing = before.caret_byte == before.anchor_byte
            && edits.all(|press| matches!(press.key, UiEditKey::Type(_)));
        let paused_sec = self.view.time.elapsed_sec - state.caret_moved_sec;
        let goes_on = is_typing && state.in_typing_run && paused_sec < TYPING_PAUSE_SEC;
        state.in_typing_run = is_typing;
        state.redo_states.clear();
        if goes_on {
            return;
        }
        state.push_undo(before);
    }

    /// A click or Enter keeps the unfinished syllable where it was typed.
    fn keep_composition(&mut self) {
        if !self.state.editing || self.state.composition.is_empty() {
            return;
        }
        let composition = std::mem::take(&mut self.state.composition);
        let changed_before = std::mem::replace(&mut self.changed, false);
        self.insert(&composition);
        self.result.composition_committed = true;
        if self.changed {
            self.state.typed = true;
            self.ask(UiTextEdit::Typed);
        }
        self.changed |= changed_before;
    }

    /// The focus goes elsewhere.
    fn leave(&mut self) {
        self.keep_composition();
        if self.state.editing && self.state.typed {
            self.ask(UiTextEdit::Left);
        }
        self.state.stop_editing();
    }

    /// The field that is typed in was disabled.
    fn stop(&mut self) {
        self.keep_composition();
        self.state.stop_editing();
    }

    fn clear_text(&mut self) {
        self.input.text.clear();
        self.state.place_caret(0);
    }

    /// Returns how typing ended; `None` while it goes on.
    fn edit(&mut self) -> Option<EditEnd> {
        // Something else may have set a shorter text.
        for byte in [&mut self.state.caret_byte, &mut self.state.anchor_byte] {
            *byte = self.input.text.floor_char_boundary(*byte as usize) as u32;
        }
        let before = self.capture();
        let composition_before = self.state.composition.clone();
        let end = self.apply_edits();
        let caret_moved = (before.caret_byte, before.anchor_byte)
            != (self.state.caret_byte, self.state.anchor_byte);
        self.keep_for_undo(before);
        let composition_changed = composition_before != self.state.composition;
        if self.changed || caret_moved || composition_changed {
            self.state.caret_moved_sec = self.view.time.elapsed_sec;
        }
        if self.changed || composition_changed {
            self.state.typed |= self.changed;
            self.ask(UiTextEdit::Typed);
        }
        match end? {
            EditEnd::Above => self.ask(UiTextEdit::Above),
            EditEnd::Below => self.ask(UiTextEdit::Below),
            EditEnd::PastedNoText => self.ask(UiTextEdit::PastedNoText),
            EditEnd::Submitted => {
                self.keep_composition();
                self.ask(UiTextEdit::Submitted);
                if !self.input.clear_on_submit {
                    self.state.stop_editing();
                    return end;
                }
                self.clear_text();
                self.state.typed = false;
                self.state.start_editing(0, self.view.time.elapsed_sec);
                self.state.forget_edits();
            }
            EditEnd::Cancelled => {
                self.state.composition.clear();
                if self.input.clear_on_cancel && !self.input.text.is_empty() {
                    self.clear_text();
                    self.ask(UiTextEdit::Typed);
                }
                self.state.stop_editing();
                return end;
            }
            EditEnd::ToNextField | EditEnd::ToFieldBefore => {
                self.leave();
                return end;
            }
        }
        None
    }

    fn caret_at(&self, pointer_pixels: Vec2) -> usize {
        let length = self.input.text.len();
        let Some((text, placed)) = self.view.value_text(self.entity) else {
            return length;
        };
        if length == 0 {
            return 0;
        }
        let pointer_pixels = placed.draw_transform().apply_inverse(pointer_pixels);
        let place = pointer_pixels - placed.inside_padding().min_pixels;
        let last_line = text.line_count.saturating_sub(1);
        let line = (place.y / text.line_height_pixels.max(1.0)).floor() as u32;
        let byte = nearest_caret_byte(&text.caret_stops, place.x, line.min(last_line));
        self.input.text.floor_char_boundary(byte as usize)
    }

    fn press_pointer(&mut self, pointer_pixels: Vec2) {
        let now_sec = self.view.time.elapsed_sec;
        self.keep_composition();
        let was_editing = self.state.editing;
        let anchor = self.state.anchor_byte as usize;
        let last_press = self.state.press.filter(|_| was_editing);
        let is_second = last_press.is_some_and(|press| now_sec - press.at_sec < DOUBLE_CLICK_SEC);
        let caret = self.caret_at(pointer_pixels);
        self.state.start_editing(caret, now_sec);
        self.state.by_pointer = true;
        self.state.press = Some(TextInputPress {
            at_sec: now_sec,
            pointer_pixels,
            selects: false,
        });
        let text = &self.input.text;
        let selected = if was_editing && self.view.input.pointer_extends {
            (text.floor_char_boundary(anchor), caret)
        } else if is_second {
            let start = previous_word(text, next_character(text, caret));
            (start, next_word(text, start))
        } else if !was_editing && self.input.select_on_click {
            (0, text.len())
        } else {
            return;
        };
        self.state.anchor_byte = selected.0 as u32;
        self.state.caret_byte = selected.1 as u32;
    }

    fn follow_pointer(&mut self) {
        let input = &self.view.input;
        let interaction = self.view.interactions.get(self.entity);
        let interaction = interaction.map_or(UiInteraction::None, |state| state.value);
        let Some(pointer_pixels) = input.pointer_pixels else {
            return;
        };
        if interaction != UiInteraction::None && input.pointer_pressed {
            self.press_pointer(pointer_pixels);
        } else if interaction == UiInteraction::Pressed
            && input.pointer_down
            && self.state.editing
            && let Some(press) = &mut self.state.press
            && (press.selects
                || (pointer_pixels - press.pointer_pixels).length() >= DRAG_START_PIXELS)
        {
            press.selects = true;
            self.state.caret_byte = self.caret_at(pointer_pixels) as u32;
            self.state.caret_moved_sec = self.view.time.elapsed_sec;
        }
    }

    fn report_editing(&mut self) {
        self.result.all_input_used = true;
        self.result.navigation_used = true;
        let mut area = UiTextArea::default();
        if let Some(field) = self.view.placed.get(self.entity) {
            let drawn = field.drawn_area();
            area.min_pixels = drawn.min_pixels;
            area.size_pixels = drawn.size_pixels;
            if let Some((text, placed)) = self.view.value_text(self.entity) {
                let is_typed = !self.input.text.is_empty() || !self.state.composition.is_empty();
                let caret = self.state.caret_byte + self.state.composition.len() as u32;
                let caret_x = if is_typed {
                    find_caret_stop(&text.caret_stops, caret).x_pixels
                } else {
                    0.0
                };
                let text_x = placed.inside_padding().min_pixels.x - field.position_pixels.x;
                area.caret_offset_pixels = ((text_x + caret_x) * field.draw_scale.x)
                    .clamp(0.0, drawn.size_pixels.x.max(0.0));
            }
        }
        self.result.text_area = Some(area);
    }
}

type FieldQuery<'w> = Query<
    'w,
    (
        EntityId,
        &'static mut TextInput,
        &'static mut TextInputRuntime,
    ),
>;

#[derive(Clone, Copy)]
enum FieldSide {
    Before,
    After,
}

/// The field on that side of `from`, as they are read: line by line in its list, or else beside it.
fn find_field_beside(
    view: &FieldView,
    fields: &FieldQuery,
    from: EntityId,
    side: FieldSide,
) -> Option<EntityId> {
    let links = &view.links;
    let parent = links.parent_of(from);
    let around = links
        .ancestry(from)
        .skip(1)
        .find(|at| links.list(*at).is_some())
        .or(parent);
    let place = |entity| {
        let position = view.placed.get(entity)?.position_pixels;
        Some((position.y, position.x))
    };
    let start = place(from)?;
    let mut found = None;
    for (entity, ..) in fields {
        let is_usable = view.placed.get(entity).is_some_and(NodeRuntime::is_visible)
            && view.buttons.get(entity).is_some_and(|it| !it.disabled)
            && around.is_none_or(|around| links.is_within(entity, around));
        let Some(place) = place(entity).filter(|_| is_usable) else {
            continue;
        };
        let nearest = found.map(|(_, place)| place);
        let is_nearer = match side {
            FieldSide::Before => place < start && nearest.is_none_or(|nearest| place > nearest),
            FieldSide::After => place > start && nearest.is_none_or(|nearest| place < nearest),
        };
        if is_nearer {
            found = Some((entity, place));
        }
    }
    found.map(|(entity, _)| entity)
}

pub(crate) fn type_in_fields(
    view: FieldView,
    mut fields: FieldQuery,
    mut scrolls: Query<(EntityId, &mut ScrollPosition)>,
    mut focus: ResMut<InputFocus>,
    mut result: ResMut<UiInputResult>,
) {
    let focused = view.links.entities.resolve(&focus.focused);
    let has_menu_screen = view
        .screens
        .layers
        .iter()
        .any(|layer| layer.input_mode == UiInputMode::Menu);
    let mut ended = None;
    for (entity, input, state) in &mut fields {
        let is_disabled = view.buttons.get(entity).is_none_or(|it| it.disabled);
        let mut field = Field::new(&view, &mut result, entity, input, state);
        let is_focused = focused == Some(entity);
        if !is_focused {
            field.leave();
            continue;
        }
        if is_disabled {
            field.stop();
            continue;
        }
        let was_editing = field.state.editing;
        if was_editing {
            ended = field.edit();
        }
        field.follow_pointer();
        if !was_editing && !field.state.editing && view.input.confirm_pressed {
            let end = field.input.text.len();
            field.state.start_editing(end, view.time.elapsed_sec);
            field.state.by_pointer = false;
        }
        if field.state.editing {
            field.report_editing();
        } else if !has_menu_screen || (was_editing && field.state.by_pointer) {
            focus.focused = None;
        }
    }
    let side = match ended {
        Some(EditEnd::ToNextField) => FieldSide::After,
        Some(EditEnd::ToFieldBefore) => FieldSide::Before,
        _ => return,
    };
    let next = focused.and_then(|from| find_field_beside(&view, &fields, from, side));
    focus.focused = next.and_then(|next| view.links.entities.find_ref(next));
    let Some(entity) = next else {
        return;
    };
    let Some((_, input, state)) = fields.get_mut(entity) else {
        return;
    };
    // Typing replaces all of the text.
    state.start_editing(input.text.len(), view.time.elapsed_sec);
    state.anchor_byte = 0;
    state.by_pointer = true;
    let scrolls_down =
        |at| scrolls.contains(at) && view.nodes.get(at).is_some_and(Node::scrolls_down);
    if let Some(scroller) = find_scroller_around(entity, &view.links, scrolls_down) {
        scroll_into_view(entity, scroller, &view.placed, &mut scrolls, &view.scale);
    }
    Field::new(&view, &mut result, entity, input, state).report_editing();
}

/// Scrolls each field to its caret.
pub(crate) fn follow_carets(
    mut fields: Query<(
        EntityId,
        &TextInput,
        &mut TextInputRuntime,
        &NodeRuntime,
        &mut ScrollPosition,
    )>,
    texts: Query<&TextRuntime>,
    placed: Query<&NodeRuntime>,
    tree: Res<NodeTree>,
    styles: Res<UiStyles>,
    scale: Res<UiScale>,
) {
    let factor = scale.pixels_per_reference_pixel();
    for (entity, input, state, field, scroll) in &mut fields {
        let Some((text, text_node)) = find_value_text(&tree, &texts, &placed, entity) else {
            continue;
        };
        if !state.editing {
            state.followed_caret = None;
            scroll.offset_pixels.x = 0.0;
            if !input.read_only {
                scroll.offset_pixels.y = 0.0;
            }
            continue;
        }
        let style = styles.text_inputs.get(&input.style);
        let caret_width = style.map_or(0.0, |style| style.caret_width_pixels) * factor;
        let caret = state.caret_byte + state.composition.len() as u32;
        let caret = find_caret_stop(&text.caret_stops, caret);
        let room = field.inside_padding();
        // Until the caret moves, the wheel may scroll it out of view.
        let followed = FollowedCaret {
            moved_sec: state.caret_moved_sec,
            stop: caret,
            room_pixels: room.size_pixels,
        };
        if state.followed_caret.replace(followed) == Some(followed) {
            continue;
        }
        let line_height = text.line_height_pixels;
        let applied = field.scroll_offset_pixels;
        let caret_min = text_node.inside_padding().min_pixels + applied - room.min_pixels
            + Vec2::new(caret.x_pixels, caret.line as f32 * line_height);
        let caret_max = caret_min + Vec2::new(caret_width, line_height);
        let offset = applied
            .max(caret_max - room.size_pixels)
            .min(caret_min)
            .max(Vec2::ZERO)
            / factor;
        scroll.offset_pixels.x = offset.x;
        if input.multi_line {
            scroll.offset_pixels.y = offset.y;
        }
    }
}
