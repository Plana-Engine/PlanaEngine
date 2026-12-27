//! Numbers as a person reads, types and drags them.

use plana_core::json::Json;
use plana_core::reflect::{FieldInfo, FieldKind};

use crate::names::space_words;

pub fn show_number(value: &Json) -> String {
    if value.as_i64().is_some() || value.as_u64().is_some() {
        value.to_compact_text()
    } else {
        let number = value.as_f64().unwrap_or(0.0);
        shorten(number.to_string(), number)
    }
}

/// A field is as wide as this many characters; a longer number would lose its end.
fn shorten(exact: String, number: f64) -> String {
    const FIELD_CHARACTERS: usize = 10;
    let size = number.abs();
    let without_zeros = |text: &str| text.trim_end_matches('0').trim_end_matches('.').to_owned();
    if exact.len() <= FIELD_CHARACTERS {
        exact
    } else if size >= 1e15 {
        format!("{number:e}")
    } else if (0.0001..1e15).contains(&size) {
        // Six decimals are three digits of the smallest of these.
        without_zeros(&format!("{number:.6}"))
    } else {
        let written = format!("{number:.2e}");
        let (digits, exponent) = written.split_once('e').unwrap_or((&written, "0"));
        format!("{}e{exponent}", without_zeros(digits))
    }
}

/// `number` to a multiple of 1 / `per_unit`, such as 0.123 for 1000: a pointer cannot aim finer, and saved numbers stay
/// short.
pub(crate) fn round_to(number: f64, per_unit: f64) -> f64 {
    (number * per_unit).round() / per_unit
}
pub(crate) fn keep_three_digits(number: f64) -> f64 {
    if number == 0.0 || !number.is_finite() {
        return 0.0;
    }
    let unit = 10_f64.powf(number.abs().log10().floor() - 2.0);
    if unit < 1.0 {
        // By a whole number, which keeps 0.3 from becoming 0.30000000000000004.
        round_to(number, (1.0 / unit).round())
    } else {
        (number / unit).round() * unit
    }
}

pub fn parse_number(text: &str) -> Option<f64> {
    let number: f64 = text.trim_matches(' ').parse().ok()?;
    number.is_finite().then_some(number)
}

/// Unit words of field names and their signs.
const UNITS: [(&str, &str); 18] = [
    ("M", "m"),
    ("Mm", "mm"),
    ("Sec", "s"),
    ("Ms", "ms"),
    ("Hz", "Hz"),
    ("Deg", "°"),
    ("Rad", "rad"),
    ("Mps", "m/s"),
    ("Mps2", "m/s²"),
    ("Kg", "kg"),
    ("Nm", "N·m"),
    ("Lux", "lux"),
    ("Lm", "lm"),
    ("Nits", "nits"),
    ("Ev", "EV"),
    ("Db", "dB"),
    ("Pixels", "px"),
    ("Percent", "%"),
];

/// The words before a unit at the end of the name, and the unit's sign.
fn take_unit(spaced: &str) -> Option<(&str, &'static str)> {
    let (before, word) = spaced.rsplit_once(' ')?;
    let (_, sign) = UNITS.iter().find(|(unit, _)| *unit == word)?;
    Some((before, sign))
}

/// A number's name as people read it, and the unit its last words give: "Base Height" in "m" for "BaseHeightM", and
/// "Turn" in "°/s" for "TurnDegPerSec".
pub fn split_unit(field_name: &str) -> (String, String) {
    let spaced = space_words(field_name);
    let Some((name, sign)) = take_unit(&spaced) else {
        return (spaced, String::new());
    };
    let Some(upper) = name.strip_suffix(" Per") else {
        return (name.to_owned(), sign.to_owned());
    };
    let (name, upper) = take_unit(upper).unwrap_or((upper, "1"));
    (name.to_owned(), format!("{upper}/{sign}"))
}

pub(crate) fn is_whole(kind: FieldKind) -> bool {
    use FieldKind as K;
    matches!(kind, K::I32 | K::U32 | K::I64 | K::U64)
}
pub(crate) fn is_number(kind: FieldKind) -> bool {
    is_whole(kind) || matches!(kind, FieldKind::F32 | FieldKind::F64)
}
/// How many numbers the field's row shows side by side; 0 for a field that is no vector.
pub(crate) fn vector_size(kind: FieldKind) -> usize {
    use FieldKind as K;
    match kind {
        K::Vec2 => 2,
        K::Vec3 | K::Quat | K::WorldPosition => 3,
        K::Vec4 => 4,
        _ => 0,
    }
}
fn is_angle(field: &FieldInfo) -> bool {
    field.kind == FieldKind::Quat || field.key.ends_with("Deg")
}
/// How much the Up and Down keys change a number.
pub(crate) fn key_step(field: &FieldInfo) -> f64 {
    if is_whole(field.kind) || is_angle(field) {
        1.0
    } else {
        0.1
    }
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub(crate) struct Limits {
    pub low: f64,
    pub high: f64,
}

/// What a number of the field's kind can hold, within the field's own limits.
pub(crate) fn typed_limits(field: &FieldInfo) -> Limits {
    let (low, high) = match field.kind {
        FieldKind::I32 => (f64::from(i32::MIN), f64::from(i32::MAX)),
        FieldKind::U32 => (0.0, f64::from(u32::MAX)),
        // The largest f64 below 2^63; the one below 2^64 follows.
        FieldKind::I64 => (-9_223_372_036_854_774_784.0, 9_223_372_036_854_774_784.0),
        FieldKind::U64 => (0.0, 18_446_744_073_709_549_568.0),
        FieldKind::F32 => (f64::from(f32::MIN), f64::from(f32::MAX)),
        _ => (f64::MIN, f64::MAX),
    };
    Limits {
        low: field.minimum.map_or(low, |minimum| minimum.max(low)),
        high: field.maximum.map_or(high, |maximum| maximum.min(high)),
    }
}

/// The number as the field's kind holds it: whole kinds round, and a number outside the field's limits is refused.
pub(crate) fn number_value(field: &FieldInfo, number: f64) -> Option<Json> {
    let number = if is_whole(field.kind) {
        number.round()
    } else {
        number
    };
    let limits = typed_limits(field);
    if !(limits.low..=limits.high).contains(&number) {
        return None;
    }
    Some(match field.kind {
        FieldKind::U32 | FieldKind::U64 => Json::from(number as u64),
        FieldKind::I32 | FieldKind::I64 => Json::from(number as i64),
        _ => Json::from(number),
    })
}

/// What a number's slider spans: the values people usually pick, or else the field's limits when it has both.
pub(crate) fn slider_limits(field: &FieldInfo) -> Option<Limits> {
    let (low, high) = field.slider.or(field.minimum.zip(field.maximum))?;
    (high > low).then_some(Limits { low, high })
}

impl Limits {
    pub fn fraction_of(self, number: f64) -> f32 {
        ((number - self.low) / (self.high - self.low)).clamp(0.0, 1.0) as f32
    }
    /// Rounded to about a thousandth of the span, so that a drag writes 0.732 and not every digit of the pointer's
    /// place.
    pub fn number_at(self, fraction: f32) -> f64 {
        let span = self.high - self.low;
        let number = self.low + f64::from(fraction) * span;
        let digits = 3.0 - span.log10().ceil();
        // Dividing by a whole number keeps 0.3 from becoming 0.30000000000000004.
        let rounded = if digits >= 0.0 {
            let per_unit = 10_f64.powf(digits).round();
            (number * per_unit).round() / per_unit
        } else {
            let unit = 10_f64.powf(-digits).round();
            (number / unit).round() * unit
        };
        rounded.clamp(self.low, self.high)
    }
}

/// The number after a drag of a slider without ends by this part of its length: half its length multiplies by four, or
/// adds one to a zero.
pub(crate) fn scale_number(field: &FieldInfo, start: &Json, moved: f32) -> Option<Json> {
    if moved == 0.0 {
        return Some(start.clone());
    }
    let (start, moved) = (start.as_f64()?, f64::from(moved));
    let scaled = if start == 0.0 {
        moved * 2.0
    } else {
        start * 16.0_f64.powf(moved)
    };
    let limits = typed_limits(field);
    number_value(
        field,
        keep_three_digits(scaled).clamp(limits.low, limits.high),
    )
}

/// The number after a drag of its name from where it was `start`. The row's slider is 200 pixels long, so that a pixel
/// is half a degree, or a hundredth of the number.
pub(crate) fn drag_number(field: &FieldInfo, start: f64, slider: f32) -> f64 {
    let moved = f64::from(slider) - 0.5;
    if moved == 0.0 {
        return start;
    }
    let per_drag = if is_angle(field) {
        100.0
    } else {
        2.0 * start.abs().max(1.0)
    };
    ((start + moved * per_drag) * 100.0).round() / 100.0
}
