//! The screen lists weather prefabs, and the scene's weather turns into the one that is picked.

use plana_core::asset_path::PrefabPath;
use plana_core::log;
use plana_core::names::file_name;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::UiActionMessage;
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::weather;
use plana_world::weather::Weather;
use plana_world::world::World;
use plana_world::world::params::ResMut;
use plana_world::{Component, Reflect};

const CHOOSE_WEATHER: &str = "weather_showcase.choose_weather";

/// Weather showcase: the weather prefabs that the screen offers
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Weather))]
pub struct WeatherPicker {
    pub weathers: Vec<PrefabPath>,
    /// Which of Weathers the scene's Weather came from, counted from 0
    pub current: u32,
}

/// What the screens bind.
pub mod shown {
    use plana_world::{Reflect, Resource};

    /// Weather showcase: a weather to pick
    #[derive(Clone, Debug, PartialEq, Reflect)]
    pub struct WeatherItem {
        pub name_key: String,
        pub current: bool,
    }

    /// Weather showcase: the weathers and the current one
    #[derive(Clone, Debug, PartialEq, Reflect, Resource)]
    #[resource(on_scene_load = Reset)]
    pub struct WeatherPicker {
        #[field(transient, read_only)]
        pub title_key: String,
        #[field(transient, read_only)]
        pub note_key: String,
        /// How often a weather was picked; plays the title again
        #[field(transient, read_only)]
        pub changes: u32,
        #[field(transient, read_only)]
        pub weathers: Vec<WeatherItem>,
    }
}

/// Takes the whole world because it reads a prefab.
fn choose_weather(world: &mut World) {
    let chosen: Vec<u32> = world
        .messages::<UiActionMessage>()
        .iter()
        .filter(|message| message.action.text() == CHOOSE_WEATHER)
        .filter_map(|message| message.row)
        .map(|row| row.item)
        .collect();
    for item in chosen {
        let found = world.query::<(EntityId, &WeatherPicker, &Weather)>();
        let Some((entity, picker, weather)) = found.first() else {
            return;
        };
        let Some(prefab) = picker.weathers.get(item as usize).cloned() else {
            continue;
        };
        let change_sec = weather.change_sec;
        let picked = match world.read_prefab_root::<Weather>(&prefab) {
            Ok(picked) => picked,
            Err(problem) => {
                log::error!("{problem}");
                continue;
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
            picker.current = item;
        }
        if let Some(shown) = world.resource_mut::<shown::WeatherPicker>() {
            shown.changes += 1;
        }
    }
}

/// The weather in the file "rain" has its name under "weather.rain" in the text files.
fn name_key_of(weather: &PrefabPath) -> String {
    let file = file_name(weather.as_str());
    let name = file.split('.').next().unwrap_or_default();
    format!("weather.{name}")
}

fn show_weathers(pickers: Query<&WeatherPicker>, mut shown: ResMut<shown::WeatherPicker>) {
    let Some(picker) = pickers.first() else {
        return;
    };
    let items = (0..).zip(&picker.weathers);
    shown.weathers = items
        .map(|(index, weather)| shown::WeatherItem {
            name_key: name_key_of(weather),
            current: index == picker.current,
        })
        .collect();
    if let Some(weather) = picker.weathers.get(picker.current as usize) {
        shown.title_key = name_key_of(weather);
        shown.note_key = format!("{}.note", shown.title_key);
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<WeatherPicker>();
    types.resource::<shown::WeatherPicker>();
    types.ui_action(CHOOSE_WEATHER);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, choose_weather)
        .before(weather::update::update);
    systems
        .add(SystemStage::Gameplay, show_weathers)
        .after(choose_weather);
}
