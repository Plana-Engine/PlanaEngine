use horror_sample::settings::HorrorSettings;
use plana_core::string_id::StringId;
use plana_core::ui_control::UiControlValue;
use plana_gameplay::ui::UiActionRequest;
use plana_platform::input::KeyCode;
use plana_playtest::Held;
use plana_world::player_settings::{GraphicsQuality, GraphicsSettings};

use crate::hotel::Hotel;

impl Hotel {
    fn quality(&self) -> (GraphicsQuality, u32) {
        let engine = self.world.resource::<GraphicsSettings>().unwrap();
        let shown = self.world.resource::<HorrorSettings>().unwrap();
        (engine.quality, shown.graphics_quality)
    }
    fn send_action(&mut self, action: &str, option: Option<u32>) {
        self.world.send_request(UiActionRequest {
            action: StringId::new(action),
            value: UiControlValue {
                option,
                ..UiControlValue::default()
            },
            ..UiActionRequest::default()
        });
        self.ticks(2);
    }
}

#[test]
fn a_chosen_graphics_quality_is_kept_for_the_next_run() {
    let mut hotel = Hotel::at_title();
    hotel.ticks(1);
    assert_eq!(hotel.quality(), (GraphicsQuality::High, 0));
    for (row, quality, shown) in [
        (1, GraphicsQuality::Medium, 1),
        (2, GraphicsQuality::Low, 2),
        // No such row.
        (7, GraphicsQuality::Low, 2),
    ] {
        hotel.send_action("horror.graphics_quality", Some(row));
        assert_eq!(hotel.quality(), (quality, shown));
    }
    let saves = hotel.saves.path().join("save");
    let mut again = Hotel::with(|config| config.files.save_folder = Some(saves));
    again.ticks(1);
    assert_eq!(again.quality(), (GraphicsQuality::Low, 2));
}

#[test]
fn escape_on_the_title_opens_the_settings_until_they_are_closed() {
    const TITLE: &str = "game://ui/title.ui.json";
    let mut hotel = Hotel::at_title();
    let escape = Held {
        keys: &[KeyCode::Escape],
        ..Held::NOTHING
    };
    hotel.hold(1, escape);
    hotel.ticks(1);
    assert_eq!(hotel.open_screens(), [TITLE, "game://ui/settings.ui.json"]);
    assert_eq!(hotel.shown_text("settings_heading"), "그래픽 설정");
    assert_eq!(hotel.shown_text("quality_face"), "높음");
    hotel.send_action("horror.graphics_quality", Some(1));
    assert_eq!(hotel.shown_text("quality_face"), "중간");
    hotel.send_action("horror.close_settings", None);
    assert_eq!(hotel.open_screens(), [TITLE]);
}
