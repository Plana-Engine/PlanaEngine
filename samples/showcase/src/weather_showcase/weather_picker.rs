//! The Model of the weather level: the weathers to pick from and the rule that turns one into another.

use plana_core::asset_path::PrefabPath;
use plana_core::log;
use plana_gameplay::game::GameTypes;
use plana_world::entity::EntityId;
use plana_world::weather::Weather;
use plana_world::world::World;
use plana_world::{Component, Reflect};

/// Weather showcase: the weather prefabs that the screen offers
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Weather))]
pub struct WeatherPicker {
    pub weathers: Vec<PrefabPath>,
    /// Which of `weathers` the scene's Weather came from, counted from 0
    pub selected: u32,
    /// How often a weather was picked
    #[field(transient)]
    pub changes: u32,
}

/// Turns the weather of the scene into one of the prefabs. Takes the whole world because it reads a prefab.
pub(crate) fn pick_weather(world: &mut World, index: u32) {
    let found = world.query::<(EntityId, &WeatherPicker, &Weather)>();
    let Some((entity, picker, weather)) = found.first() else {
        return;
    };
    let Some(prefab) = picker.weathers.get(index as usize).cloned() else {
        return;
    };
    let change_sec = weather.change_sec;
    let picked = match world.read_prefab_root::<Weather>(&prefab) {
        Ok(picked) => picked,
        Err(problem) => {
            log::error!("{problem}");
            return;
        }
    };
    world.insert(
        entity,
        Weather {
            change_sec,
            ..picked
        },
    );
    if let Some(picker) = world.get_mut::<WeatherPicker>(entity) {
        picker.selected = index;
        picker.changes += 1;
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<WeatherPicker>();
}
