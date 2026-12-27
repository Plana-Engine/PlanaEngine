use std::time::{Duration, Instant};

use plana_platform::speaker::Speaker;

use crate::{sdl_alone, wait_for};

#[test]
fn the_speaker_plays_what_is_queued_at_the_speed_of_sound_files() {
    let _alone = sdl_alone();
    sdl3::hint::set("SDL_AUDIO_DRIVER", "dummy");
    let mut speaker = Speaker::open().unwrap();
    let start = Instant::now();
    speaker.queue(&vec![[0.5; 2]; 9600]).unwrap();
    assert!((1..=9600).contains(&speaker.queued_frames()));
    wait_for(|| (speaker.queued_frames() == 0).then_some(()));
    assert!(start.elapsed() >= Duration::from_millis(100));
}

#[test]
fn a_computer_without_a_sound_device_is_an_error() {
    let _alone = sdl_alone();
    sdl3::hint::set("SDL_AUDIO_DRIVER", "no such driver");
    assert!(Speaker::open().is_err());
}
