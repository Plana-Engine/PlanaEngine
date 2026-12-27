//! The keys of a value that changes over a particle's life.

use plana_core::json::Json;
use plana_core::math::Vec4;

#[derive(Clone, Debug, PartialEq)]
pub struct LifeKey {
    /// 0 at the particle's birth, 1 at its end.
    pub life: f64,
    /// A number, or a linear color.
    pub value: Json,
}

/// What a graph of the keys shows from its bottom to its top.
#[derive(Clone, Copy, Debug, PartialEq)]
pub(crate) struct KeyRange {
    pub bottom: f32,
    pub top: f32,
}

/// A color without an alpha is opaque.
pub(crate) fn read_color(color: &Json) -> Vec4 {
    let channel = |place| color.at(place).as_f32();
    let or_dark = |place| channel(place).unwrap_or(0.0);
    Vec4::new(
        or_dark(0),
        or_dark(1),
        or_dark(2),
        channel(3).unwrap_or(1.0),
    )
}

pub fn read_life_keys(keys: &Json) -> Vec<LifeKey> {
    let read = |key: &Json| LifeKey {
        life: key.at(0).as_f64().unwrap_or(0.0),
        value: key.at(1).clone(),
    };
    keys.elements().iter().map(read).collect()
}
pub fn write_life_keys(keys: &[LifeKey]) -> Json {
    let write = |key: &LifeKey| Json::Array(vec![key.life.into(), key.value.clone()]);
    Json::Array(keys.iter().map(write).collect())
}

impl LifeKey {
    pub(crate) fn number(&self) -> f32 {
        self.value.as_f32().unwrap_or(0.0)
    }
    pub(crate) fn color(&self) -> Vec4 {
        read_color(&self.value)
    }
}

/// The place between two keys where the value of this time is, as the engine blends it. At least one key is there.
fn find_between(keys: &[LifeKey], life: f64) -> (&LifeKey, &LifeKey, f32) {
    let next = keys.partition_point(|key| key.life < life);
    let (Some(before), Some(after)) = (
        next.checked_sub(1).and_then(|at| keys.get(at)),
        keys.get(next),
    ) else {
        let end = &keys[next.min(keys.len() - 1)];
        return (end, end, 0.0);
    };
    let share = (life - before.life) / (after.life - before.life);
    (before, after, share as f32)
}
pub(crate) fn color_at(keys: &[LifeKey], life: f64) -> Vec4 {
    let (before, after, share) = find_between(keys, life);
    before.color() + (after.color() - before.color()) * share
}
pub(crate) fn number_at(keys: &[LifeKey], life: f64) -> f32 {
    let (before, after, share) = find_between(keys, life);
    before.number() + (after.number() - before.number()) * share
}

/// A round number with some room to drag above `largest`.
fn round_up(largest: f32) -> f32 {
    let wanted = largest * 1.1;
    let unit = 10_f32.powf(wanted.log10().floor());
    let steps = [1.0, 1.5, 2.0, 3.0, 5.0, 7.5];
    let step = steps.into_iter().find(|step| wanted <= unit * step);
    unit * step.unwrap_or(10.0)
}

impl KeyRange {
    pub fn of(keys: &[LifeKey]) -> Self {
        let numbers = keys.iter().map(LifeKey::number);
        let highest = numbers.clone().fold(0.0, f32::max);
        let lowest = numbers.fold(0.0, f32::min);
        let bottom = if lowest < 0.0 {
            -round_up(-lowest)
        } else {
            0.0
        };
        let top = if highest > 0.0 {
            round_up(highest)
        } else if bottom < 0.0 {
            0.0
        } else {
            1.0
        };
        Self { bottom, top }
    }
    /// 0 at the bottom, 1 at the top.
    pub fn height_of(self, number: f32) -> f32 {
        (number - self.bottom) / (self.top - self.bottom)
    }
    pub fn number_at(self, height: f32) -> f32 {
        self.bottom + (self.top - self.bottom) * height
    }
}
