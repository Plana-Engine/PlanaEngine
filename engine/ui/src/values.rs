//! Values that fields of UI components hold, and how a file writes them.

use std::collections::BTreeMap;

use plana_core::bail;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::reflect::{FieldFilter, FieldKind, FieldValue};

/// "auto", "12px" or "50%".
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub enum UiLength {
    #[default]
    Auto,
    Px(f32),
    Percent(f32),
}

impl FieldValue for UiLength {
    const KIND: FieldKind = FieldKind::String;
    fn to_json(&self, _: FieldFilter) -> Json {
        match self {
            Self::Auto => Json::from("auto"),
            Self::Px(pixels) => Json::from(format!("{pixels}px")),
            Self::Percent(share) => Json::from(format!("{share}%")),
        }
    }
    fn from_json(value: &Json, _: FieldFilter) -> Result<Self> {
        const EXPECTED: &str =
            r#"expected "auto", a length in pixels ("12px") or a percentage ("50%")"#;
        let Some(text) = value.as_str() else {
            bail!("{EXPECTED}");
        };
        let number = |text: &str| text.parse().ok().filter(|number: &f32| number.is_finite());
        let parsed = if text == "auto" {
            Some(Self::Auto)
        } else if let Some(pixels) = text.strip_suffix("px") {
            number(pixels).map(Self::Px)
        } else {
            text.strip_suffix('%').and_then(number).map(Self::Percent)
        };
        let Some(parsed) = parsed else {
            bail!("{EXPECTED}, got \"{text}\"");
        };
        Ok(parsed)
    }
}

/// Values of the {name} places in a text, by name.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct UiTextArgs(pub BTreeMap<String, Json>);

impl UiTextArgs {
    pub fn set(&mut self, name: &str, value: impl Into<Json>) {
        self.0.insert(name.to_owned(), value.into());
    }
    pub fn format_value(value: &Json) -> String {
        match value {
            Json::String(text) => text.clone(),
            Json::Bool(flag) => flag.to_string(),
            Json::Integer(whole) => whole.to_string(),
            Json::Unsigned(whole) => whole.to_string(),
            _ => value.as_f64().unwrap_or(0.0).to_string(),
        }
    }
}

impl FieldValue for UiTextArgs {
    const KIND: FieldKind = FieldKind::Object;
    fn to_json(&self, _: FieldFilter) -> Json {
        Json::Object(self.0.clone())
    }
    fn from_json(value: &Json, _: FieldFilter) -> Result<Self> {
        let Json::Object(values) = value else {
            bail!(r#"expected an object of named values, such as {{"Ammo": 12}}"#);
        };
        for (name, argument) in values {
            if !argument.is_string() && !argument.is_number() && argument.as_bool().is_none() {
                bail!("argument '{name}': expected a string, number or boolean");
            }
        }
        Ok(Self(values.clone()))
    }
}
