//! The reviewed pictures of the tests: each crate keeps its own in `tests/pictures`.

use std::path::{Path, PathBuf};

use plana_core::error::{Error, ErrorCode, Result};
use plana_platform::disk::path_text;
use plana_render::Picture;

use crate::file::{read_png, save_png};

/// Graphics devices round differently, most of all where they filter a texture. The pictures were drawn on Linux.
const LARGEST_ROUNDING: u8 = if cfg!(windows) { 3 } else { 2 };
const DIFFERENT_SHARE: f64 = if cfg!(windows) { 0.01 } else { 0.005 };

/// With this environment variable the tests replace the reviewed pictures that no longer fit.
pub const RENEW: &str = "PLANA_RENEW_PICTURES";

/// Where the pictures of failed tests lie. CI keeps them.
pub fn failed_pictures_folder() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../../target/failed_pictures")
}

/// Fails when the picture does not look like the reviewed one at this path.
#[track_caller]
pub fn assert_looks_like(picture: &Picture, reviewed: &Path) {
    let is_renewed = std::env::var_os(RENEW).is_some();
    if let Err(error) = check(picture, reviewed, &failed_pictures_folder(), is_renewed) {
        panic!("{}", error.message);
    }
}

pub fn check(picture: &Picture, reviewed: &Path, failed: &Path, is_renewed: bool) -> Result<()> {
    let name = reviewed.file_stem().unwrap_or_default().to_string_lossy();
    let (complaint, comparison) = match read_png(reviewed) {
        Err(error) if reviewed.exists() => return Err(error),
        Err(_) => ("it has no reviewed picture".to_owned(), None),
        Ok(wanted) => match complain(picture, &wanted) {
            None => return Ok(()),
            Some(complaint) => (complaint, Some(side_by_side(&wanted, picture))),
        },
    };
    if is_renewed {
        println!("{name} is renewed: {complaint}");
        return save_png(reviewed, picture, None);
    }
    let drawn = failed.join(format!("{name}.png"));
    save_png(&drawn, picture, None)?;
    let mut message = format!("{name}: {complaint}.\nDrawn: {}\n", path_text(&drawn));
    if let Some(comparison) = comparison {
        let file = failed.join(format!("{name}.compared.png"));
        save_png(&file, &comparison, None)?;
        message += &format!(
            "Reviewed, drawn and 16 times their difference: {}\n",
            path_text(&file)
        );
    }
    message += &format!("If it should look so: run the test with {RENEW}=1 and review the file.");
    Err(Error::new(ErrorCode::InvalidData, message))
}

fn complain(drawn: &Picture, wanted: &Picture) -> Option<String> {
    let sizes = [drawn, wanted].map(|picture| (picture.width, picture.height));
    if sizes[0] != sizes[1] {
        return Some(format!("its size is {:?}, not {:?}", sizes[0], sizes[1]));
    }
    let differences = pixels(drawn).zip(pixels(wanted)).map(|(a, b)| {
        let channels = a.iter().zip(b);
        channels.map(|(a, b)| a.abs_diff(*b)).max().unwrap_or(0)
    });
    let too_large = differences.filter(|difference| *difference > LARGEST_ROUNDING);
    let (count, largest) = too_large.fold((0_u32, 0), |(count, largest), difference| {
        (count + 1, difference.max(largest))
    });
    let share = f64::from(count) / f64::from(wanted.width * wanted.height);
    (share > DIFFERENT_SHARE).then(|| {
        let percent = share * 100.0;
        format!("{percent:.2} % of the pixels look different, by up to {largest} of 255")
    })
}

fn pixels(picture: &Picture) -> impl Iterator<Item = &[u8; 4]> {
    picture.rgba8.as_chunks().0.iter()
}

/// Pictures of different sizes start at the top left.
fn side_by_side(wanted: &Picture, drawn: &Picture) -> Picture {
    let (width, height) = (
        wanted.width.max(drawn.width),
        wanted.height.max(drawn.height),
    );
    let at = |picture: &Picture, x: u32, y: u32| -> [u8; 4] {
        if x >= picture.width || y >= picture.height {
            return [0, 0, 0, 255];
        }
        picture.rgba8.as_chunks().0[(y * picture.width + x) as usize]
    };
    let mut rgba8 = Vec::with_capacity((width * height * 12) as usize);
    for y in 0..height {
        rgba8.extend((0..width).flat_map(|x| at(wanted, x, y)));
        rgba8.extend((0..width).flat_map(|x| at(drawn, x, y)));
        rgba8.extend((0..width).flat_map(|x| {
            let (a, b) = (at(wanted, x, y), at(drawn, x, y));
            let [red, green, blue] = [0, 1, 2].map(|i| a[i].abs_diff(b[i]).saturating_mul(16));
            [red, green, blue, 255]
        }));
    }
    Picture {
        width: width * 3,
        height,
        rgba8,
    }
}
