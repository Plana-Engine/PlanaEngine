use plana_core::Reflect;
use plana_core::bail;
use plana_core::input::KeyCode;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::FieldFilter;
use plana_core::schema_upgrade::SchemaUpgradeStep;
use plana_core::string_id::StringId;
use plana_input::actions::InputBindingsParams;
use plana_input::player_keys::ControlSettingsRequest;
use plana_settings::{GraphicsQuality, GraphicsSettings, HeadphoneSound, Settings, SoundSettings};

fn parse(text: &str) -> Json {
    Json::parse(text.as_bytes()).expect("valid JSON")
}

fn read(graphics: &str, sound: &str) -> Option<Settings> {
    let text = format!(r#"{{"schema_version": 1, "graphics": {graphics}, "sound": {sound}}}"#);
    Settings::from_json(parse(&text)).ok()
}

#[test]
fn settings_read_back_what_they_wrote_and_hold_only_changed_volumes() {
    let settings = Settings {
        graphics: GraphicsSettings {
            quality: GraphicsQuality::Medium,
        },
        sound: SoundSettings {
            music_volume: 0.25,
            headphones: HeadphoneSound::On,
            ..SoundSettings::default()
        },
        ..Settings::default()
    };
    let written = settings.to_json();
    assert_eq!(
        written,
        parse(
            r#"{"schema_version": 2, "graphics": {"quality": "Medium"},
                "sound": {"music_volume": 0.25, "headphones": "On"}}"#
        )
    );
    assert_eq!(Settings::from_json(written).unwrap(), settings);
    let untouched = Settings::default();
    assert!(!untouched.to_json().contains("Sound"));
    assert_eq!(read("{}", "{}"), Some(untouched));
}

#[test]
fn headphones_switched_on_or_off_before_there_was_automatic_stay_so() {
    for (before, now) in [("true", HeadphoneSound::On), ("false", HeadphoneSound::Off)] {
        let old = read("{}", &format!(r#"{{"headphones": {before}}}"#)).unwrap();
        assert_eq!(old.sound.headphones, now);
    }
    assert_eq!(
        read("{}", "{}").unwrap().sound.headphones,
        HeadphoneSound::Automatic
    );
}

#[test]
fn settings_refuse_what_they_do_not_know() {
    for (graphics, sound) in [
        (r#"{"quality": "Ultra"}"#, "{}"),
        (r#"{"quality": 1}"#, "{}"),
        (r#"{"quality": "Low", "unknown": true}"#, "{}"),
        (r#""Low""#, "{}"),
        ("{}", r#"{"music_volume": 1.5}"#),
        ("{}", r#"{"music_volume": -0.1}"#),
        ("{}", r#"{"noise_volume": 0.5}"#),
    ] {
        assert_eq!(read(graphics, sound), None, "{graphics} {sound}");
    }
    assert!(Settings::from_json(parse(r#"{"schema_version": 1}"#)).is_err());
}

#[test]
fn old_settings_are_upgraded_and_newer_ones_refused() {
    const WRAP_QUALITY: SchemaUpgradeStep = |root| {
        let Some(quality) = root.get("graphics_quality").cloned() else {
            bail!("GraphicsQuality: missing");
        };
        root.set("graphics", json_object! { "quality": quality });
        root.remove("graphics_quality");
        Ok(())
    };
    let upgrade = |text: &str| Settings::from_json_upgrading(parse(text), &[WRAP_QUALITY]);
    let old = upgrade(r#"{"schema_version": 1, "graphics_quality": "Low"}"#).unwrap();
    assert_eq!(old.graphics.quality, GraphicsQuality::Low);
    assert!(upgrade(r#"{"schema_version": 2, "graphics": {}}"#).is_ok());
    for refused in [
        r#"{"schema_version": 1}"#,
        r#"{"schema_version": 3, "graphics": {}}"#,
        r#"{"graphics": {}}"#,
        "[]",
    ] {
        assert!(upgrade(refused).is_err(), "{refused}");
    }
    assert!(Settings::from_json(Json::Null).is_err());
}

#[test]
fn chosen_keys_are_kept_in_the_settings_and_outlive_their_action() {
    let mut game = InputBindingsParams::default();
    game.patch(
        &parse(r#"{"contexts":{"Default":{"actions":{"jump":["Space"]}}}}"#),
        FieldFilter::All,
    )
    .unwrap();
    let mut settings = Settings::default();
    assert!(!settings.to_json().contains("controls"));
    for action in ["jump", "unknown"] {
        settings.controls.choose(
            &game,
            &ControlSettingsRequest {
                context: StringId::new("Default"),
                action: StringId::new(action),
                key: KeyCode::KeyJ,
            },
        );
    }
    assert_eq!(settings.controls.chosen.len(), 1);
    let restored = Settings::from_json(settings.to_json()).unwrap();
    assert_eq!(restored, settings);
    let without_jump = InputBindingsParams::default();
    assert_eq!(restored.controls.apply(&without_jump), without_jump);
}
