use plana_core::math::WorldPosition;
use plana_runtime::sounds::Audio;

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
        let heard_sec = state["EffectsReverb"]["DecaySec"].as_f32().unwrap();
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
