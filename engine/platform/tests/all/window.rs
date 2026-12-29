use plana_core::input::PointerShape;
use plana_core::logging::capture;
use plana_platform::platform::{Platform, PlatformConfig, PlatformMode};

use crate::sdl_alone;

#[test]
fn a_system_without_other_pointers_keeps_its_own_and_the_window_goes_on() {
    let _alone = sdl_alone();
    sdl3::hint::set("SDL_VIDEO_DRIVER", "dummy");
    let mut platform = Platform::new(PlatformConfig {
        mode: PlatformMode::Window,
        ..PlatformConfig::default()
    })
    .expect("a window on the dummy driver");
    for shape in [PointerShape::ResizeAcross, PointerShape::ResizeDown] {
        let ((), logged) = capture(|| {
            platform.ask_pointer_shape(shape);
            platform.poll_events(1, 1.0 / 60.0);
        });
        assert_eq!(platform.pointer_shape(), shape);
        let [(_, line)] = &logged[..] else {
            panic!("one line, not {logged:?}");
        };
        assert!(line.contains("has no pointer for"), "{line}");
    }
    platform.poll_events(2, 1.0 / 60.0);
    assert_eq!(platform.pointer_shape(), PointerShape::Arrow);
    assert!(!platform.should_quit());
}
