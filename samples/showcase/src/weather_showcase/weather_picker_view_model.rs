//! The ViewModel of the weathers: what the buttons do and the values that are shown. The Model is `weather_picker`.

use plana_core::asset_path::PrefabPath;
use plana_core::names::file_name;
use plana_core::ui_control::UiRowPlace;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::ui::{Actions, UiActions};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::World;
use plana_world::{Reflect, ViewModel, weather};

use crate::choice_item::{ChoiceItem, choice_items};
use crate::weather_showcase::weather_picker::{WeatherPicker, pick_weather};

/// What the player does with the weather.
#[derive(Clone, Debug, UiActions)]
pub enum WeatherAction {
    Choose(UiRowPlace),
}

fn choose_weather(world: &mut World) {
    let chosen: Vec<_> = Actions::<WeatherAction>::of(world).iter().collect();
    for WeatherAction::Choose(row) in chosen {
        pick_weather(world, row.item);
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

fn weather_picker_view_model(pickers: Query<&WeatherPicker>) -> WeatherPickerViewModel {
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
    types.ui_actions::<WeatherAction>();
    types.view_model(weather_picker_view_model);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, choose_weather)
        .before(weather::update::update);
}
