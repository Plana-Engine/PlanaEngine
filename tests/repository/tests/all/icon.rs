use std::fs;

use crate::files;

const ICON: &str = "engine/launch/windows/plana.ico";
/// The taskbar and the title bar, Explorer, and large views.
const DRAWN_SIZES: [u8; 4] = [16, 32, 48, 0];

#[test]
fn the_icon_has_a_drawn_image_for_each_size_that_windows_shows() {
    let icon = fs::read(files::root().join(ICON)).unwrap();
    assert_eq!(icon[..4], [0, 0, 1, 0], "{ICON} is not an icon");
    let count = usize::from(u16::from_le_bytes([icon[4], icon[5]]));
    let widths: Vec<u8> = (0..count).map(|image| icon[6 + image * 16]).collect();
    for size in DRAWN_SIZES {
        assert!(
            widths.contains(&size),
            "{ICON} has the widths {widths:?} (0 is 256) without {size}: draw each from docs/branding/plana_icon.svg"
        );
    }
}
