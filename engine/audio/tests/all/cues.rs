use plana_audio::{SoundCategory, SoundCue, SoundPriority};
use plana_core::asset_path::SoundPath;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_platform::json_library::JsonDocument;

fn parse(text: &str) -> Result<SoundCue> {
    let root = Json::parse(text.as_bytes()).unwrap();
    SoundCue::parse(&root, "game://audio/test.soundcue.json")
}

#[test]
fn a_cue_reads_what_it_says_and_has_defaults_for_the_rest() {
    let full = parse(
        r#"{"SchemaVersion": 1, "Sounds": ["game://audio/a.wav", "game://audio/b.wav"], "VolumeDb": -3,
            "VolumeVariationDb": 2, "MinDistanceM": 0.5, "MaxDistanceM": 12, "OccludedVolumeDb": -20,
            "OccludedLowPassHz": 600, "Category": "Ambience", "Priority": "High", "MaxVoices": 3}"#,
    )
    .unwrap();
    assert_eq!(full.sounds.len(), 2);
    assert_eq!(full.sounds[1].as_str(), "game://audio/b.wav");
    assert_eq!((full.volume_db, full.volume_variation_db), (-3.0, 2.0));
    assert_eq!(full.attenuation.min_distance_m, 0.5);
    assert_eq!(full.attenuation.max_distance_m, 12.0);
    assert_eq!(full.occluded_volume_db, -20.0);
    assert_eq!(full.occluded_low_pass_hz, 600.0);
    assert_eq!(full.category, SoundCategory::Ambience);
    assert_eq!(full.priority, SoundPriority::High);
    assert_eq!(full.max_voices, 3);

    let plain = parse(r#"{"SchemaVersion": 1, "Sounds": ["engine://audio/blip.wav"]}"#).unwrap();
    assert_eq!((plain.volume_db, plain.volume_variation_db), (0.0, 0.0));
    assert_eq!(plain.attenuation.min_distance_m, 1.0);
    assert_eq!(plain.attenuation.max_distance_m, 30.0);
    assert_eq!(plain.occluded_volume_db, -12.0);
    assert_eq!(plain.occluded_low_pass_hz, 1000.0);
    assert_eq!(plain.category, SoundCategory::Effects);
    assert_eq!(plain.priority, SoundPriority::Normal);
    assert_eq!(plain.max_voices, 8);
}

#[test]
fn a_cue_refuses_a_file_it_could_not_play_as_written() {
    assert!(parse(r#"{"Sounds": ["game://audio/a.wav"]}"#).is_err());
    assert!(parse(r#"{"SchemaVersion": 1, "Sounds": []}"#).is_err());
    assert!(parse(r#"{"SchemaVersion": 1, "Sounds": ["audio/a.wav"]}"#).is_err());
    for wrong in [
        r#""Volume": 1"#,
        r#""MaxVoices": 0"#,
        r#""Category": "Noise""#,
        r#""VolumeVariationDb": -1"#,
        r#""OccludedLowPassHz": 5"#,
        r#""MinDistanceM": 5, "MaxDistanceM": 5"#,
    ] {
        let text = format!(r#"{{"SchemaVersion": 1, "Sounds": ["game://audio/a.wav"], {wrong}}}"#);
        assert!(parse(&text).is_err(), "{wrong}");
    }
}

#[test]
fn a_play_picks_one_of_the_sounds_and_a_volume_within_the_variation() {
    let paths = [
        "game://audio/a.wav",
        "game://audio/b.wav",
        "game://audio/c.wav",
    ];
    let cue = SoundCue {
        volume_db: -2.0,
        volume_variation_db: 4.0,
        ..SoundCue::new(paths.map(SoundPath::new).to_vec())
    };
    for (draw, sound, volume_db) in [
        (0x0000_0004, 1, -2.0),
        (0xFFFF_0002, 2, -6.0),
        (0x8000_0000, 0, -4.0),
    ] {
        let (path, volume) = cue.choose_play(draw);
        assert_eq!(path.as_str(), paths[sound]);
        assert!((volume - volume_db).abs() < 1.0e-3);
    }
}
