//! The screen lists weather prefabs, and the scene's weather turns into the one that is picked.

use plana_core::asset_path::PrefabPath;
use plana_core::log;
use plana_core::names::file_name;
use plana_core::ui_control::UiRowPlace;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{Actions, UiActions};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::weather;
use plana_world::weather::Weather;
use plana_world::world::World;
use plana_world::{Component, Reflect, ViewModel};

use crate::choice_item::{ChoiceItem, choice_items};

/// Weather showcase: the weather prefabs that the screen offers
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Weather))]
pub struct WeatherPicker {
    pub weathers: Vec<PrefabPath>,
    /// Which of Weathers the scene's Weather came from, counted from 0
    pub selected: u32,
    /// How often a weather was picked
    #[field(transient)]
    pub changes: u32,
}

/// What the player does with the weather.
#[derive(Clone, Debug, UiActions)]
pub enum WeatherAction {
    Choose(UiRowPlace),
}

/// Takes the whole world because it reads a prefab.
fn choose_weather(world: &mut World) {
    let chosen: Vec<_> = Actions::<WeatherAction>::of(world).iter().collect();
    for WeatherAction::Choose(row) in chosen {
        let found = world.query::<(EntityId, &WeatherPicker, &Weather)>();
        let Some((entity, picker, weather)) = found.first() else {
            return;
        };
        let Some(prefab) = picker.weathers.get(row.item as usize).cloned() else {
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
            picker.selected = row.item;
            picker.changes += 1;
        }
    }
}

/// The weather in the file "rain" has its name under "weather.rain" in the text files.
fn name_key_of(weather: &PrefabPath) -> String {
    let file = file_name(weather.as_str());
    let name = file.split('.').next().unwrap_or_default();
    format!("weather.{name}")
}

/// Weather showcase: the weathers and the selected one
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct WeatherPickerViewModel {
    pub title_key: String,
    pub note_key: String,
    /// Goes up with every pick, to play the title again
    pub changes: u32,
    pub weathers: Vec<ChoiceItem>,
}

fn view_weather_picker(pickers: Query<&WeatherPicker>) -> WeatherPickerViewModel {
    let Some(picker) = pickers.first() else {
        return WeatherPickerViewModel::default();
    };
    let selected = picker.weathers.get(picker.selected as usize);
    let title_key = selected.map(name_key_of).unwrap_or_default();
    WeatherPickerViewModel {
        note_key: format!("{title_key}.note"),
        title_key,
        changes: picker.changes,
        weathers: choice_items(picker.weathers.iter().map(name_key_of), picker.selected),
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<WeatherPicker>();
    types.ui_actions::<WeatherAction>();
    types.view_model(view_weather_picker);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, choose_weather)
        .before(weather::update::update);
}
