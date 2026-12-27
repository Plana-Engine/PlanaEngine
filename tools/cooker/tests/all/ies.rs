use plana_asset::format::PixelFormat;
use plana_asset::texture::Texture;
use plana_cooker::ies::{
    IesProfile, bake_ies_profile_image, parse_ies_profile, sample_ies_profile,
};
use plana_cooker::texture::{Pixels, cook_image_file, is_image_extension};
use plana_core::error::ErrorCode;

use crate::{ContentFolder, assert_fails, content};

fn assert_samples(profile: &IesProfile, samples: &[(f32, f32, f32)]) {
    for &(vertical_deg, horizontal_deg, candela) in samples {
        let sample = sample_ies_profile(profile, vertical_deg, horizontal_deg);
        assert_eq!(sample, candela, "at {vertical_deg}, {horizontal_deg}");
    }
}

fn quarter_circle() -> IesProfile {
    let text = "IESNA:LM-63-2002\r\n[TEST] quadrant\r\nTILT=INCLUDE\r\n1\r\n2\r\n0 90\r\n1 1\r\n\
                1 -1 2 3 2 1 2 0 0 0\r\n1 1 100\r\n0 45 90\r\n0 90\r\n100 50 0\r\n200 100 0\r\n";
    parse_ies_profile(text).unwrap()
}

#[test]
fn a_profile_folds_its_symmetry() {
    let quarter = quarter_circle();
    assert_eq!(quarter.vertical_angles_deg.len(), 3);
    assert_eq!(quarter.horizontal_angles_deg.len(), 2);
    let samples = [
        (0.0, 0.0, 200.0),
        (0.0, 90.0, 400.0),
        (0.0, 45.0, 300.0),
        (22.5, 0.0, 150.0),
        (67.5, 90.0, 100.0),
        (0.0, 180.0, 200.0),
        (0.0, 270.0, 400.0),
        (0.0, 135.0, 300.0),
        (0.0, -90.0, 400.0),
        (120.0, 0.0, 0.0),
    ];
    assert_samples(&quarter, &samples);

    let back_half = "IESNA:LM-63-2002\r\nTILT=NONE\r\n\
        1 -1 1 2 3 1 2 0 0 0\r\n1 1 100\r\n0 90\r\n90 180 270\r\n100 0\r\n200 0\r\n300 0\r\n";
    let samples = [
        (0.0, 90.0, 100.0),
        (0.0, 135.0, 150.0),
        (0.0, 0.0, 200.0),
        (0.0, 45.0, 150.0),
        (0.0, 315.0, 250.0),
    ];
    assert_samples(&parse_ies_profile(back_half).unwrap(), &samples);

    let half = "TILT=NONE\n1 -1 1 2 3 1 2 0 0 0\n1 1 100\n0 90\n0 90 180\n10 0\n20 0\n30 0\n";
    let samples = [(0.0, 270.0, 20.0), (0.0, 225.0, 25.0)];
    assert_samples(&parse_ies_profile(half).unwrap(), &samples);

    let round = "TILT=NONE\n1 -1 1 2 1 1 2 0 0 0\n1 1 100\n0 90\n0\n8 2\n";
    let round = parse_ies_profile(round).unwrap();
    assert_samples(&round, &[(45.0, 123.0, 5.0)]);
    assert_eq!(bake_ies_profile_image(&round).height, 1);
}

#[test]
fn the_baked_image_has_the_brightest_direction_at_one() {
    let image = bake_ies_profile_image(&quarter_circle());
    assert_eq!((image.width, image.height), (128, 64));
    let Pixels::Rgba32F(pixels) = &image.pixels else {
        panic!("a profile is baked to float");
    };
    assert_eq!(pixels.len(), 128 * 64 * 4);
    let texel = |column: usize, row: usize| pixels[(row * 128 + column) * 4];
    assert!((0.95..=1.0).contains(&texel(0, 16)));
    assert!((0.49..0.53).contains(&texel(0, 0)));
    assert_eq!(texel(127, 16), 0.0);
    assert_eq!(pixels[3], 1.0);
}

#[test]
fn a_profile_that_cannot_be_read_says_why() {
    let refuses = |text: &str, expected: &str| {
        let error = assert_fails(parse_ies_profile(text), expected);
        assert_eq!(error.code, ErrorCode::InvalidData);
    };
    refuses("IESNA:LM-63-2002\n1 2 3\n", "TILT");
    refuses("TILT=NONE", "nothing after");
    refuses("TILT=lamp.tlt\n", "separate tilt file");
    for count in ["1e30", "1e19", "nan", "-1"] {
        refuses(&format!("TILT=INCLUDE\n1 {count} 0 0\n"), "TILT=INCLUDE");
    }
    for count in ["1e30", "2e9", "nan"] {
        let rest = "1 2 0 0 0\n1 1 100\n0 90\n0\n8 2\n";
        refuses(&format!("TILT=NONE\n1 -1 1 {count} 1 {rest}"), "");
        refuses(&format!("TILT=NONE\n1 -1 1 2 {count} {rest}"), "");
    }
    refuses(
        "TILT=NONE\n1 -1 1 3 1 1 2 0 0 0\n1 1 100\n0 nan 90\n0\n8 4 2\n",
        "",
    );
    refuses(
        "TILT=NONE\n1 -1 1 2 1 1 2 0 0 0\n1 1 100\n0 90\n0\nnan 2\n",
        "",
    );
    refuses("TILT=INCLUDE\n1\n3\n0 10\n", "TILT=INCLUDE");
    refuses("TILT=NONE\n1 -1 1 2\n", "header numbers");
    refuses(
        "TILT=NONE\n1 -1 1 1 1 1 2 0 0 0\n1 1 100\n0\n0\n1\n",
        "at least 2",
    );
    for (rest, expected) in [
        ("2 2 0 0 0\n1 1 100\n0 90\n0\n1 0\n", "type 2"),
        ("1 2 0 0 0\n1 1 100\n0 90\n0\n1\n", "cut short"),
        ("1 2 0 0 0\n1 1 100\n90 0\n0\n1 0\n", "ascending"),
        ("1 2 0 0 0\n1 1 100\n0 90\n0\n0 0\n", "zero"),
        ("1 2 0 0 0\n1 1 100\n0 90\n0\n1 x\n", "cut short"),
    ] {
        refuses(&format!("TILT=NONE\n1 -1 1 2 1 {rest}"), expected);
    }
}

#[test]
fn an_ies_file_becomes_a_linear_lookup_texture_without_mips() {
    let folder = ContentFolder::new();
    assert!(is_image_extension(".ies"));
    let key = "engine://lights/ies/downlight.ies";
    let source = content().join("lights/ies/downlight.ies");
    let summary = cook_image_file(&source, &folder.cooked(), Some(key), false, false).unwrap();
    assert_eq!((summary.width, summary.height), (128, 1));
    let texture = folder.load::<Texture>(key);
    assert_eq!(texture.header.pixel_format, PixelFormat::Rgba16Float);
    assert_eq!(texture.header.mip_levels, 1);

    let broken = folder.write("broken.ies", "IESNA:LM-63-2002\nno tilt line\n");
    let refused = cook_image_file(&broken, &folder.cooked(), None, false, false);
    let error = assert_fails(refused, "broken.ies");
    assert!(error.message.contains("TILT"));
}
