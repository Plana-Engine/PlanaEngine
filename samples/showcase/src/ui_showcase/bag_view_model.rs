//! The ViewModel of the bag: which thing is selected, what a click does, and the values that are shown. The Model is
//! `bag`.

use plana_core::math::WorldPosition;
use plana_core::ui_control::UiRowPlace;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{Actions, UiActions};
use plana_gameplay::view_text::percent;
use plana_world::components::Transform;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::{Res, ResMut};
use plana_world::{Reflect, Resource, ViewModel};

use super::bag::{Bag, BagItem};
use super::item_picture;

/// UI showcase: the thing of the bag that the player looks at
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct BagSelection {
    /// Its place in the list
    #[field(transient, read_only)]
    pub item: u32,
    /// How often another thing was selected
    #[field(transient, read_only)]
    pub changes: u32,
}

/// What the player does in the bag.
#[derive(Clone, Debug, UiActions)]
pub enum BagAction {
    SelectItem(UiRowPlace),
}

fn select_bag_item(
    actions: Actions<BagAction>,
    things: Query<&BagItem>,
    mut selection: ResMut<BagSelection>,
) {
    for BagAction::SelectItem(row) in actions.iter() {
        if row.item != selection.item && (row.item as usize) < things.iter().count() {
            selection.item = row.item;
            selection.changes += 1;
        }
    }
}

/// UI showcase: a thing in the bag, as a screen shows it
#[derive(Clone, Debug, PartialEq, Reflect)]
pub struct BagRowItem {
    pub number: String,
    pub name_key: String,
    pub sort_key: String,
    pub count: u32,
    pub weight: String,
    pub selected: bool,
    /// Not selected
    pub resting: bool,
    pub label_position: WorldPosition,
}

/// UI showcase: what is in the bag and how heavy it is
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct BagViewModel {
    /// Goes up with every selection, to play a clip again
    pub selections: u32,
    pub items: Vec<BagRowItem>,
    pub weight: String,
    pub limit: String,
    /// Of the weight bar, a Node length
    pub fill: String,
}

/// UI showcase: the thing of the bag that is selected
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct BagItemViewModel {
    pub name_key: String,
    pub note_key: String,
    pub sort_key: String,
    pub weight: String,
    pub picture: String,
    pub photo: String,
    pub position: WorldPosition,
}

fn in_order<'w>(
    things: impl Iterator<Item = (&'w BagItem, &'w Transform)>,
) -> Vec<(&'w BagItem, &'w Transform)> {
    let mut things: Vec<_> = things.collect();
    things.sort_by_key(|(thing, _)| thing.order);
    things
}

fn bag_view_model(
    things: Query<(&BagItem, &Transform)>,
    bags: Query<&Bag>,
    selection: Res<BagSelection>,
) -> BagViewModel {
    let Some(bag) = bags.first() else {
        return BagViewModel::default();
    };
    let things = in_order(things.iter());
    let weight_kg: f32 = things.iter().map(|(thing, _)| thing.total_kg()).sum();
    let filled = if bag.limit_kg > 0.0 {
        (weight_kg / bag.limit_kg).min(1.0)
    } else {
        0.0
    };
    let rows = (0..).zip(&things).map(|(index, (thing, place))| {
        let selected = index == selection.item;
        BagRowItem {
            number: (index + 1).to_string(),
            name_key: format!("item.{}", thing.kind),
            sort_key: format!("sort.{}", thing.sort),
            count: thing.count,
            weight: format!("{:.1}", thing.total_kg()),
            selected,
            resting: !selected,
            label_position: place.position.translated(thing.label_offset_m),
        }
    });
    BagViewModel {
        selections: selection.changes,
        items: rows.collect(),
        weight: format!("{weight_kg:.1}"),
        limit: format!("{:.1}", bag.limit_kg),
        fill: percent(filled),
    }
}

fn bag_item_view_model(
    things: Query<(&BagItem, &Transform)>,
    selection: Res<BagSelection>,
) -> BagItemViewModel {
    let things = in_order(things.iter());
    let Some((thing, place)) = things.get(selection.item as usize) else {
        return BagItemViewModel::default();
    };
    let kind = thing.kind;
    BagItemViewModel {
        name_key: format!("item.{kind}"),
        note_key: format!("item.{kind}.note"),
        sort_key: format!("sort.{}", thing.sort),
        weight: format!("{:.1}", thing.weight_kg),
        picture: item_picture(kind),
        photo: format!("game://ui/ui_showcase/paper/photo_{kind}.png"),
        position: place.position,
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.resource::<BagSelection>();
    types.ui_actions::<BagAction>();
    types.view_model(bag_view_model);
    types.view_model(bag_item_view_model);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::Gameplay, select_bag_item);
}
