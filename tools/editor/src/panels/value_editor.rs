//! The value editor: the color or the curve of the row that was clicked, under the list that shows the row.

use std::collections::HashMap;

use plana_core::json::Json;
use plana_core::math::Vec2;
use plana_core::string_id::StringId;
use plana_ui::components::NodeArea;
use plana_ui::resources::UiRequestedAction;
use plana_ui::values::UiLength;
use plana_world::{Reflect, Resource};

use crate::color::PickedColor;
use crate::context::{EditorContext, Window};
use crate::fields::{
    FieldOwner, FieldValue, OpenValue, ShownRows, ValueEdit, keep_three_digits, round_life,
    show_number,
};
use crate::life_keys::KeyRange;
use crate::panel::{Panel, PanelAction};
use crate::shell::Shell;
use crate::value_drawings::{
    EDGE, draw_alphas, draw_before_and_now, draw_graph, draw_hues, draw_square, find_handle,
};

/// What the value editor shows
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct EditorValue {
    pub shown: bool,
    pub title: String,
    pub has_keys: bool,
    pub has_color: bool,
    pub has_number: bool,
    pub has_alpha: bool,
    pub can_remove_key: bool,
    /// One key alone has no time
    pub life_fixed: bool,
    #[field(default = UiLength::Px(120.0))]
    pub keys_height: UiLength,
    /// The number at the top of the graph
    pub top: String,
    pub life: String,
    pub number: String,
    pub hex: String,
    pub brightness: String,
}

/// What a press of the pointer holds until it is let go.
#[derive(Clone, Copy)]
enum Held {
    Square,
    Hues,
    Alphas,
    Key {
        /// From the key's middle.
        grab: Vec2,
        /// Until the pointer has moved away: a press only picks the key.
        pressed_at: Option<Vec2>,
        /// The graph does not rescale while a key is dragged.
        range: KeyRange,
    },
    Nothing,
}

/// A color in its owner, and the place of its key.
type ColorPlace = (FieldOwner, Vec<String>, usize);

#[derive(Default)]
pub struct ValueEditor {
    open: Option<OpenValue>,
    /// How the person picked each color.
    chosen_colors: HashMap<ColorPlace, PickedColor>,
    held: Option<Held>,
    /// The row is to be scrolled into view: it was opened, or an edit put others above it.
    reveals: bool,
    shown_place: Option<usize>,
}

fn color_place(field: &FieldValue, key: usize) -> ColorPlace {
    (field.owner.clone(), field.path.clone(), key)
}

/// The pointer's place in what `edge` leaves of the area, 0 to 1 inside.
fn share_of(area: NodeArea, pointer: Vec2, edge: Vec2) -> Vec2 {
    let size = (area.size_pixels - edge * 2.0).max(Vec2::splat(1.0));
    (pointer - area.min_pixels - edge) / size
}

fn size_of(shell: &Shell, node: &str, before_layout: Vec2) -> Vec2 {
    let size = shell.find_node(node).map(|area| area.size_pixels);
    let is_laid_out = |size: &Vec2| size.x > 1.0 && size.y > 1.0;
    size.filter(is_laid_out).unwrap_or(before_layout)
}

impl ValueEditor {
    /// Opens on this value, or closes when it is open on it.
    pub(crate) fn toggle(&mut self, value: &FieldValue) {
        let open = self.open.take();
        let is_same = open.is_some_and(|open| open.field.is_same_field(value));
        self.open = (!is_same).then(|| OpenValue::new(value.clone()));
        self.held = None;
        self.reveals = true;
        self.shown_place = None;
    }

    /// Takes over what the row of the open value shows. Returns the list and the place of the row.
    fn follow_row(&mut self, cx: &EditorContext) -> Option<(&'static str, usize)> {
        let open = self.open.as_mut()?;
        let list = cx.front_field_list();
        let (place, value) = cx.fields.shown_rows(list).find_value(&open.field)?;
        if value.is_unset {
            return None;
        }
        let chosen = self.chosen_colors.get(&color_place(value, open.selected()));
        open.show(value.clone(), chosen.copied());
        Some((list, place))
    }

    fn write_edit(&mut self, cx: &mut EditorContext, edit: ValueEdit, by_pointer: bool) {
        if let Some(notice) = edit.notice {
            notice.show(cx);
        }
        let (Some(changed), Some(open)) = (edit.changed, &self.open) else {
            return;
        };
        if open.field.is_color() {
            let place = color_place(&open.field, open.selected());
            self.chosen_colors.insert(place, open.picked());
        }
        cx.edit_field(&open.field, by_pointer, |_, edited| {
            (!edited.is_unset).then(|| changed.clone())
        });
    }

    fn answer(&mut self, cx: &mut EditorContext, asked: &UiRequestedAction) {
        if self.follow_row(cx).is_some()
            && let Some(open) = &mut self.open
        {
            let edit = open.read_edit(asked);
            self.write_edit(cx, edit, false);
        }
    }

    /// The value that the pointer asks for.
    fn follow_pointer(&mut self, shell: &Shell) -> ValueEdit {
        const PARTS: [(&str, Held); 4] = [
            ("value_square", Held::Square),
            ("value_hue", Held::Hues),
            ("value_alpha", Held::Alphas),
            ("value_keys", Held::Nothing),
        ];
        let part = PARTS.iter().find(|(node, _)| shell.is_held(node));
        let (Some(open), Some(pointer), Some((node, part))) =
            (&mut self.open, shell.pointer(), part)
        else {
            self.held = None;
            return ValueEdit::default();
        };
        let Some(area) = shell.find_node(node) else {
            return ValueEdit::default();
        };
        let held = match &mut self.held {
            Some(held) => held,
            None if *node == "value_keys" => {
                let (held, edit) = press_graph(open, area, pointer);
                self.held = Some(held);
                return edit;
            }
            None => self.held.insert(*part),
        };
        let share = share_of(area, pointer, Vec2::ZERO).clamp(Vec2::ZERO, Vec2::splat(1.0));
        let mut color = open.picked();
        match held {
            Held::Nothing => return ValueEdit::default(),
            Held::Key {
                grab,
                pressed_at,
                range,
            } => {
                const DRAG_START_PIXELS: f32 = 3.0;
                if pressed_at.is_some_and(|start| (pointer - start).length() < DRAG_START_PIXELS) {
                    return ValueEdit::default();
                }
                *pressed_at = None;
                return drag_key(open, area, pointer - *grab, *range);
            }
            Held::Square => {
                color.saturation = share.x;
                color.value = 1.0 - share.y;
            }
            Held::Hues => color.hue = share.y,
            Held::Alphas => color.alpha = 1.0 - share.y,
        }
        ValueEdit {
            changed: Some(open.change_color(color)),
            notice: None,
        }
    }

    fn describe(&self) -> EditorValue {
        let Some(open) = &self.open else {
            return EditorValue::default();
        };
        let has_color = open.field.is_color();
        let mut view = EditorValue {
            shown: true,
            title: open.field.field.key.to_owned(),
            has_color,
            has_alpha: has_color && open.has_alpha(),
            can_remove_key: open.keys().len() > 1,
            life_fixed: open.keys().len() == 1,
            has_keys: !open.keys().is_empty(),
            has_number: !open.keys().is_empty() && !has_color,
            ..EditorValue::default()
        };
        if let Some(key) = open.selected_key() {
            view.life = show_number(&Json::from(key.life));
            view.number = show_number(&Json::from(key.number()));
            view.keys_height = UiLength::Px(if has_color { 48.0 } else { 120.0 });
            view.top = if has_color {
                String::new()
            } else {
                show_number(&Json::from(self.graph_range(open).top))
            };
        }
        if has_color {
            view.hex = open.picked().to_hex_text(open.has_alpha());
            view.brightness = open.shown_brightness().to_string();
        }
        view
    }
    fn graph_range(&self, open: &OpenValue) -> KeyRange {
        match self.held {
            Some(Held::Key { range, .. }) => range,
            _ => KeyRange::of(open.keys()),
        }
    }

    fn draw(&self, shell: &mut Shell) {
        const GRAPH_SIZE: Vec2 = Vec2::new(300.0, 120.0);
        const STRIP_SIZE: Vec2 = Vec2::new(18.0, 120.0);
        let Some(open) = &self.open else {
            return;
        };
        let mut drawings = Vec::new();
        if !open.keys().is_empty() {
            let size = size_of(shell, "value_keys", GRAPH_SIZE);
            drawings.push(("value_keys", draw_graph(size, open, self.graph_range(open))));
        }
        if open.field.is_color() {
            let picked = open.picked();
            let square = size_of(shell, "value_square", GRAPH_SIZE);
            let strip = size_of(shell, "value_hue", STRIP_SIZE);
            let swatch = size_of(shell, "value_before", Vec2::new(48.0, 20.0));
            drawings.push(("value_square", draw_square(square, picked)));
            drawings.push(("value_hue", draw_hues(strip, picked)));
            drawings.push(("value_alpha", draw_alphas(strip, picked)));
            let swatches = draw_before_and_now(swatch, open.before(), open.color());
            drawings.push(("value_before", swatches));
        }
        for (name, drawing) in drawings {
            shell.ui_mut().set_drawing(StringId::new(name), drawing);
        }
    }
}

/// A press takes the key under the pointer, or puts a new one there.
fn press_graph(open: &mut OpenValue, area: NodeArea, pointer: Vec2) -> (Held, ValueEdit) {
    const GRAB_PIXELS: f32 = 9.0;
    let range = KeyRange::of(open.keys());
    let is_color = open.field.is_color();
    let grab_of = |key| pointer - area.min_pixels - find_handle(area.size_pixels, open, range, key);
    let near = open.keys().iter().enumerate().filter_map(|(place, key)| {
        let grab = grab_of(key);
        let pixels = if is_color {
            grab.x.abs()
        } else {
            grab.length()
        };
        (pixels <= GRAB_PIXELS).then_some((place, grab, pixels))
    });
    let nearest = near.min_by(|a, b| a.2.total_cmp(&b.2));
    let life = f64::from(share_of(area, pointer, EDGE).x.clamp(0.0, 1.0));
    let beside = || {
        let place = open.find_key_beside(life)?;
        Some((place, grab_of(&open.keys()[place])))
    };
    let taken = nearest
        .map(|(place, grab, _)| (place, grab))
        .or_else(beside);
    if let Some((place, grab)) = taken {
        open.select_key(place);
        let held = Held::Key {
            grab,
            pressed_at: Some(pointer),
            range,
        };
        return (held, ValueEdit::default());
    }
    let added = open.add_key(life);
    if added.changed.is_none() {
        return (Held::Nothing, added);
    }
    let held = Held::Key {
        grab: Vec2::ZERO,
        pressed_at: None,
        range,
    };
    (held, drag_key(open, area, pointer, range))
}

fn drag_key(open: &OpenValue, area: NodeArea, handle: Vec2, range: KeyRange) -> ValueEdit {
    let Some(key) = open.selected_key() else {
        return ValueEdit::default();
    };
    let share = share_of(area, handle, EDGE);
    let life = round_life(f64::from(share.x));
    let value = if open.field.is_color() {
        key.value.clone()
    } else {
        // Nothing goes below zero that has no value there already.
        let lowest = if range.bottom == 0.0 { 0.0 } else { f32::MIN };
        let number = range.number_at(1.0 - share.y).max(lowest);
        let field = open.field.field;
        let low = field.minimum.unwrap_or(f64::MIN);
        let high = field.maximum.unwrap_or(f64::MAX);
        Json::from(keep_three_digits(f64::from(number)).max(low).min(high))
    };
    ValueEdit {
        changed: Some(open.move_key(life, value)),
        notice: None,
    }
}

impl Panel for ValueEditor {
    const SCREEN: &'static str = "engine://editor/ui/panels/value_editor.ui.json";
    const PARENT: &'static str = "details";
    type View = EditorValue;
    const ACTIONS: &'static [(&'static str, PanelAction<Self>)] = &[
        ("editor.value_close", |editor, _, _| editor.open = None),
        ("editor.value_remove_key", Self::answer),
        ("editor.value_restore", Self::answer),
        ("editor.value_life", Self::answer),
        ("editor.value_number", Self::answer),
        ("editor.value_hex", Self::answer),
        ("editor.value_brightness", Self::answer),
    ];

    fn update(&mut self, cx: &mut EditorContext) {
        if let Some((list, place)) = self.follow_row(cx) {
            let is_in_window = cx.desk.open_window == Some(Window::ProjectSettings);
            let page = if is_in_window {
                "project_settings_page"
            } else {
                "details"
            };
            cx.shell.move_node("value_editor", page);
            self.reveals |= self.shown_place.is_some_and(|shown| shown != place);
            self.shown_place = Some(place);
            if self.reveals && cx.shell.find_node("value_editor").is_some() {
                let pixels = ShownRows::pixels_of(place, 1);
                cx.shell.scroll_into_view(list, pixels.start, pixels.end);
                self.reveals = false;
            }
            let edit = self.follow_pointer(cx.shell);
            self.write_edit(cx, edit, true);
        } else {
            self.open = None;
        }
        let view = self.describe();
        *cx.shell.view() = view;
        self.draw(cx.shell);
    }
}
