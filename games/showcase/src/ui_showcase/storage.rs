//! A chest of drawers. A thing is dragged from one drawer to another; two things change places.

use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::UiActionMessage;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::{Messages, ResMut};
use plana_world::{Component, Reflect};

const DROP_IN_DRAWER: &str = "ui_showcase.drop_in_drawer";
const PICK_DRAWER: &str = "ui_showcase.pick_drawer";
const SORT_DRAWERS: &str = "ui_showcase.sort_drawers";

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
    pub selected: u32,
}

/// What the screens bind.
pub mod shown {
    use plana_world::{Reflect, Resource};

    /// UI showcase: a drawer, as the screen shows it
    #[derive(Clone, Debug, PartialEq, Reflect)]
    pub struct DrawerItem {
        /// What a drag from it carries: its index
        pub payload: String,
        pub picture: String,
        pub count: u32,
        pub filled: bool,
        pub several: bool,
        pub selected: bool,
    }

    /// UI showcase: the chest as its screen shows it
    #[derive(Clone, Debug, PartialEq, Reflect, Resource)]
    #[resource(on_scene_load = Reset)]
    pub struct Storage {
        #[field(transient, read_only)]
        pub drawers: Vec<DrawerItem>,
        #[field(transient, read_only)]
        pub name_key: String,
        #[field(transient, read_only)]
        pub note_key: String,
        #[field(transient, read_only)]
        pub picture: String,
        #[field(transient, read_only)]
        pub used: u32,
        #[field(transient, read_only)]
        pub moves: u32,
    }
}

fn swap_drawers(items: &mut Query<&mut StoredItem>, from: u32, to: u32) {
    for item in items {
        if item.drawer == from {
            item.drawer = to;
        } else if item.drawer == to {
            item.drawer = from;
        }
    }
}

/// Puts everything into the first drawers, by name.
fn sort_drawers(items: &mut Query<&mut StoredItem>) {
    let mut items: Vec<_> = items.iter_mut().collect();
    items.sort_by_key(|item| (item.kind.text(), item.drawer));
    for (drawer, item) in (0..).zip(items) {
        item.drawer = drawer;
    }
}

fn update_storage(
    actions: Messages<UiActionMessage>,
    mut chests: Query<&mut Storage>,
    mut items: Query<&mut StoredItem>,
    mut shown: ResMut<shown::Storage>,
) {
    let Some(chest) = chests.first_mut() else {
        return;
    };
    let is_drawer = |&drawer: &u32| drawer < chest.drawers;
    for message in actions.iter() {
        let item = message.row.map(|row| row.item);
        match (message.action.text(), item.filter(is_drawer)) {
            (SORT_DRAWERS, _) => {
                sort_drawers(&mut items);
                shown.moves += 1;
            }
            (PICK_DRAWER, Some(drawer)) => chest.selected = drawer,
            (DROP_IN_DRAWER, Some(to)) => {
                if let Some(from) = message.text.parse().ok().filter(is_drawer) {
                    swap_drawers(&mut items, from, to);
                    chest.selected = to;
                    shown.moves += 1;
                }
            }
            _ => {}
        }
    }

    shown.drawers = (0..chest.drawers)
        .map(|drawer| shown::DrawerItem {
            payload: drawer.to_string(),
            selected: drawer == chest.selected,
            ..shown::DrawerItem::default()
        })
        .collect();
    shown.used = 0;
    shown.name_key = "storage.empty".into();
    shown.note_key = "storage.empty.note".into();
    shown.picture.clear();
    for item in &items {
        let shown = &mut *shown;
        let Some(drawer) = shown.drawers.get_mut(item.drawer as usize) else {
            continue;
        };
        drawer.picture = format!("game://ui/ui_showcase/items/{}.png", item.kind);
        drawer.count = item.count;
        drawer.filled = true;
        drawer.several = item.count > 1;
        shown.used += 1;
        if drawer.selected {
            shown.name_key = format!("item.{}", item.kind);
            shown.note_key = format!("item.{}.note", item.kind);
            shown.picture.clone_from(&drawer.picture);
        }
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<StoredItem>();
    types.component::<Storage>();
    types.resource::<shown::Storage>();
    for action in [DROP_IN_DRAWER, PICK_DRAWER, SORT_DRAWERS] {
        types.ui_action(action);
    }
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::Gameplay, update_storage);
}
