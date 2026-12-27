use std::fs;
use std::io::Cursor;

use image::{ImageBuffer, ImageFormat, Luma, Rgb};
use plana_asset::format::TerrainHeader;
use plana_asset::terrain::Terrain;
use plana_cooker::terrain::{TerrainDescription, make_terrain, parse_description};

use crate::{ContentFolder, run_cooker};

const HEADER: TerrainHeader = TerrainHeader {
    sample_count_x: 65,
    sample_count_z: 129,
    cell_size_m: 1.0,
    lowest_m: -2.0,
    highest_m: 12.0,
};

fn height(x: u32, z: u32) -> u16 {
    let share = 0.5 + 0.5 * (x as f32 * 0.13).sin() * (z as f32 * 0.09).cos();
    (share * 65535.0).round() as u16
}

/// The first ground material changes to the second from West to East.
fn layers(x: u32, _z: u32) -> [u8; 3] {
    let second = (x * 255 / 64) as u8;
    [255 - second, second, 0]
}

fn heights_png() -> Vec<u8> {
    let image = ImageBuffer::from_fn(HEADER.sample_count_x, HEADER.sample_count_z, |x, z| {
        Luma([height(x, z)])
    });
    let mut png = Cursor::new(Vec::new());
    image.write_to(&mut png, ImageFormat::Png).unwrap();
    png.into_inner()
}

fn layers_png(width: u32, height: u32) -> Vec<u8> {
    let image = ImageBuffer::from_fn(width, height, |x, z| Rgb(layers(x, z)));
    let mut png = Cursor::new(Vec::new());
    image.write_to(&mut png, ImageFormat::Png).unwrap();
    png.into_inner()
}

#[test]
fn a_cooked_terrain_keeps_the_heights_and_layers_of_its_images() {
    let folder = ContentFolder::new();
    let input = folder.write(
        "hills.terrain.json",
        r#"{"CellSizeM": 1.0, "LowestM": -2, "HighestM": 12}"#,
    );
    folder.write("hills.terrain.heights.png", heights_png());
    folder.write("hills.terrain.layers.png", layers_png(65, 129));
    let stamp = folder.path("hills.stamp");
    let args = [
        "--input",
        input.to_str().unwrap(),
        "--output",
        folder.cooked().to_str().unwrap(),
        "--prefix",
        "engine://hills.terrain.json",
        "--stamp",
        stamp.to_str().unwrap(),
    ]
    .map(str::to_owned);
    assert_eq!(run_cooker(&args.each_ref().map(String::as_str)), 0);
    let files_read = fs::read_to_string(folder.path("hills.stamp.d")).unwrap();
    assert!(files_read.contains("hills.terrain.heights.png"));
    assert!(files_read.contains("hills.terrain.layers.png"));

    let cooked = folder.load::<Terrain>("engine://hills.terrain.json");
    assert_eq!(cooked.header, HEADER);
    let samples =
        (0..HEADER.sample_count_z).flat_map(|z| (0..HEADER.sample_count_x).map(move |x| (x, z)));
    assert_eq!(cooked.heights.len(), 65 * 129);
    for (index, (x, z)) in samples.enumerate() {
        assert_eq!(cooked.heights[index], height(x, z));
        let [first, second, third] = layers(x, z);
        let weights = u32::from_le_bytes([first, second, third, 0]);
        assert_eq!(cooked.layer_weights_rgba8[index], weights);
    }
}

#[test]
fn images_that_do_not_make_a_terrain_are_refused() {
    let hills = TerrainDescription {
        cell_size_m: 1.0,
        lowest_m: -2.0,
        highest_m: 12.0,
    };
    make_terrain(&hills, &heights_png(), None).unwrap();
    let with_8_bits = layers_png(65, 129);
    assert!(make_terrain(&hills, &with_8_bits, None).is_err());
    let of_another_size = layers_png(129, 65);
    assert!(make_terrain(&hills, &heights_png(), Some(&of_another_size)).is_err());
    assert!(parse_description(br#"{"CellSizeM": 1.0, "LowestM": 0}"#).is_err());
}
