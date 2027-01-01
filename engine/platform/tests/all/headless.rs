use plana_core::error::ErrorCode;
use plana_core::input::{InputFrame, KeyCode, PointerShape, TextEdit, TextInputFrame};
use plana_platform::platform::{
    FileAsker, Platform, PlatformConfig, TextInputArea, TextInputState, encode_bmp_rgb24,
};

use crate::holding;

fn headless() -> Platform {
    Platform::new(PlatformConfig::default()).expect("a headless platform always starts")
}

#[test]
fn injected_frames_show_what_went_down_and_up() {
    let mut platform = headless();
    platform.inject_input(holding(&[KeyCode::Space, KeyCode::KeyW]));
    platform.inject_input(holding(&[KeyCode::Space]));
    platform.inject_input(holding(&[]));

    let first = platform.poll_events(0, 1.0 / 60.0);
    assert!(first.is_key_down(KeyCode::Space));
    assert!(first.was_key_pressed(KeyCode::Space));
    assert!(!first.was_key_released(KeyCode::Space));

    let second = platform.poll_events(1, 1.0 / 60.0);
    assert!(second.is_key_down(KeyCode::Space));
    assert!(!second.was_key_pressed(KeyCode::Space));
    assert!(second.was_key_released(KeyCode::KeyW));

    let third = platform.poll_events(2, 1.0 / 60.0);
    assert!(!third.is_key_down(KeyCode::Space));
    assert!(third.was_key_released(KeyCode::Space));
}

#[test]
fn a_key_pressed_and_released_between_two_polls_still_shows_its_press() {
    let mut tap = InputFrame::default();
    tap.keys.record(KeyCode::Space, true);
    tap.keys.record(KeyCode::Space, false);
    let mut platform = headless();
    platform.inject_input(tap);
    platform.inject_input(InputFrame::default());

    let polled = platform.poll_events(0, 1.0 / 60.0);
    assert!(polled.was_key_pressed(KeyCode::Space));
    assert!(polled.was_key_released(KeyCode::Space));
    assert!(!polled.is_key_down(KeyCode::Space));
    let next = platform.poll_events(1, 1.0 / 60.0);
    assert!(!next.was_key_pressed(KeyCode::Space));
    assert!(!next.was_key_released(KeyCode::Space));
}

#[test]
fn injected_game_input_plays_in_place_of_the_devices_and_lets_go_at_the_end() {
    let mut platform = headless();
    platform.inject_game_input(holding(&[KeyCode::KeyW]));
    platform.inject_input(holding(&[KeyCode::Space]));

    let devices = platform.poll_events(7, 0.1);
    assert!(devices.is_key_down(KeyCode::Space));
    assert!(!devices.is_key_down(KeyCode::KeyW));
    let played = platform.take_game_input(&devices);
    assert!(played.for_game);
    assert_eq!(played.tick, 7);
    assert!(played.was_key_pressed(KeyCode::KeyW));
    assert!(!played.is_key_down(KeyCode::Space));

    let devices = platform.poll_events(8, 0.1);
    let after = platform.take_game_input(&devices);
    assert!(!after.for_game);
    assert!(after.was_key_released(KeyCode::KeyW));
    let devices = platform.poll_events(9, 0.1);
    assert!(
        !platform
            .take_game_input(&devices)
            .was_key_released(KeyCode::KeyW)
    );
}

#[test]
fn a_new_play_forgets_injected_keys_and_gamepads_but_not_the_devices() {
    let mut platform = headless();
    let mut held = holding(&[KeyCode::Space]);
    held.player_gamepads[1]
        .keys
        .down
        .insert(KeyCode::GamepadSouth);
    platform.inject_input(holding(&[KeyCode::KeyW]));
    let devices = platform.poll_events(0, 0.1);
    for first in [true, false, true] {
        platform.inject_game_input(held.clone());
        let frame = platform.take_game_input(&devices);
        assert_eq!(frame.was_key_pressed(KeyCode::Space), first);
        assert_eq!(
            frame.player_gamepads[1]
                .keys
                .pressed
                .contains(KeyCode::GamepadSouth),
            first
        );
        if !first {
            platform.inject_game_input(InputFrame::default());
            platform.reset_game_input();
        }
    }
    platform.inject_input(holding(&[KeyCode::KeyW]));
    assert!(!platform.poll_events(1, 0.1).was_key_pressed(KeyCode::KeyW));
}

#[test]
fn without_a_window_there_is_no_full_screen_and_the_clipboard_holds_text_only() {
    let mut platform = headless();
    platform.set_window_full_screen(true);
    assert!(!platform.is_window_full_screen());
    assert!(!platform.consume_screenshot_key_press());
    platform.set_clipboard_text("copied");
    assert_eq!(platform.clipboard_text(), "copied");
    let refused = platform
        .copy_image_to_clipboard(1, 1, &[0; 4], &[])
        .expect_err("no window");
    assert_eq!(refused.code, ErrorCode::Refused);
}

#[test]
fn the_pointer_keeps_a_shape_only_while_someone_asks_for_it() {
    let mut platform = headless();
    let mut shape_after_poll = |asked: &[PointerShape]| {
        for shape in asked {
            platform.ask_pointer_shape(*shape);
        }
        platform.poll_events(0, 0.1);
        platform.pointer_shape()
    };
    // The game around which the Editor lies has no wish of its own.
    let asked = [PointerShape::ResizeDown, PointerShape::Arrow];
    assert_eq!(shape_after_poll(&asked), PointerShape::ResizeDown);
    assert_eq!(shape_after_poll(&[]), PointerShape::Arrow);
}

#[test]
fn what_follows_enter_waits_for_the_next_frame() {
    let mut platform = headless();
    platform.inject_text_input("lost while no field takes text");
    platform.set_text_input(&TextInputState {
        area: Some(TextInputArea::default()),
        ..TextInputState::default()
    });
    platform.inject_text_input("a");
    platform.inject_text_input("b");
    platform.inject_text_edit_key(KeyCode::Enter, false);
    platform.inject_text_input("c");

    let first = platform.take_text_input().edits;
    assert_eq!(first[0], TextEdit::Typed("ab".to_owned()));
    assert!(matches!(
        first[1..],
        [TextEdit::Key {
            key: KeyCode::Enter,
            ..
        }]
    ));
    assert_eq!(
        platform.take_text_input().edits,
        [TextEdit::Typed("c".to_owned())]
    );
    assert_eq!(platform.take_text_input(), TextInputFrame::default());
}

#[test]
fn a_clipboard_bitmap_is_bottom_up_with_24_bits() {
    #[rustfmt::skip]
    let rgba = [
        255, 0, 0, 255, /**/ 0, 255, 0, 255,
        0, 0, 255, 255, /**/ 255, 255, 255, 255,
    ];
    let bmp = encode_bmp_rgb24(2, 2, &rgba).expect("an image");
    let (header, pixels) = bmp.split_at(54);
    assert_eq!(&header[..2], b"BM");
    assert_eq!(header[28], 24);
    assert_eq!(
        pixels,
        [255, 0, 0, 255, 255, 255, 0, 0, 0, 0, 255, 0, 255, 0, 0, 0]
    );
    assert_eq!(encode_bmp_rgb24(3, 2, &rgba), None);
}

#[test]
fn files_given_to_the_window_are_taken_once_and_oldest_first() {
    let mut platform = headless();
    platform.inject_opened_file("/art/rock.glb");
    platform.inject_opened_file("/art/grass.png");
    assert_eq!(
        platform.take_opened_files(),
        ["/art/rock.glb", "/art/grass.png"]
    );
    assert_eq!(platform.take_opened_files(), Vec::<String>::new());
    assert!(
        !platform.show_open_file_dialog(FileAsker::Import, "Models", "glb"),
        "there is no window"
    );
    assert!(platform.has_window_focus());
}
