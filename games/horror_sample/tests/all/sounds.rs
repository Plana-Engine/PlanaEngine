use plana_runtime::sounds::Audio;

use crate::hotel::{Hotel, on_floor};

/// The files that are heard. A sound can be open and paused, such as that of a cutscene before it plays.
fn heard(hotel: &Hotel) -> Vec<String> {
    let audio = hotel.world.service::<Audio>().unwrap();
    let state = audio.engine.inspect();
    let streams = state.get("Streams").elements().iter();
    streams
        .filter(|stream| stream.get("Playing").as_bool() == Some(true))
        .map(|stream| stream.get("Name").as_str().unwrap().to_owned())
        .collect()
}

#[test]
fn the_lobby_sounds_like_a_small_room() {
    let mut hotel = Hotel::at_title();
    hotel.ticks(30);
    let audio = hotel.world.service::<Audio>().unwrap();
    let state = audio.engine.inspect();
    let reverb = state.get("EffectsReverb");
    assert_eq!(reverb.get("DecaySec").as_f32(), Some(0.6));
    let wet_gain = reverb.get("WetGain").as_f32().unwrap();
    assert!((wet_gain - 0.158_489).abs() < 1.0e-4, "{wet_gain}");
}

#[test]
fn a_door_is_heard_when_it_opens_and_when_it_is_locked() {
    let mut hotel = Hotel::in_round();
    hotel.walk(40);
    hotel.ticks(20);
    hotel.tap_interact();
    assert_eq!(heard(&hotel), ["game://audio/door_open.wav"]);
    hotel.ticks(60);

    hotel.stand_and_aim_at((-9.0, -4.9), "OfficeDoor");
    hotel.tap_interact();
    assert_eq!(heard(&hotel), ["game://audio/door_locked.wav"]);
    assert!(!hotel.door("OfficeDoor").open);
}

#[test]
fn the_chaser_is_heard_walking() {
    let mut hotel = Hotel::with_chaser();
    let chaser = hotel.chaser_place();
    hotel.move_character(on_floor(chaser.x, chaser.z - 4.0));
    let hears_step = |hotel: &Hotel| {
        let mut heard = heard(hotel).into_iter();
        heard.any(|name| name.starts_with("game://audio/footstep_"))
    };
    for _ in 0..90 {
        hotel.ticks(1);
        if hears_step(&hotel) {
            return;
        }
    }
    panic!("hears only {:?}", heard(&hotel));
}
