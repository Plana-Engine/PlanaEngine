//! What the value editor edits: a color, or the keys of a value over a particle's life.

use plana_core::json::Json;
use plana_core::math::Vec4;
use plana_ui::resources::UiRequestedAction;

use crate::color::PickedColor;
use crate::fields::numbers::{parse_number, round_to};
use crate::fields::value::{FieldValue, ValueNotice, ValueShape};
use crate::life_keys::{LifeKey, color_at, number_at, read_color, read_life_keys, write_life_keys};

const MOST_KEYS: usize = 8;
const SMALLEST_LIFE_GAP: f64 = 0.001;

pub(crate) fn round_life(life: f64) -> f64 {
    round_to(life, 1000.0)
}

fn write_color(color: Vec4, with_alpha: bool) -> Json {
    let channels = color.to_array();
    let shown = if with_alpha {
        &channels[..]
    } else {
        &channels[..3]
    };
    let rounded = shown
        .iter()
        .map(|channel| round_to(f64::from(*channel), 10_000.0));
    Json::Array(rounded.map(Json::from).collect())
}

/// The new value that an edit asks for, and why it is not what was asked for.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct ValueEdit {
    pub changed: Option<Json>,
    pub notice: Option<ValueNotice>,
}

impl ValueEdit {
    fn to(changed: Json) -> Self {
        Self {
            changed: Some(changed),
            notice: None,
        }
    }
    fn refused(notice: ValueNotice) -> Self {
        Self {
            changed: None,
            notice: Some(notice),
        }
    }
}

pub struct OpenValue {
    pub(crate) field: FieldValue,
    /// None for a color alone.
    keys: Vec<LifeKey>,
    selected: usize,
    picked: PickedColor,
    /// The color as it was when it was opened.
    before: Option<Vec4>,
}

impl OpenValue {
    pub fn new(field: FieldValue) -> Self {
        let mut open = Self {
            field: field.clone(),
            keys: Vec::new(),
            selected: 0,
            picked: PickedColor::default(),
            before: None,
        };
        open.show(field, None);
        open
    }

    /// Takes over what the field holds now. The light of a color alone does not tell which hex and brightness made it,
    /// so `chosen` is how the person last picked this one.
    pub fn show(&mut self, field: FieldValue, chosen: Option<PickedColor>) {
        let key_count = self.keys.len();
        self.keys = match field.shape {
            ValueShape::LifeKeys => read_life_keys(&field.current),
            ValueShape::Plain => Vec::new(),
        };
        self.field = field;
        if self.keys.len() != key_count {
            // An undo or an agent took a key away or added one, so the color from before may be another key's.
            self.before = None;
        }
        self.selected = self.selected.min(self.keys.len().saturating_sub(1));
        if self.field.is_color() {
            let color = self.color();
            self.picked = chosen.unwrap_or(self.picked).pick_linear(color);
            self.before.get_or_insert(color);
        }
    }

    pub(crate) fn keys(&self) -> &[LifeKey] {
        &self.keys
    }
    pub(crate) fn selected(&self) -> usize {
        self.selected
    }
    pub(crate) fn picked(&self) -> PickedColor {
        self.picked
    }
    pub(crate) fn before(&self) -> Vec4 {
        self.before.unwrap_or_else(|| self.color())
    }
    fn color_json(&self) -> &Json {
        self.keys
            .get(self.selected)
            .map_or(&self.field.current, |key| &key.value)
    }
    pub(crate) fn has_alpha(&self) -> bool {
        self.color_json().elements().len() == 4
    }
    pub(crate) fn color(&self) -> Vec4 {
        read_color(self.color_json())
    }

    pub(crate) fn select_key(&mut self, place: usize) {
        if place != self.selected {
            self.selected = place;
            self.before = None;
        }
    }
    /// The value with a new key at this time, which is then the selected one. What it holds is what the value was there.
    pub(crate) fn add_key(&mut self, life: f64) -> ValueEdit {
        if self.keys.len() >= MOST_KEYS {
            return ValueEdit::refused(ValueNotice::MostKeys(MOST_KEYS));
        }
        let value = if self.field.is_color() {
            write_color(color_at(&self.keys, life), true)
        } else {
            Json::from(number_at(&self.keys, life))
        };
        let place = self.keys.partition_point(|key| key.life <= life);
        self.keys.insert(
            place,
            LifeKey {
                life: round_life(life),
                value,
            },
        );
        self.selected = place;
        self.before = None;
        ValueEdit::to(write_life_keys(&self.keys))
    }
    /// A key that is there when a new one at this time has no room beside it.
    pub(crate) fn find_key_beside(&self, life: f64) -> Option<usize> {
        let is_beside = |key: &LifeKey| (key.life - life).abs() < 2.0 * SMALLEST_LIFE_GAP;
        self.keys.iter().position(is_beside)
    }

    /// The keys keep their order, and one alone is a value without a time.
    fn limit_life(&self, life: f64) -> f64 {
        let before = self
            .selected
            .checked_sub(1)
            .map(|place| self.keys[place].life);
        let after = self.keys.get(self.selected + 1).map(|key| key.life);
        let low = before.map_or(0.0, |before| before + SMALLEST_LIFE_GAP);
        let high = match after {
            Some(after) => after - SMALLEST_LIFE_GAP,
            None if self.keys.len() == 1 => 0.0,
            None => 1.0,
        };
        life.min(round_life(high)).max(round_life(low))
    }
    /// The value with the selected key there.
    pub(crate) fn move_key(&self, life: f64, value: Json) -> Json {
        let mut keys = self.keys.clone();
        keys[self.selected] = LifeKey {
            life: self.limit_life(life),
            value,
        };
        write_life_keys(&keys)
    }
    pub(crate) fn selected_key(&self) -> Option<&LifeKey> {
        self.keys.get(self.selected)
    }

    /// The value with this color.
    pub(crate) fn change_color(&mut self, color: PickedColor) -> Json {
        let most = self
            .field
            .field
            .maximum
            .map_or(f32::MAX, |most| most as f32);
        self.picked = PickedColor {
            brightness: color.brightness.max(1.0).min(most),
            ..color
        };
        self.write_linear(self.picked.to_linear())
    }
    fn write_linear(&self, linear: Vec4) -> Json {
        let written = write_color(linear, self.has_alpha());
        match self.selected_key() {
            Some(key) => self.move_key(key.life, written),
            None => written,
        }
    }

    /// What one of the panel's fields and buttons asks for.
    pub fn read_edit(&mut self, asked: &UiRequestedAction) -> ValueEdit {
        match asked.action.text() {
            "editor.value_remove_key" if self.keys.len() > 1 => {
                let mut fewer = self.keys.clone();
                fewer.remove(self.selected);
                self.select_key(self.selected.saturating_sub(1));
                ValueEdit::to(write_life_keys(&fewer))
            }
            "editor.value_restore" => {
                let before = self.before();
                self.picked = self.picked.pick_linear(before);
                ValueEdit::to(self.write_linear(before))
            }
            _ if !asked.value.ends_text_edit() => ValueEdit::default(),
            "editor.value_hex" => self.read_hex(&asked.text),
            name => match parse_number(&asked.text) {
                Some(number) => self.read_number(name, number),
                None => ValueEdit::refused(ValueNotice::NotANumber),
            },
        }
    }
    fn read_hex(&mut self, text: &str) -> ValueEdit {
        let Some(named) = self.picked.read_hex_text(text) else {
            return ValueEdit::refused(ValueNotice::NotAColor);
        };
        // Leaving the field as it was must not round the color to the text's digits.
        if named.to_hex_text(true) == self.picked.to_hex_text(true) {
            return ValueEdit::default();
        }
        ValueEdit::to(self.change_color(named))
    }
    fn read_number(&mut self, name: &str, number: f64) -> ValueEdit {
        let limited = |changed: Json, taken: f64| ValueEdit {
            changed: Some(changed),
            notice: if number > taken {
                Some(ValueNotice::AtMost(taken))
            } else if number < taken {
                Some(ValueNotice::AtLeast(taken))
            } else {
                None
            },
        };
        if name == "editor.value_brightness" {
            if number == self.shown_brightness() {
                return ValueEdit::default();
            }
            let color = PickedColor {
                brightness: number as f32,
                ..self.picked
            };
            let changed = self.change_color(color);
            if self.picked.brightness == color.brightness {
                return ValueEdit::to(changed);
            }
            return limited(changed, f64::from(self.picked.brightness));
        }
        let Some(key) = self.selected_key() else {
            return ValueEdit::default();
        };
        if name == "editor.value_life" {
            limited(
                self.move_key(number, key.value.clone()),
                self.limit_life(number),
            )
        } else {
            ValueEdit::to(self.move_key(key.life, Json::from(number)))
        }
    }
    pub(crate) fn shown_brightness(&self) -> f64 {
        round_to(f64::from(self.picked.brightness), 1000.0)
    }
}
