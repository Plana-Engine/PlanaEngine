use plana_core::input::KeyCode;
use plana_core::json::Json;
use plana_core::math::Vec2;
use plana_playtest::replays::assert_replays_are_equal_at_every_frame_rate;
use plana_playtest::{Held, Playtest};
use third_person_sample::ThirdPersonSample;

fn before_first_tick() -> Playtest {
    Playtest::before_first_tick(Box::new(ThirdPersonSample), |_| {})
}

/// Walks, sprints, jumps and crouches around the level with a turning camera.
fn play_around(play: &mut Playtest) {
    for second in 0..12_u8 {
        let turn = f32::from(second % 3) - 1.0;
        let keys: &[KeyCode] = match second % 4 {
            0 => &[],
            1 => &[KeyCode::LeftShift],
            2 => &[KeyCode::Space],
            _ => &[KeyCode::KeyC],
        };
        let held = Held {
            stick: Vec2::new(turn * 0.5, 1.0),
            look_delta: Vec2::new(turn * 3.0, 0.5),
            keys,
            ..Held::NOTHING
        };
        play.hold(45, held);
        play.ticks(15);
    }
}

/// Until the replay or rewind has ended.
fn watch(play: &mut Playtest) {
    for _ in 0..2000 {
        if play.is_replaying() {
            play.step_frames(1).unwrap();
        }
    }
    assert!(!play.is_replaying());
}

#[test]
fn a_recorded_play_ends_in_the_same_state_in_another_engine() {
    let mut play = before_first_tick();
    play_around(&mut play);
    let hash = play.simulation_state_hash();
    let recording = play.build_replay().unwrap();
    assert_eq!(recording.str_or("end_state_hash", ""), hash);

    let mut other = before_first_tick();
    let text = recording.to_canonical_text();
    let started = other.start_replay(&Json::parse(text.as_bytes()).unwrap(), Some(0.0));
    assert_eq!(started.unwrap().warnings, Vec::<String>::new());
    watch(&mut other);
    assert_eq!(other.simulation_state_hash(), hash);
}

#[test]
fn a_rewind_after_going_back_to_the_start_ends_in_the_state_that_was_played() {
    let mut play = before_first_tick();
    play_around(&mut play);
    let hash = play.simulation_state_hash();
    let length_sec = play.rewind_position().length_sec;
    for back_sec in [length_sec * 0.5, 0.0] {
        for time_sec in [back_sec, length_sec] {
            play.rewind_to(time_sec).unwrap();
            watch(&mut play);
        }
        assert_eq!(play.simulation_state_hash(), hash, "back to {back_sec} s");
    }
}

#[test]
fn pictures_taken_during_play_change_nothing_of_the_game() {
    let Some(mut drawn) = Playtest::with_pictures(Box::new(ThirdPersonSample), (160, 120)) else {
        return;
    };
    let mut undrawn = before_first_tick();
    for picture in 0..12_u8 {
        let held = Held {
            stick: Vec2::new(0.3, 1.0),
            look_delta: Vec2::new(2.0, 0.5),
            keys: if picture % 3 == 1 {
                &[KeyCode::Space]
            } else {
                &[]
            },
            ..Held::NOTHING
        };
        for play in [&mut drawn, &mut undrawn] {
            play.hold(10, held);
        }
        drawn.draw_picture(true).unwrap();
        let hashes = [&drawn, &undrawn].map(|play| play.simulation_state_hash());
        assert_eq!(hashes[0], hashes[1], "after picture {picture}");
    }
}

#[test]
fn a_replay_is_the_same_at_every_frame_rate() {
    assert_replays_are_equal_at_every_frame_rate(|| Box::new(ThirdPersonSample), None);
}
