//! What the player carries. The things lie on the desk of the scene as entities with a `BagItem`. Three screens in
//! three looks (minimal, document, poster) bind the same `shown::Bag`: a look is content, not code.

use plana_core::math::{Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::UiActionMessage;
use plana_world::components::Transform;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::{Messages, ResMut};
use plana_world::{Component, Reflect};

use super::percent;

const SELECT_ITEM: &str = "ui_showcase.select_item";

/// UI showcase: a thing the player carries
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct BagItem {
    /// Place in the list, from 0
    pub order: u32,
    /// Its texts are the keys item.<Kind> and item.<Kind>.note
    pub kind: StringId,
    /// Its text is the key sort.<Sort>
    pub sort: StringId,
    #[field(default = 1)]
    pub count: u32,
    /// Of one
    pub weight_kg: f32,
    /// Where its name is shown, from the thing itself
    pub label_offset_m: Vec3,
}

/// UI showcase: the bag
#[derive(Clone, Debug, Reflect, Component)]
pub struct Bag {
    pub limit_kg: f32,
}

/// What the screens bind.
pub mod shown {
    use plana_core::math::WorldPosition;
    use plana_world::{Reflect, Resource};

    /// UI showcase: a thing in the bag, as a screen shows it
    #[derive(Clone, Debug, PartialEq, Reflect)]
    pub struct BagItem {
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

    /// UI showcase: the bag as its screens show it
    #[derive(Clone, Debug, PartialEq, Reflect, Resource)]
    #[resource(on_scene_load = Reset)]
    pub struct Bag {
        #[field(transient, read_only)]
        pub selected: u32,
        /// Goes up with every selection, to play a clip again
        #[field(transient, read_only)]
        pub selections: u32,
        #[field(transient, read_only)]
        pub items: Vec<BagItem>,
        #[field(transient, read_only)]
        pub name_key: String,
        #[field(transient, read_only)]
        pub note_key: String,
        #[field(transient, read_only)]
        pub sort_key: String,
        #[field(transient, read_only)]
        pub item_weight: String,
        #[field(transient, read_only)]
        pub picture: String,
        #[field(transient, read_only)]
        pub photo: String,
        #[field(transient, read_only)]
        pub position: WorldPosition,
        #[field(transient, read_only)]
        pub weight: String,
        #[field(transient, read_only)]
        pub limit: String,
        /// Of the weight bar, a Node length
        #[field(transient, read_only)]
        pub fill: String,
    }
}

impl shown::Bag {
    fn describe_selected(&mut self, thing: &BagItem, position: WorldPosition) {
        let kind = thing.kind;
        self.name_key = format!("item.{kind}");
        self.note_key = format!("item.{kind}.note");
        self.sort_key = format!("sort.{}", thing.sort);
        self.item_weight = format!("{:.1}", thing.weight_kg);
        self.picture = format!("game://ui/ui_showcase/items/{kind}.png");
        self.photo = format!("game://ui/ui_showcase/paper/photo_{kind}.png");
        self.position = position;
    }
}

fn update_bag(
    actions: Messages<UiActionMessage>,
    things: Query<(&BagItem, &Transform)>,
    bags: Query<&Bag>,
    mut shown: ResMut<shown::Bag>,
) {
    let mut things: Vec<_> = things.iter().collect();
    if things.is_empty() {
        return;
    }
    things.sort_by_key(|(thing, _)| thing.order);
    for message in actions.iter() {
        if message.action.text() == SELECT_ITEM
            && let Some(row) = message.row
            && row.item != shown.selected
        {
            shown.selected = row.item;
            shown.selections += 1;
        }
    }
    shown.selected = shown.selected.min(things.len() as u32 - 1);

    let mut weight_kg = 0.0;
    shown.items.clear();
    for (index, (thing, place)) in (0..).zip(&things) {
        let thing_kg = thing.weight_kg * thing.count as f32;
        weight_kg += thing_kg;
        let selected = index == shown.selected;
        shown.items.push(shown::BagItem {
            number: (index + 1).to_string(),
            name_key: format!("item.{}", thing.kind),
            sort_key: format!("sort.{}", thing.sort),
            count: thing.count,
            weight: format!("{thing_kg:.1}"),
            selected,
            resting: !selected,
            label_position: place.position.translated(thing.label_offset_m),
        });
    }
    let (thing, place) = things[shown.selected as usize];
    shown.describe_selected(thing, place.position);
    shown.weight = format!("{weight_kg:.1}");
    if let Some(bag) = bags.first() {
        shown.limit = format!("{:.1}", bag.limit_kg);
        shown.fill = if bag.limit_kg > 0.0 {
            percent((weight_kg / bag.limit_kg).min(1.0))
        } else {
            "0%".into()
        };
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<BagItem>();
    types.component::<Bag>();
    types.resource::<shown::Bag>();
    types.ui_action(SELECT_ITEM);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::Gameplay, update_bag);
}
