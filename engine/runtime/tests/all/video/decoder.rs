use plana_runtime::video::{VideoClip, VideoDecoder, VideoPicture};

use super::{FRAME_US, cooked_with_size, two_colors};

/// Compression moves flat colors by a few steps.
fn assert_color(picture: &VideoPicture, expected: [u8; 3]) {
    let planes = [
        (&picture.brightness, 64 * 64),
        (&picture.chroma_blue, 32 * 32),
        (&picture.chroma_red, 32 * 32),
    ];
    for ((plane, pixels), expected) in planes.into_iter().zip(expected) {
        assert_eq!(plane.len(), pixels);
        assert!(plane.iter().all(|pixel| pixel.abs_diff(expected) <= 6));
    }
}
const RED: [u8; 3] = [63, 102, 240];
const BLUE: [u8; 3] = [32, 240, 118];

#[test]
fn the_frame_due_at_a_time_is_shown_and_restart_begins_again() {
    let mut decoder = VideoDecoder::new(two_colors()).unwrap();
    assert!(decoder.picture().is_none());

    assert!(decoder.advance_to(0).unwrap());
    let red = decoder.picture().unwrap();
    assert_eq!((red.width, red.height), (64, 64));
    assert_color(red, RED);
    assert!(!decoder.advance_to(FRAME_US - 1).unwrap());

    assert!(decoder.advance_to(5 * FRAME_US).unwrap());
    assert_color(decoder.picture().unwrap(), BLUE);
    assert!(!decoder.advance_to(6 * FRAME_US - 1).unwrap());

    decoder.restart();
    assert!(decoder.advance_to(0).unwrap());
    assert_color(decoder.picture().unwrap(), RED);
}

#[test]
fn a_picture_of_another_size_than_the_clip_is_refused() {
    let clip = VideoClip::parse(&cooked_with_size(32, 32)).unwrap();
    let mut decoder = VideoDecoder::new(clip).unwrap();
    assert!(decoder.advance_to(0).is_err());
    assert!(decoder.picture().is_none());
}
