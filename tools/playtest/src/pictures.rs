//! What a test asks of a picture.

use std::ops::Range;
use std::path::Path;

use plana_render::Picture;

/// The brightness as an eye sees it, from 0 to 1.
fn luma([red, green, blue]: [u8; 3]) -> f64 {
    let weighed = 0.2126 * f64::from(red) + 0.7152 * f64::from(green) + 0.0722 * f64::from(blue);
    weighed / 255.0
}

pub fn pixel(picture: &Picture, x: u32, y: u32) -> [u8; 3] {
    let first = ((y * picture.width + x) * 4) as usize;
    [0, 1, 2].map(|channel| picture.rgba8[first + channel])
}

/// The pixels of these columns and rows.
pub fn pixels(
    picture: &Picture,
    columns: Range<u32>,
    rows: Range<u32>,
) -> impl Iterator<Item = [u8; 3]> {
    rows.flat_map(move |y| columns.clone().map(move |x| pixel(picture, x, y)))
}

pub fn mean_luma_of(picture: &Picture, columns: Range<u32>, rows: Range<u32>) -> f64 {
    let count = f64::from(columns.end - columns.start) * f64::from(rows.end - rows.start);
    pixels(picture, columns, rows).map(luma).sum::<f64>() / count
}

pub fn mean_luma(picture: &Picture) -> f64 {
    mean_luma_of(picture, 0..picture.width, 0..picture.height)
}

#[track_caller]
pub fn assert_looks_like(picture: &Picture, name: &str) {
    let folder = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/pictures");
    plana_pictures::reviewed::assert_looks_like(picture, &folder.join(name));
}
