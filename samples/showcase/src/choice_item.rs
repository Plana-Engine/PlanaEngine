//! A row of a list from which the player picks one.

use plana_world::Reflect;

/// Showcase: something to pick
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct ChoiceItem {
    pub name_key: String,
    pub current: bool,
}

/// The rows for these keys of the string table.
pub fn choice_items(name_keys: impl Iterator<Item = String>, current: u32) -> Vec<ChoiceItem> {
    let rows = (0..).zip(name_keys).map(|(index, name_key)| ChoiceItem {
        name_key,
        current: index == current,
    });
    rows.collect()
}
