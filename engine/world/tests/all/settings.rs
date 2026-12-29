use plana_core::bail;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::schema_upgrade::SchemaUpgradeStep;
use plana_world::audio_clock::AudioClock;
use plana_world::player_settings::{
    GraphicsQuality, GraphicsSettings, HeadphoneSound, PlayerSettings, SoundSettings,
};

use crate::parse;

fn read(graphics: &str, sound: &str) -> Option<PlayerSettings> {
    let text = format!(r#"{{"schema_version": 1, "graphics": {graphics}, "sound": {sound}}}"#);
    PlayerSettings::from_json(parse(&text)).ok()
}

#[test]
fn settings_read_back_what_they_wrote_and_hold_only_changed_volumes() {
    let settings = PlayerSettings {
        graphics: GraphicsSettings {
            quality: GraphicsQuality::Medium,
        },
        sound: SoundSettings {
            music_volume: 0.25,
            headphones: HeadphoneSound::On,
            ..SoundSettings::default()
        },
        ..PlayerSettings::default()
    };
    let written = settings.to_json();
    assert_eq!(
        written,
        parse(
            r#"{"schema_version": 2, "graphics": {"quality": "Medium"},
                "sound": {"music_volume": 0.25, "headphones": "On"}}"#
        )
    );
    assert_eq!(PlayerSettings::from_json(written).unwrap(), settings);
    let untouched = PlayerSettings::default();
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
    assert!(PlayerSettings::from_json(parse(r#"{"schema_version": 1}"#)).is_err());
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
    let upgrade = |text: &str| PlayerSettings::from_json_upgrading(parse(text), &[WRAP_QUALITY]);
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
    assert!(PlayerSettings::from_json(Json::Null).is_err());
}

#[test]
fn the_audio_clock_covers_whole_ticks_and_carries_fractions() {
    let mut clock = AudioClock::default();
    assert!((0..14_400).all(|_| clock.take_tick_frames(1.0 / 60.0) == 800));
    let mut odd = AudioClock::default();
    let frames: Vec<_> = (0..1440)
        .map(|_| odd.take_tick_frames(1.0 / 144.0))
        .collect();
    assert!(frames.iter().all(|frames| [333, 334].contains(frames)));
    assert_eq!(frames.iter().sum::<u64>(), 480_000);
    assert_eq!(odd.take_tick_frames(0.0), 0);
}
