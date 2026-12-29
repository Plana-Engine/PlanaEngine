use std::path::Path;

use plana_core::json_object;
use plana_pictures::file::{METADATA_KEY, read_png, read_png_metadata, save_png};
use plana_pictures::reviewed::check;
use plana_render::Picture;

/// 20 x 10 pixels, of which the first ones have another color.
fn gray_but_for(count: usize, color: u8) -> Picture {
    let pixels = (0..200).map(|index| if index < count { color } else { 100 });
    Picture {
        width: 20,
        height: 10,
        rgba8: pixels.flat_map(|gray| [gray, gray, gray, 255]).collect(),
    }
}

#[test]
fn a_picture_fits_the_reviewed_one_but_for_rounding_and_single_pixels() {
    let folder = tempfile::tempdir().unwrap();
    let (reviewed, failed) = (folder.path().join("box.png"), folder.path().join("failed"));
    save_png(&reviewed, &gray_but_for(0, 0), None).unwrap();
    let check = |picture: &Picture| check(picture, &reviewed, &failed, false, || true);

    check(&gray_but_for(200, 102)).unwrap();
    check(&gray_but_for(1, 255)).unwrap();
    assert!(!failed.exists());

    let message = check(&gray_but_for(18, 110)).unwrap_err().message;
    assert!(message.contains("9.00 % of the pixels"), "{message}");
    assert!(message.contains("by up to 10 of 255"), "{message}");
    assert_eq!(
        read_png(&failed.join("box.png")).unwrap(),
        gray_but_for(18, 110)
    );
    let compared = read_png(&failed.join("box.compared.png")).unwrap();
    assert_eq!((compared.width, compared.height), (60, 10));
    let first_pixels = [0, 20, 40, 58].map(|x| compared.rgba8[x * 4]);
    assert_eq!(first_pixels, [100, 110, 160, 0]);
}

#[test]
fn water_may_look_a_little_different_on_a_graphics_card() {
    let folder = tempfile::tempdir().unwrap();
    let reviewed = folder.path().join("sea_to_the_horizon.png");
    let failed = folder.path().join("failed");
    save_png(&reviewed, &gray_but_for(0, 0), None).unwrap();
    let check = |picture: &Picture, on_a_card| check(picture, &reviewed, &failed, false, on_a_card);

    let glints = gray_but_for(34, 130);
    check(&glints, || true).unwrap();
    check(&glints, || false).unwrap_err();
    check(&gray_but_for(35, 130), || true).unwrap_err();
    let message = check(&gray_but_for(1, 140), || true).unwrap_err().message;
    assert!(message.contains("0.50 % by more than 32"), "{message}");
}

#[test]
fn a_picture_of_another_size_does_not_fit() {
    let folder = tempfile::tempdir().unwrap();
    let reviewed = folder.path().join("box.png");
    save_png(&reviewed, &gray_but_for(0, 0), None).unwrap();
    let mut smaller = gray_but_for(0, 0);
    smaller.height = 5;
    smaller.rgba8.truncate(20 * 5 * 4);
    let message = check(&smaller, &reviewed, folder.path(), false, || true).unwrap_err();
    assert!(message.message.contains("its size is (20, 5)"));
}

#[test]
fn only_pictures_that_do_not_fit_are_renewed() {
    let folder = tempfile::tempdir().unwrap();
    let reviewed = folder.path().join("box.png");
    let renew = |picture: &Picture| {
        check(picture, &reviewed, folder.path(), true, || true).unwrap();
        read_png(&reviewed).unwrap()
    };
    let first = gray_but_for(0, 0);
    assert_eq!(renew(&first), first);
    assert_eq!(renew(&gray_but_for(200, 101)), first);
    let changed = gray_but_for(50, 200);
    assert_eq!(renew(&changed), changed);
}

#[test]
fn a_png_keeps_its_metadata_and_its_pixels() {
    let folder = tempfile::tempdir().unwrap();
    let file = folder.path().join("new/picture.png");
    let metadata = json_object! { "scene": "game://scenes/무대.scene.json" };
    save_png(&file, &gray_but_for(3, 7), Some(&metadata)).unwrap();
    let text = read_png_metadata(&file).unwrap();
    assert_eq!(text, Some(metadata.to_canonical_text()));
    assert_eq!(read_png(&file).unwrap(), gray_but_for(3, 7));

    save_png(&file, &gray_but_for(3, 7), None).unwrap();
    assert_eq!(read_png_metadata(&file).unwrap(), None);

    let write_metadata_last = |file: &Path| {
        let mut encoder = png::Encoder::new(std::fs::File::create(file).unwrap(), 1, 1);
        encoder.set_color(png::ColorType::Rgb);
        let mut writer = encoder.write_header().unwrap();
        writer.write_image_data(&[10, 20, 30]).unwrap();
        let text = png::text_metadata::ITXtChunk::new(METADATA_KEY, "{}");
        writer.write_text_chunk(&text).unwrap();
    };
    write_metadata_last(&file);
    let text = read_png_metadata(&file).unwrap();
    assert_eq!(text.as_deref(), Some("{}"));
    assert_eq!(read_png(&file).unwrap().rgba8, [10, 20, 30, 255]);

    std::fs::write(&file, "not a png").unwrap();
    assert!(read_png_metadata(&file).is_err());
}
