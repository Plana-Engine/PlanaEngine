use plana_audio::SoundCategory;
use plana_core::angle::Degrees;
use plana_core::json::Json;
use plana_core::json_library::JsonDocument;
use plana_core::math::Vec3;
use plana_core::math::{pitch_yaw_roll_deg_of, quat_from_pitch_yaw_roll_deg};
use plana_core::string_id::StringId;
use plana_runtime::sequences::format::{
    CameraKey, CameraPose, SequenceDescription, TrackContent, key_cut_times, sample_keys,
};

fn parse(text: &str) -> Result<SequenceDescription, String> {
    let json = Json::parse(text.as_bytes()).unwrap();
    SequenceDescription::parse(&json, "test").map_err(|error| error.message)
}
fn refusal(tracks: &str) -> String {
    parse(&format!(r#"{{"schema_version": 1, "tracks": [{tracks}]}}"#))
        .expect_err(&format!("accepted {tracks}"))
}

#[test]
fn every_type_of_track_is_read() {
    let sequence = parse(
        r#"{"schema_version": 1, "lock_player_input": true, "tracks": [
        {"name": "Camera", "type": "Camera", "keys": [
            {"time_sec": 0.0, "position": [0, 1, 4], "rotation": [0, 90, 0], "fov_y_deg": 40},
            {"time_sec": 1.0, "position": [0, 1, 2]},
            {"time_sec": 1.0, "position": [5, 1, 0]}]},
        {"name": "Monster", "type": "Animation", "clip": "game://animations/roar"},
        {"name": "Sun", "type": "Light", "clip": "engine://motions/sun"},
        {"type": "Audio", "sound": "game://audio/test_tone.wav", "offset_sec": 0.5}]}"#,
    )
    .unwrap();
    assert!(sequence.lock_player_input && !sequence.hold_at_end);
    let [camera, monster, _, music] = &sequence.tracks[..] else {
        panic!("{:?}", sequence.tracks);
    };
    let TrackContent::CameraKeys(keys) = &camera.content else {
        panic!("{camera:?}");
    };
    assert_eq!(keys[0].pose.fov_y, Some(Degrees(40.0)));
    assert_eq!(keys[1].pose.fov_y, None);
    let looks_at = keys[0].pose.rotation * Vec3::NEG_Z;
    assert!((looks_at.x + 1.0).abs() < 1e-5);
    assert_eq!(monster.name, StringId::named("Monster"));
    assert_eq!(monster.clip().unwrap().as_str(), "game://animations/roar");
    let TrackContent::Audio {
        sound,
        category,
        offset_sec,
    } = &music.content
    else {
        panic!("{music:?}");
    };
    assert_eq!(sound.as_str(), "game://audio/test_tone.wav");
    assert_eq!((*category, *offset_sec), (SoundCategory::Music, 0.5));
}

#[test]
fn a_file_that_cannot_play_is_refused() {
    const CLIP: &str = r#""clip": "engine://a""#;
    let origin = r#""position": [0, 0, 0]"#;
    let keys = |times: &[f32]| {
        let keys = times
            .iter()
            .map(|time| format!(r#"{{"time_sec": {time}, {origin}}}"#));
        let keys = keys.collect::<Vec<_>>().join(", ");
        format!(r#"{{"name": "C", "type": "Camera", "keys": [{keys}]}}"#)
    };
    for (track, reason) in [
        (
            r#"{"name": "C", "type": "Camera"}"#.to_owned(),
            "either clip or keys",
        ),
        (
            format!(
                r#"{{"name": "C", "type": "Camera", {CLIP}, "keys": [{{"time_sec": 0, {origin}}}]}}"#
            ),
            "either clip or keys",
        ),
        (
            format!(r#"{{"type": "Animation", {CLIP}}}"#),
            "name: names the entity",
        ),
        (
            r#"{"name": "A", "type": "Animation"}"#.to_owned(),
            "has a clip and no keys",
        ),
        (r#"{"type": "Audio"}"#.to_owned(), "has a sound"),
        (
            format!(
                r#"{{"name": "L", "type": "Light", {CLIP}, "preview_prefab": "game://prefabs/b.prefab.json"}}"#
            ),
            "only an Animation track has a preview_prefab",
        ),
        (
            format!(r#"{{"name": "A", "type": "Animation", {CLIP}, "sound": "engine://b"}}"#),
            "only an Audio",
        ),
        (
            format!(r#"{{"name": "A", "type": "Animation", {CLIP}, "sound_category": "Ui"}}"#),
            "only an Audio",
        ),
        (
            format!(
                r#"{{"name": "A", "type": "Animation", {CLIP}}}, {{"name": "A", "type": "Light", {CLIP}}}"#
            ),
            "names another track too",
        ),
        (
            format!(
                r#"{{"name": "A", "type": "Camera", {CLIP}}}, {{"name": "B", "type": "Camera", {CLIP}}}"#
            ),
            "one Camera track",
        ),
        (keys(&[1.0, 0.0]), "keys go in time order"),
        (keys(&[1.0, 1.0, 1.0]), "at most two keys"),
        (keys(&[-1.0]), "a time from 0"),
        (
            format!(
                r#"{{"name": "C", "type": "Camera", "keys": [{{"time_sec": 0, {origin}, "fov_y_deg": 0}}]}}"#
            ),
            "fov_y_deg",
        ),
        (
            format!(r#"{{"name": "C", "type": "Spline", {CLIP}}}"#),
            "Spline",
        ),
    ] {
        let message = refusal(&track);
        assert!(message.contains(reason), "{track}\n{message}");
    }
    assert!(parse(r#"{"schema_version": 2, "tracks": []}"#).is_err());
    assert!(parse(r#"{"schema_version": 1}"#).is_err());
}

#[test]
fn keys_blend_and_jump_at_a_cut() {
    let key = |time_sec, x, yaw_deg, fov_y: Option<f32>| CameraKey {
        time_sec,
        pose: CameraPose {
            position: Vec3::new(x, 0.0, 0.0),
            rotation: quat_from_pitch_yaw_roll_deg(Vec3::new(0.0, yaw_deg, 0.0)),
            fov_y: fov_y.map(Degrees),
        },
    };
    let keys = [
        key(1.0, 0.0, 0.0, Some(40.0)),
        key(3.0, 2.0, 90.0, Some(60.0)),
        key(3.0, 10.0, 0.0, None),
    ];
    let x_at = |time_sec| sample_keys(&keys, time_sec).unwrap().position.x;
    assert_eq!([0.0, 3.0, 9.0].map(x_at), [0.0, 10.0, 10.0]);
    let middle = sample_keys(&keys, 2.0).unwrap();
    assert!((middle.position.x - 1.0).abs() < 1e-5);
    assert!((middle.fov_y.unwrap().0 - 50.0).abs() < 1e-4);
    assert!((pitch_yaw_roll_deg_of(middle.rotation).y - 45.0).abs() < 1e-3);
    assert_eq!(key_cut_times(&keys).collect::<Vec<_>>(), [3.0]);
    assert_eq!(sample_keys(&[], 0.0), None);
}
