use std::mem::offset_of;

use plana_asset::format::ContainerHeader;
use plana_audio::Sound;
use plana_cooker::audio::DecodedAudio;
use plana_core::AUDIO_SAMPLE_RATE_HZ;
use plana_runtime::video::VideoClip;

use super::{FRAME_US, NO_SOUND, TWO_COLORS, cook, cooked_with_size, two_colors};

fn sound_frames(clip: VideoClip) -> u64 {
    Sound::parse(clip.sound).unwrap().frame_count()
}

#[test]
fn a_cooked_video_keeps_every_frame_with_its_time() {
    let clip = two_colors();
    assert_eq!((clip.header.width, clip.header.height), (64, 64));
    assert_eq!(clip.header.duration_us, 8 * FRAME_US);
    let times: Vec<u64> = clip.frames.iter().map(|frame| frame.time_us).collect();
    let expected: Vec<u64> = (0..8).map(|frame| frame * FRAME_US).collect();
    assert_eq!(times, expected);
    assert!((0..8).all(|frame| !clip.frame_bytes(frame).is_empty()));
}

#[test]
fn the_sound_is_as_long_as_the_video() {
    let second = AUDIO_SAMPLE_RATE_HZ;
    let sound = |channels, frames: u32| DecodedAudio {
        channels,
        samples: vec![0.25; (channels * frames) as usize],
    };
    for sound in [NO_SOUND, sound(2, 3 * second), sound(1, second / 4)] {
        let clip = VideoClip::parse(&cook(TWO_COLORS, &sound)).unwrap();
        assert_eq!(sound_frames(clip), u64::from(second));
    }
}

#[test]
fn a_file_that_is_no_whole_video_is_refused() {
    assert!(VideoClip::parse(TWO_COLORS).is_err());
    assert!(VideoClip::parse(&cooked_with_size(16384, 64)).is_err());
    assert!(VideoClip::parse(&cooked_with_size(63, 64)).is_err());
    let whole = cook(TWO_COLORS, &NO_SOUND);
    for place in 0..whole.len() {
        assert!(VideoClip::parse(&whole[..place]).is_err(), "{place}");
        let mut damaged = whole.clone();
        damaged[place] ^= 1;
        // The hash of the source, which the cooker reads, is not one of the file.
        let is_source_hash = place.wrapping_sub(offset_of!(ContainerHeader, source_hash)) < 16;
        assert_eq!(
            VideoClip::parse(&damaged).is_ok(),
            is_source_hash,
            "{place}"
        );
    }
}
