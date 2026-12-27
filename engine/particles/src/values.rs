//! Values of an effect that differ from particle to particle or change over its life, and how a file writes them.

use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::math::Vec4;
use plana_core::reflect::{FieldFilter, FieldKind, FieldValue};
use plana_core::{bail, json_object};

/// The key of a `Range` in a file.
pub const RANDOM: &str = "Random";
pub const CURVE_MAX_KEYS: usize = 8;

/// A number, or a linear RGBA color.
pub trait ParticleValue: FieldValue + Copy + PartialEq + 'static {
    /// Multiplying by it changes nothing.
    const ONE: Self;
    /// The key of an `OverLife` in a file.
    const OVER_LIFE: &str;
    /// As messages describe a range and a key of an `OverLife`.
    const RANGE_SHAPE: &str;
    const KEY_SHAPE: &str;

    fn mix(self, to: Self, ratio: f32) -> Self;
    fn check_range(_min: Self, _max: Self) -> Result<()> {
        Ok(())
    }
}

impl ParticleValue for f32 {
    const ONE: Self = 1.0;
    const OVER_LIFE: &str = "OverLife";
    const RANGE_SHAPE: &str = "[min, max]";
    const KEY_SHAPE: &str = "number";

    fn mix(self, to: Self, ratio: f32) -> Self {
        self + (to - self) * ratio
    }
    fn check_range(min: Self, max: Self) -> Result<()> {
        if min > max {
            bail!("Random: Min is larger than Max");
        }
        Ok(())
    }
}

impl ParticleValue for Vec4 {
    const ONE: Self = Vec4::splat(1.0);
    const OVER_LIFE: &str = "Gradient";
    const RANGE_SHAPE: &str = "[color, color] of linear RGBA colors [r, g, b, a]";
    const KEY_SHAPE: &str = "linear [r, g, b, a]";

    fn mix(self, to: Self, ratio: f32) -> Self {
        self * (1.0 - ratio) + to * ratio
    }
}

/// Each particle takes a random value between the two. In a file: the value, or `{"Random": [min, max]}`.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct Range<T> {
    pub min: T,
    pub max: T,
}

impl<T: Copy> Range<T> {
    pub const fn constant(value: T) -> Self {
        Self {
            min: value,
            max: value,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct LifeKey<T> {
    pub life_fraction: f32,
    pub value: T,
}

/// A value that changes as a particle ages. In a file: the value, or `{"OverLife": [[life_fraction, value], ...]}`,
/// where colors say `Gradient`.
#[derive(Clone, Debug, PartialEq)]
pub struct OverLife<T> {
    pub keys: Vec<LifeKey<T>>,
}

impl<T> Default for OverLife<T> {
    fn default() -> Self {
        Self { keys: Vec::new() }
    }
}

impl<T: ParticleValue> OverLife<T> {
    /// From birth to death.
    pub fn ramp(from: T, to: T) -> Self {
        let key = |life_fraction, value| LifeKey {
            life_fraction,
            value,
        };
        Self {
            keys: vec![key(0.0, from), key(1.0, to)],
        }
    }

    pub fn evaluate(&self, life_fraction: f32) -> T {
        let next = self
            .keys
            .partition_point(|key| key.life_fraction < life_fraction);
        match (
            next.checked_sub(1).map(|at| self.keys[at]),
            self.keys.get(next),
        ) {
            (None, None) => T::ONE,
            (None, Some(first)) => first.value,
            (Some(last), None) => last.value,
            (Some(from), Some(to)) => {
                let passed = life_fraction - from.life_fraction;
                let ratio = passed / (to.life_fraction - from.life_fraction);
                from.value.mix(to.value, ratio)
            }
        }
    }
}

fn check_only_key(object: &Json, key: &str) -> Result<()> {
    if !object.contains(key) {
        bail!("'{key}' is required");
    }
    if object.members().len() != 1 {
        bail!("an object here holds only '{key}'");
    }
    Ok(())
}

/// The value itself, or an object with one list in it.
fn schema_of<T: FieldValue>(key: &str, list: Json) -> Json {
    let mut properties = Json::object();
    properties.set(key, list);
    let choices = vec![
        T::schema(),
        json_object! { "type": "object", "properties": properties },
    ];
    json_object! { "anyOf": choices }
}

impl<T: ParticleValue> FieldValue for Range<T> {
    const KIND: FieldKind = FieldKind::Object;
    const ELEMENT_KIND: FieldKind = T::KIND;
    fn to_json(&self, filter: FieldFilter) -> Json {
        if self.min == self.max {
            return self.min.to_json(filter);
        }
        json_object! { "Random": vec![self.min.to_json(filter), self.max.to_json(filter)] }
    }
    fn from_json(value: &Json, filter: FieldFilter) -> Result<Self> {
        if !value.is_object() {
            return T::from_json(value, filter).map(Self::constant);
        }
        check_only_key(value, "Random")?;
        let wrong_shape = || Error::invalid(format!("Random must be {}", T::RANGE_SHAPE));
        let [min, max] = value.get("Random").elements() else {
            return Err(wrong_shape());
        };
        let read = |bound| T::from_json(bound, filter).map_err(|_| wrong_shape());
        let (min, max) = (read(min)?, read(max)?);
        T::check_range(min, max)?;
        Ok(Self { min, max })
    }
    fn schema() -> Json {
        let bounds =
            json_object! { "type": "array", "items": T::schema(), "minItems": 2, "maxItems": 2 };
        schema_of::<T>("Random", bounds)
    }
}

impl<T: ParticleValue> FieldValue for OverLife<T> {
    const KIND: FieldKind = FieldKind::Object;
    const ELEMENT_KIND: FieldKind = T::KIND;
    fn to_json(&self, filter: FieldFilter) -> Json {
        if self.keys.len() < 2 {
            return self.evaluate(0.0).to_json(filter);
        }
        let keys = self
            .keys
            .iter()
            .map(|key| Json::Array(vec![key.life_fraction.into(), key.value.to_json(filter)]));
        let mut object = Json::object();
        object.set(T::OVER_LIFE, keys.collect::<Vec<_>>());
        object
    }
    fn from_json(value: &Json, filter: FieldFilter) -> Result<Self> {
        if !value.is_object() {
            let only = LifeKey {
                life_fraction: 0.0,
                value: T::from_json(value, filter)?,
            };
            return Ok(Self { keys: vec![only] });
        }
        let name = T::OVER_LIFE;
        check_only_key(value, name)?;
        let list = value.get(name).elements();
        if list.is_empty() || list.len() > CURVE_MAX_KEYS {
            bail!("{name} must be 1 to {CURVE_MAX_KEYS} keys [life_fraction, value]");
        }
        let mut keys: Vec<LifeKey<T>> = Vec::new();
        for (index, pair) in list.iter().enumerate() {
            let key = read_key(pair, filter).ok_or_else(|| {
                Error::invalid(format!("{name}[{index}] must be [life_fraction, value]"))
            })?;
            let rises = keys
                .last()
                .is_none_or(|last| key.life_fraction > last.life_fraction);
            if !rises || !(0.0..=1.0).contains(&key.life_fraction) {
                bail!("{name}[{index}]: life fractions must rise from 0 to 1");
            }
            keys.push(key);
        }
        Ok(Self { keys })
    }
    fn schema() -> Json {
        let keys = json_object! {
            "type": "array",
            "maxItems": CURVE_MAX_KEYS as u64,
            "description": format!("[[life_fraction 0 to 1, {}], ...]", T::KEY_SHAPE),
        };
        schema_of::<T>(T::OVER_LIFE, keys)
    }
}

fn read_key<T: ParticleValue>(pair: &Json, filter: FieldFilter) -> Option<LifeKey<T>> {
    let [life_fraction, value] = pair.elements() else {
        return None;
    };
    Some(LifeKey {
        life_fraction: life_fraction.as_f32()?,
        value: T::from_json(value, filter).ok()?,
    })
}
