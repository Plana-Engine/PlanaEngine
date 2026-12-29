//! The Model of a chest of drawers. A thing is dragged from one drawer to another; two things change places.

use plana_core::string_id::StringId;
use plana_gameplay::game::GameTypes;
use plana_world::query::Query;
use plana_world::{Component, Reflect};

/// UI showcase: a thing in a drawer
#[derive(Clone, Debug, Reflect, Component)]
pub struct StoredItem {
    /// From 0, along the rows
    pub drawer: u32,
    /// Its texts are the keys item.<Kind> and item.<Kind>.note
    pub kind: StringId,
    #[field(default = 1)]
    pub count: u32,
}

/// UI showcase: the chest
#[derive(Clone, Debug, Reflect, Component)]
pub struct Storage {
    #[field(default = 1)]
    pub drawers: u32,
}

pub(super) fn swap_drawers(items: &mut Query<&mut StoredItem>, from: u32, to: u32) {
    for item in items {
        if item.drawer == from {
            item.drawer = to;
        } else if item.drawer == to {
            item.drawer = from;
        }
    }
}

/// Puts everything into the first drawers, by name.
pub(super) fn sort_drawers(items: &mut Query<&mut StoredItem>) {
    let mut items: Vec<_> = items.iter_mut().collect();
    items.sort_by_key(|item| (item.kind.text(), item.drawer));
    for (drawer, item) in (0..).zip(items) {
        item.drawer = drawer;
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<StoredItem>();
    types.component::<Storage>();
}
