use std::collections::BTreeMap;

use plana_core::math::{Vec3, WorldPosition};
use plana_runtime::sounds::Audio;
use plana_world::player_settings::{HeadphoneSound, SoundSettings};

use crate::on_foot::{OnFoot, SEC, on_floor};

#[test]
fn each_room_rings_with_its_own_reverb() {
    let mut play = OnFoot::start("sound");
    for (x, z, decay_sec) in [
        (0.0, 1.5, 0.6),
        (-6.0, -1.5, 0.35),
        (-2.0, -2.0, 1.4),
        (4.0, -5.0, 3.2),
    ] {
        play.move_character(on_floor(x, z));
        play.ticks(SEC);
        let state = play.world.service::<Audio>().unwrap().engine.inspect();
        let heard_sec = state["effects_reverb"]["decay_sec"].as_f32().unwrap();
        assert!((heard_sec - decay_sec).abs() < 0.01, "{heard_sec}");
    }
}

#[test]
fn a_speaker_rings_where_it_stands() {
    let mut play = OnFoot::start("sound");
    let bell = "game://audio/bell.wav".to_owned();
    assert!(!play.heard().contains(&bell));
    let speaker = WorldPosition::new(-2.0, 0.7, -3.3);
    play.aim((-2.0, -1.9), "SpeakerTiled", speaker);
    play.tap_interact();
    assert!(play.heard().contains(&bell));
}

#[test]
fn the_mannequin_is_heard_walking_and_never_catches_the_player() {
    let mut play = OnFoot::start("sound");
    let mut hears_step = false;
    for _ in 0..90 {
        let walker = play.position(play.named("Walker"));
        play.move_character(on_floor(walker.x, walker.z - 1.5));
        play.ticks(1);
        let heard = play.heard();
        hears_step |= heard
            .iter()
            .any(|name| name.starts_with("game://audio/footstep_"));
    }
    assert!(hears_step, "hears only {:?}", play.heard());
    assert!(play.is_in(showcase::play::PlayState::Playing));
}

#[test]
fn the_headphone_switch_rings_in_front_and_behind_with_each_kind_of_sound() {
    let mut play = OnFoot::start("sound");
    let headphones = |play: &OnFoot| {
        let state = play.world.service::<Audio>().unwrap().engine.inspect();
        state["headphones"].as_bool().unwrap()
    };
    let front = WorldPosition::new(1.0, 0.7, 0.55);
    for (prompt, chosen, is_on) in [
        ("prompt.headphones_on", HeadphoneSound::On, true),
        ("prompt.headphones_off", HeadphoneSound::Off, false),
        (
            "prompt.headphones_automatic",
            HeadphoneSound::Automatic,
            false,
        ),
    ] {
        play.aim((1.0, 1.5), "HeadphoneSwitch", front);
        assert_eq!(play.offered().prompt, prompt);
        play.tap_interact();
        play.ticks(2);
        assert_eq!(play.shown::<SoundSettings>().headphones, chosen);
        assert_eq!(headphones(&play), is_on);
        // Facing east, the bells in front are heard on the left and those behind on the right.
        play.look_toward(Vec3::X);
        let mut rings = BTreeMap::new();
        for _ in 0..8 * SEC {
            play.ticks(1);
            let state = play.world.service::<Audio>().unwrap().engine.inspect();
            for stream in state["streams"].elements() {
                if stream["name"].as_str() == Some("game://audio/sleigh_bells.wav") {
                    let is_right = stream["pan"].as_f32().unwrap() > 0.0;
                    rings.insert(stream["handle"].as_u64().unwrap(), is_right);
                }
            }
        }
        let rings: Vec<bool> = rings.into_values().collect();
        assert_eq!(rings, [false, true, false, true]);
    }
}
