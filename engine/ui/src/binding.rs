//! What the bindings of a node name: a field of the game, and the field of the node that shows it.

use std::sync::LazyLock;

use plana_core::bail;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::{FieldFilter, FieldKind, FieldValue};
use plana_core::string_id::StringId;

use crate::bound_field::{BOUND_FIELDS, BoundField};

/// The item of the list row that a node is in.
pub static LIST_ITEM: LazyLock<StringId> = LazyLock::new(|| StringId::new("item"));

/// "BagViewModel.weight", "item" or "item.field".
#[derive(Clone, Debug, Default, PartialEq, Eq, Hash)]
pub struct UiBindSource {
    /// The ViewModel, or the resource of an Editor panel.
    pub owner: StringId,
    /// Empty for the whole item.
    pub field: String,
}

impl UiBindSource {
    pub fn is_item(&self) -> bool {
        self.owner == *LIST_ITEM
    }
}

impl std::fmt::Display for UiBindSource {
    fn fmt(&self, formatter: &mut std::fmt::Formatter) -> std::fmt::Result {
        formatter.write_str(self.owner.text())?;
        if !self.field.is_empty() {
            write!(formatter, ".{}", self.field)?;
        }
        Ok(())
    }
}

impl FieldValue for UiBindSource {
    const KIND: FieldKind = FieldKind::String;
    fn to_json(&self, _: FieldFilter) -> Json {
        Json::from(self.to_string())
    }
    fn from_json(value: &Json, _: FieldFilter) -> Result<Self> {
        let Some(text) = value.as_str() else {
            bail!(r#"expected a source such as "BagViewModel.weight" or "item.name""#);
        };
        let (owner, field) = match text.split_once('.') {
            Some((owner, field)) => (owner, Some(field)),
            None => (text, None),
        };
        let is_known_form = match field {
            Some(field) => !owner.is_empty() && !field.is_empty() && !field.contains('.'),
            None => owner == LIST_ITEM.text(),
        };
        if !is_known_form {
            bail!(r#"'{text}' is not a source: "BagViewModel.weight", "item" or "item.field""#);
        }
        Ok(Self {
            owner: StringId::new(owner),
            field: field.unwrap_or_default().to_owned(),
        })
    }
}

/// What a binding writes.
#[derive(Clone, Debug)]
pub enum UiBindTarget {
    /// The value of a {name} place in the text.
    TextArg(String),
    Field(&'static BoundField),
}

const TEXT_ARG_PREFIX: &str = "Text.args.";

impl std::fmt::Display for UiBindTarget {
    fn fmt(&self, formatter: &mut std::fmt::Formatter) -> std::fmt::Result {
        match self {
            Self::TextArg(name) => write!(formatter, "{TEXT_ARG_PREFIX}{name}"),
            Self::Field(field) => write!(formatter, "{}.{}", field.component, field.key),
        }
    }
}

impl std::str::FromStr for UiBindTarget {
    type Err = plana_core::error::Error;
    fn from_str(text: &str) -> Result<Self> {
        if let Some(name) = text.strip_prefix(TEXT_ARG_PREFIX)
            && !name.is_empty()
        {
            return Ok(Self::TextArg(name.to_owned()));
        }
        let mut targets = BOUND_FIELDS.iter().map(Self::Field);
        if let Some(target) = targets.find(|target| target.to_string() == text) {
            return Ok(target);
        }
        let names: Vec<_> = BOUND_FIELDS
            .iter()
            .map(|field| Self::Field(field).to_string())
            .collect();
        bail!(
            "'{text}' is not a target: {TEXT_ARG_PREFIX}<name>, {}",
            names.join(", ")
        )
    }
}

#[derive(Clone, Debug)]
pub struct UiBinding {
    pub to: UiBindTarget,
    pub from: UiBindSource,
}

impl FieldValue for UiBinding {
    const KIND: FieldKind = FieldKind::Object;
    fn to_json(&self, filter: FieldFilter) -> Json {
        json_object! { "to": self.to.to_string(), "from": self.from.to_json(filter) }
    }
    fn from_json(value: &Json, filter: FieldFilter) -> Result<Self> {
        let (Some(to), true, 2) = (
            value["to"].as_str(),
            value.contains("from"),
            value.members().len(),
        ) else {
            bail!(r#"expected {{"to": "Text.args.ammo", "from": "AmmoViewModel.current"}}"#);
        };
        Ok(Self {
            to: to.parse()?,
            from: UiBindSource::from_json(&value["from"], filter)?,
        })
    }
}
