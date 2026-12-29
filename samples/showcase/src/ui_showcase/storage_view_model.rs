//! The ViewModel of the chest: which drawer is selected, what clicks and drags do, and the values that are shown. The
//! Model is `storage`.

use plana_core::ui_control::UiRowPlace;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{Actions, UiActions};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::{Res, ResMut};
use plana_world::{Reflect, Resource, ViewModel};

use super::item_picture;
use super::storage::{Storage, StoredItem, sort_drawers, swap_drawers};

/// UI showcase: the drawer that the player looks at
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct StorageSelection {
    #[field(default = 1, transient, read_only)]
    pub drawer: u32,
}

/// What the player does with the chest.
#[derive(Clone, Debug, UiActions)]
pub enum StorageAction {
    Sort,
    PickDrawer(UiRowPlace),
    /// A drag carries the index of the drawer that it comes from.
    DropInDrawer(String, UiRowPlace),
}

fn use_storage(
    actions: Actions<StorageAction>,
    chests: Query<&Storage>,
    mut items: Query<&mut StoredItem>,
    mut selection: ResMut<StorageSelection>,
) {
    let Some(chest) = chests.first() else {
        return;
    };
    let is_drawer = |&drawer: &u32| drawer < chest.drawers;
    for action in actions.iter() {
        match action {
            StorageAction::Sort => sort_drawers(&mut items),
            StorageAction::PickDrawer(row) if is_drawer(&row.item) => selection.drawer = row.item,
            StorageAction::DropInDrawer(from, row) if is_drawer(&row.item) => {
                if let Some(from) = from.parse().ok().filter(is_drawer) {
                    swap_drawers(&mut items, from, row.item);
                    selection.drawer = row.item;
                }
            }
            _ => {}
        }
    }
}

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

/// UI showcase: the drawers of the chest
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct StorageViewModel {
    pub drawers: Vec<DrawerItem>,
    pub used: u32,
}

/// UI showcase: what is in the selected drawer
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct StoredItemViewModel {
    pub name_key: String,
    pub note_key: String,
    pub picture: String,
}

fn storage_view_model(
    chests: Query<&Storage>,
    items: Query<&StoredItem>,
    selection: Res<StorageSelection>,
) -> StorageViewModel {
    let Some(chest) = chests.first() else {
        return StorageViewModel::default();
    };
    let drawers = (0..chest.drawers).map(|drawer| DrawerItem {
        payload: drawer.to_string(),
        selected: drawer == selection.drawer,
        ..DrawerItem::default()
    });
    let mut shown = StorageViewModel {
        drawers: drawers.collect(),
        used: 0,
    };
    for item in &items {
        let Some(drawer) = shown.drawers.get_mut(item.drawer as usize) else {
            continue;
        };
        drawer.picture = item_picture(item.kind);
        drawer.count = item.count;
        drawer.filled = true;
        drawer.several = item.count > 1;
        shown.used += 1;
    }
    shown
}

fn stored_item_view_model(
    items: Query<&StoredItem>,
    selection: Res<StorageSelection>,
) -> StoredItemViewModel {
    let Some(item) = items.iter().find(|item| item.drawer == selection.drawer) else {
        return StoredItemViewModel {
            name_key: "storage.empty".into(),
            note_key: "storage.empty.note".into(),
            picture: String::new(),
        };
    };
    StoredItemViewModel {
        name_key: format!("item.{}", item.kind),
        note_key: format!("item.{}.note", item.kind),
        picture: item_picture(item.kind),
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.resource::<StorageSelection>();
    types.ui_actions::<StorageAction>();
    types.view_model(storage_view_model);
    types.view_model(stored_item_view_model);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::Gameplay, use_storage);
}
