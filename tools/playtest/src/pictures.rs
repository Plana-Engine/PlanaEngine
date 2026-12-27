//! What a test asks of a picture.

use std::fs::File;
use std::io::BufReader;
use std::ops::Range;
use std::path::Path;

use plana_render::Picture;

use crate::repository;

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

/// How far the colors lie from each other, from 0 to 1.
fn root_mean_square_difference(a: &Picture, b: &Picture) -> f64 {
    let channels = a.rgba8.iter().zip(&b.rgba8);
    let sum: f64 = channels
        .map(|(a, b)| (f64::from(a.abs_diff(*b)) / 255.0).powi(2))
        .sum();
    (sum / a.rgba8.len() as f64).sqrt()
}

fn load_png(file: &Path) -> Picture {
    let file = File::open(file).unwrap_or_else(|error| panic!("{}: {error}", file.display()));
    let mut reader = png::Decoder::new(BufReader::new(file)).read_info().unwrap();
    let mut bytes = vec![0; reader.output_buffer_size().unwrap()];
    let info = reader.next_frame(&mut bytes).unwrap();
    let rgba8 = match info.color_type {
        png::ColorType::Rgba => bytes,
        png::ColorType::Rgb => {
            let opaque = |rgb: &[u8; 3]| [rgb[0], rgb[1], rgb[2], 255];
            bytes.as_chunks::<3>().0.iter().flat_map(opaque).collect()
        }
        other => panic!("{other:?}"),
    };
    Picture {
        width: info.width,
        height: info.height,
        rgba8,
    }
}

fn save_png(file: &Path, picture: &Picture) {
    let mut encoder = png::Encoder::new(File::create(file).unwrap(), picture.width, picture.height);
    encoder.set_color(png::ColorType::Rgba);
    let mut writer = encoder.write_header().unwrap();
    writer.write_image_data(&picture.rgba8).unwrap();
}

/// Compares with the picture in the file, and leaves what was drawn under its name in `target/tmp`.
///
/// # Panics
/// When they differ by more than an eye sees.
#[track_caller]
pub fn assert_looks_like(picture: &Picture, expected: &Path) {
    // The reviewed pictures were drawn on Linux. Drivers on Windows round differently, which moves the edge of hair and
    // cloth by a pixel here and there.
    const LARGEST_DIFFERENCE: f64 = if cfg!(windows) { 0.006 } else { 0.004 };
    let folder = repository().join("target/tmp");
    std::fs::create_dir_all(&folder).unwrap();
    let name = expected.file_name().expect("a picture has a name");
    let drawn = folder.join(name);
    save_png(&drawn, picture);
    let expected = load_png(expected);
    let size = (picture.width, picture.height);
    assert_eq!(size, (expected.width, expected.height));
    let difference = root_mean_square_difference(picture, &expected);
    assert!(
        difference < LARGEST_DIFFERENCE,
        "{difference}: see {}",
        drawn.display()
    );
}
