//! The weather level.

use plana_world::weather::WeatherRuntime;
use showcase::view_camera_view_model::ViewCameraViewModel;
use showcase::weather_showcase::weather_picker_view_model::WeatherPickerViewModel;

use crate::Level;

#[test]
fn the_weather_level_offers_every_weather_and_turns_the_sky_to_the_chosen_one() {
    let mut level = Level::start("weather");
    let count = level.view::<WeatherPickerViewModel>().weathers.len();
    assert_eq!(count, 9);
    assert_eq!(level.view::<ViewCameraViewModel>().views.len(), 6);
    let mut snow = None;
    for item in 0..count {
        level.press_item("weather.choose", item as u32);
        let picker = level.view::<WeatherPickerViewModel>();
        let current = picker.weathers.iter().filter(|weather| weather.selected);
        assert_eq!(current.count(), 1);
        let chosen = &picker.weathers[item];
        assert!(chosen.selected);
        assert_eq!(picker.title_key, chosen.name_key);
        if chosen.name_key == "weather.snow" {
            snow = Some(item as u32);
        }
    }
    let snow = snow.expect("the level has snow");
    level.press_item("weather.choose", snow);
    level.ticks(600);
    let weather = level.only::<WeatherRuntime>();
    assert!(weather.now.snow_per_hour_mm > 0.0);
    assert!(weather.snow_cover_ratio > 0.0);
}

#[test]
fn the_weather_level_opens_its_screen_without_an_error() {
    let level = Level::start("weather");
    assert_eq!(
        level.open_screens(),
        ["game://ui/weather_showcase/weather_showcase.ui.json"]
    );
    level.check_open_screens().unwrap();
}
