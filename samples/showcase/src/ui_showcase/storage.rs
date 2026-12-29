//! A chest of drawers. A thing is dragged from one drawer to another; two things change places.

use plana_core::string_id::StringId;
use plana_core::ui_control::UiRowPlace;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{Actions, UiActions};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::{Component, Reflect, ViewModel};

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

/// What the player does with the chest.
#[derive(Clone, Debug, UiActions)]
pub enum StorageAction {
    Sort,
    PickDrawer(UiRowPlace),
    /// A drag carries the index of the drawer that it comes from.
    DropInDrawer(String, UiRowPlace),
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

fn use_storage(
    actions: Actions<StorageAction>,
    mut chests: Query<&mut Storage>,
    mut items: Query<&mut StoredItem>,
) {
    let Some(chest) = chests.first_mut() else {
        return;
    };
    let is_drawer = |&drawer: &u32| drawer < chest.drawers;
    for action in actions.iter() {
        match action {
            StorageAction::Sort => sort_drawers(&mut items),
            StorageAction::PickDrawer(row) if is_drawer(&row.item) => chest.selected = row.item,
            StorageAction::DropInDrawer(from, row) if is_drawer(&row.item) => {
                if let Some(from) = from.parse().ok().filter(is_drawer) {
                    swap_drawers(&mut items, from, row.item);
                    chest.selected = row.item;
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

fn picture_of(item: &StoredItem) -> String {
    format!("game://ui/ui_showcase/items/{}.png", item.kind)
}

fn view_storage(chests: Query<&Storage>, items: Query<&StoredItem>) -> StorageViewModel {
    let Some(chest) = chests.first() else {
        return StorageViewModel::default();
    };
    let drawers = (0..chest.drawers).map(|drawer| DrawerItem {
        payload: drawer.to_string(),
        selected: drawer == chest.selected,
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
        drawer.picture = picture_of(item);
        drawer.count = item.count;
        drawer.filled = true;
        drawer.several = item.count > 1;
        shown.used += 1;
    }
    shown
}

fn view_stored_item(chests: Query<&Storage>, items: Query<&StoredItem>) -> StoredItemViewModel {
    let Some(chest) = chests.first() else {
        return StoredItemViewModel::default();
    };
    let Some(item) = items.iter().find(|item| item.drawer == chest.selected) else {
        return StoredItemViewModel {
            name_key: "storage.empty".into(),
            note_key: "storage.empty.note".into(),
            picture: String::new(),
        };
    };
    StoredItemViewModel {
        name_key: format!("item.{}", item.kind),
        note_key: format!("item.{}.note", item.kind),
        picture: picture_of(item),
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<StoredItem>();
    types.component::<Storage>();
    types.ui_actions::<StorageAction>();
    types.view_model(view_storage);
    types.view_model(view_stored_item);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::Gameplay, use_storage);
}
