//! Naming what differs between two states of the simulation, which their hashes only say.

use std::fmt;

use plana_core::json::Json;
use plana_core::json_object;

/// One field that two plays ended with differently.
#[derive(Clone, Debug, PartialEq)]
pub struct StateDifference {
    /// Name and Uuid; `None` for a resource of the game.
    pub entity: Option<(String, String)>,
    /// The component or resource and the field in it, as `Transform.position[0]`; empty for the whole entity.
    pub field: String,
    /// `None` where the play did not have it; for a whole entity the names of its components.
    pub recorded: Option<Json>,
    pub replayed: Option<Json>,
}

impl StateDifference {
    pub(super) fn to_json(&self) -> Json {
        let value = |value: &Option<Json>| value.clone().unwrap_or(Json::Null);
        let mut json = json_object! {
            "field": &*self.field, "recorded": value(&self.recorded), "replayed": value(&self.replayed),
        };
        if let Some((name, uuid)) = &self.entity {
            json.set("entity", name.as_str());
            json.set("uuid", uuid.as_str());
        }
        json
    }
}

impl fmt::Display for StateDifference {
    fn fmt(&self, out: &mut fmt::Formatter) -> fmt::Result {
        if let Some((name, uuid)) = &self.entity {
            write!(out, "entity '{name}' ({uuid})")?;
        }
        if self.entity.is_some() && !self.field.is_empty() {
            write!(out, " ")?;
        }
        write!(out, "{}", self.field)?;
        let text = |value: &Option<Json>| match value {
            None => "nothing".to_owned(),
            Some(value) if value.is_object() => "there".to_owned(),
            Some(value) => value.to_compact_text(),
        };
        let (recorded, replayed) = (text(&self.recorded), text(&self.replayed));
        write!(out, ": recorded {recorded}, replayed {replayed}")
    }
}

/// Of two states of `Runtime::simulation_state`: how many fields differ, and the first `most` of them. Entities that
/// only one play has come first, since the others often differ because of them.
pub fn find_state_differences(
    recorded: &Json,
    replayed: &Json,
    most: usize,
) -> (usize, Vec<StateDifference>) {
    let mut found = Vec::new();
    let mut in_both = Vec::new();
    let (before, after) = (&recorded["entities"], &replayed["entities"]);
    for (uuid, entity) in keys_of_both(before, after) {
        let owner = (entity.str_or("name", "").to_owned(), uuid.clone());
        let (left, right) = (before.get(uuid), after.get(uuid));
        if let (Some(left), Some(right)) = (left, right) {
            in_both.push((owner, left, right));
        } else {
            found.push(StateDifference {
                entity: Some(owner),
                field: String::new(),
                recorded: left.map(component_names),
                replayed: right.map(component_names),
            });
        }
    }
    for (owner, left, right) in in_both {
        let start = found.len();
        for (key, field) in [("pose_hash", "pose_hash"), ("components", "")] {
            compare(field, left.get(key), right.get(key), &mut found);
        }
        for difference in &mut found[start..] {
            difference.entity = Some(owner.clone());
        }
    }
    let resources = "resources";
    compare(
        "",
        recorded.get(resources),
        replayed.get(resources),
        &mut found,
    );
    let count = found.len();
    found.truncate(most);
    (count, found)
}

fn component_names(entity: &Json) -> Json {
    let names = entity["components"].members().keys();
    names.map(String::as_str).collect::<Vec<_>>().into()
}

fn keys_of_both<'a>(
    left: &'a Json,
    right: &'a Json,
) -> impl Iterator<Item = (&'a String, &'a Json)> {
    let only_right = right.members().iter();
    let only_right = only_right.filter(|(key, _)| !left.contains(key));
    left.members().iter().chain(only_right)
}

/// Leaves the entity of what it finds unset.
fn compare(
    field: &str,
    recorded: Option<&Json>,
    replayed: Option<&Json>,
    found: &mut Vec<StateDifference>,
) {
    if let (Some(left), Some(right)) = (recorded, replayed) {
        if left.is_object() && right.is_object() {
            for (key, _) in keys_of_both(left, right) {
                let inner = if field.is_empty() {
                    key.clone()
                } else {
                    format!("{field}.{key}")
                };
                compare(&inner, left.get(key), right.get(key), found);
            }
            return;
        }
        let (items, others) = (left.elements(), right.elements());
        if left.is_array() && right.is_array() && items.len() == others.len() {
            for (index, (left, right)) in items.iter().zip(others).enumerate() {
                compare(&format!("{field}[{index}]"), Some(left), Some(right), found);
            }
            return;
        }
        // A number read from a file is another type than the one written.
        if left.to_compact_text() == right.to_compact_text() {
            return;
        }
    } else if recorded.is_none() && replayed.is_none() {
        return;
    }
    found.push(StateDifference {
        entity: None,
        field: field.to_owned(),
        recorded: recorded.cloned(),
        replayed: replayed.cloned(),
    });
}
