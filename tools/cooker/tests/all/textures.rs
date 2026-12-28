use std::fs;
use std::io::Cursor;
use std::path::Path;

use bytemuck::cast_slice;
use plana_asset::format::{PixelFormat, TextureHeader, chunk};
use plana_asset::texture::Texture;
use plana_cooker::texture::{
    DecodedImage, ImageCookSummary, Pixels, TextureSemantic, cook_decoded_texture, cook_image_file,
    decode_image, is_image_extension,
};
use plana_core::error::{ErrorCode, Result};
use plana_core::uuid::Uuid;
use rustbcx::bc7decomp::unpack_bc7;
use rustbcx::rgbcx::unpack_bc5;

use crate::{ContentFolder, assert_fails, content, read_chunk};

const STAR: &str = "particles/textures/sparkle_star.png";
const STAR_KEY: &str = "engine://particles/textures/sparkle_star.png";

fn cook_image(folder: &ContentFolder, input: &Path, key: &str) -> Result<ImageCookSummary> {
    cook_image_file(input, &folder.cooked(), Some(key), false, false)
}

#[test]
fn a_panorama_keeps_its_brightness() {
    let folder = ContentFolder::new();
    // Radiance RGBE: a mantissa byte / 256 * 2^(exponent byte - 128), so every pixel is (8, 4, 2).
    let mut file = b"#?RADIANCE\nFORMAT=32-bit_rle_rgbe\n\n-Y 2 +X 4\n".to_vec();
    file.extend([0x80, 0x40, 0x20, 0x84].repeat(8));
    let source = folder.write("sky.hdr", file);
    cook_image(&folder, &source, "engine://sky/test").unwrap();

    let sky = folder.load::<Texture>("engine://sky/test");
    assert_eq!(sky.header.pixel_format, PixelFormat::Rgba16Float);
    assert_eq!(sky.header.mip_levels, 3);
    let halves: &[u16] = &bytemuck::pod_collect_to_vec(&sky.mips[0].pixels);
    assert_eq!(halves, [0x4800, 0x4400, 0x4000, 0x3C00].repeat(8));
}

#[test]
fn an_image_becomes_a_texture_under_its_key() {
    let folder = ContentFolder::new();
    let source = content().join(STAR);
    assert!(is_image_extension(".png"));
    assert!(!is_image_extension(".gltf"));

    let summary = cook_image(&folder, &source, STAR_KEY).unwrap();
    assert_eq!((summary.width, summary.height), (64, 64));
    let again = cook_image_file(&source, &folder.cooked(), None, false, false).unwrap();
    assert_eq!(again.key, "engine://textures/sparkle_star.png");
    assert!(again.file.skipped_up_to_date);
    let no_root = cook_image(&folder, &source, "textures/sparkle_star");
    let error = assert_fails(no_root, "content root");
    assert_eq!(error.code, ErrorCode::InvalidData);

    let texture = folder.load::<Texture>(STAR_KEY);
    assert_eq!(texture.header.width, 64);
    assert_eq!(texture.header.mip_levels, 7);
}

#[test]
fn a_game_has_cooked_files_of_its_own_next_to_the_engines() {
    let folder = ContentFolder::new();
    let source = content().join(STAR);
    cook_image(&folder, &source, STAR_KEY).unwrap();
    let game_cooked = folder.path("game/cooked");
    cook_image_file(&source, &game_cooked, Some("game://ui/star"), false, false).unwrap();

    let assets = folder.assets();
    assets
        .load_manifest("game/cooked/asset_manifest.json")
        .unwrap();
    let path_of = |key: &str| assets.cooked_path(key).unwrap();
    assert!(path_of("game://ui/star").starts_with("game/cooked/"));
    assert!(path_of(STAR_KEY).starts_with("cooked/"));
    for key in ["game://ui/star", STAR_KEY] {
        assert!(assets.load_now::<Texture>(key).get().is_some());
    }
}

#[test]
fn files_that_differ_only_in_their_extension_have_each_its_own_sidecar() {
    let folder = ContentFolder::new();
    let image = folder.copy(STAR, "hero.png");
    let model = folder.copy("models/ual_mannequin/ual_mannequin.glb", "hero.glb");
    folder.write("hero.png.cook.json", r#"{"unrelated_channels": true}"#);

    cook_image(&folder, &image, "engine://hero.png").unwrap();
    // A model refuses the image's sidecar, so this fails if it reads that file.
    folder.cook_model(&model, "engine://hero.glb");
    let manifest = folder.manifest();
    let kind_of = |key: &str| manifest["assets"][key].str_or("kind", "").to_owned();
    assert_eq!(kind_of("engine://hero.png"), "Texture");
    assert_eq!(kind_of("engine://hero.glb"), "Mesh");
    assert!(manifest["models"].contains("engine://hero.glb"));
}

#[test]
fn a_compressed_cook_keeps_an_image_of_unrelated_channels_uncompressed_and_linear() {
    let folder = ContentFolder::new();
    let source = folder.copy(STAR, "noise.png");
    let cook = || {
        cook_image_file(
            &source,
            &folder.cooked(),
            Some("engine://noise"),
            false,
            true,
        )
    };

    let sidecar = folder.write("noise.png.cook.json", r#"{"unrelated_channel": true}"#);
    let error = assert_fails(cook(), "unrelated_channel");
    assert!(error.message.contains("noise.png.cook.json"));

    let misnamed = folder.path("noise.cook.json");
    fs::rename(&sidecar, &misnamed).unwrap();
    assert_fails(cook(), "noise.cook.json");
    fs::remove_file(&misnamed).unwrap();

    folder.write("noise.png.cook.json", r#"{"unrelated_channels": true}"#);
    cook().unwrap();
    let noise = folder.load::<Texture>("engine://noise");
    assert_eq!(noise.header.pixel_format, PixelFormat::Rgba8Unorm);
    assert_eq!(noise.header.is_srgb, 0);
}

fn cook_compressed(image: &DecodedImage, semantic: TextureSemantic) -> (TextureHeader, Vec<u8>) {
    let texture = cook_decoded_texture(image, semantic, Uuid::NIL, false, true).unwrap();
    let headers: Vec<TextureHeader> = read_chunk(&texture.cooked.bytes, chunk::TEXTURE_HEADER);
    let blocks = read_chunk(&texture.cooked.bytes, chunk::TEXTURE_MIP);
    (headers[0], blocks)
}

#[test]
fn a_compressed_cook_stores_color_as_bc7_normals_as_bc5_and_hdr_as_half_floats() {
    let folder = ContentFolder::new();
    let source = content().join(STAR);
    cook_image_file(&source, &folder.cooked(), Some(STAR_KEY), false, true).unwrap();
    let star = folder.load::<Texture>(STAR_KEY);
    assert_eq!(star.header.pixel_format, PixelFormat::Bc7Srgb);
    assert_eq!(star.mips.len(), 7);
    assert_eq!(star.mips[0].pixels.len(), 16 * 16 * 16);
    assert_eq!(star.mips[6].pixels.len(), 16);

    let flat = DecodedImage {
        width: 8,
        height: 8,
        pixels: Pixels::Rgba8([128, 128, 255, 255].repeat(64)),
    };
    let (normal, _) = cook_compressed(&flat, TextureSemantic::NormalMapLinear);
    assert_eq!(normal.pixel_format, PixelFormat::Bc5Unorm);
    assert_eq!(normal.is_normal_map, 1);

    let sky = DecodedImage {
        width: 4,
        height: 4,
        pixels: Pixels::Rgba32F([1.0006, 1e6, 0.0, 1.0].repeat(16)),
    };
    let (sky, bytes) = cook_compressed(&sky, TextureSemantic::HdrEnvironment);
    assert_eq!(sky.pixel_format, PixelFormat::Rgba16Float);
    // To the nearest half, and to the largest one instead of infinity.
    let halves = [0x3C01_u16, 0x7BFF, 0, 0x3C00].map(u16::to_le_bytes);
    assert_eq!(bytes[..8], halves.concat());
}

const WIDTH: usize = 28;
const HEIGHT: usize = 20;

/// Cooks a gradient, decodes its blocks and returns the largest difference in the first channels.
fn measure_block_error(
    semantic: TextureSemantic,
    format: PixelFormat,
    texel: fn(u8, u8) -> [u8; 4],
    channels: usize,
    decode: fn(&[u8; 16]) -> [[u8; 4]; 16],
) -> u8 {
    let places = (0..HEIGHT).flat_map(|y| (0..WIDTH).map(move |x| (x, y)));
    let texels: Vec<[u8; 4]> = places
        .clone()
        .map(|(x, y)| texel(x as u8, y as u8))
        .collect();
    let image = DecodedImage {
        width: WIDTH as u32,
        height: HEIGHT as u32,
        pixels: Pixels::Rgba8(cast_slice(&texels).to_vec()),
    };
    let (header, bytes) = cook_compressed(&image, semantic);
    assert_eq!(header.pixel_format, format);
    let blocks = bytes.as_chunks::<16>().0;
    assert_eq!(blocks.len(), WIDTH / 4 * HEIGHT / 4);
    let mut worst = 0;
    for ((x, y), source) in places.zip(&texels) {
        let decoded = decode(&blocks[y / 4 * (WIDTH / 4) + x / 4])[y % 4 * 4 + x % 4];
        for channel in 0..channels {
            worst = worst.max(decoded[channel].abs_diff(source[channel]));
        }
    }
    worst
}

#[test]
fn blocks_decode_to_the_image_that_they_were_made_from() {
    let color = measure_block_error(
        TextureSemantic::BaseColorSrgb,
        PixelFormat::Bc7Srgb,
        |x, y| [x * 8, y * 10, 200 - x * 4, 255 - y],
        4,
        |block| {
            let mut texels = [[0; 4]; 16];
            assert!(unpack_bc7(block, &mut texels));
            texels
        },
    );
    assert!(color <= 8, "{color}");
    let normals = measure_block_error(
        TextureSemantic::NormalMapLinear,
        PixelFormat::Bc5Unorm,
        |x, y| [x * 8, y * 10, 255, 255],
        2,
        |block| {
            let mut texels = [0; 64];
            unpack_bc5(block, &mut texels, 0, 1, 4);
            bytemuck::cast(texels)
        },
    );
    assert!(normals <= 4, "{normals}");
}

#[test]
fn a_texture_knows_whether_something_shows_through_it() {
    let noise = |texel: u32| [texel * 37, texel * 91, texel * 13].map(|value| value as u8);
    let mut texels: Vec<[u8; 4]> = (0..64)
        .map(|texel| {
            let [red, green, blue] = noise(texel);
            [red, green, blue, 255]
        })
        .collect();
    let cook = |texels: &[[u8; 4]]| {
        let image = DecodedImage {
            width: 8,
            height: 8,
            pixels: Pixels::Rgba8(texels.as_flattened().to_vec()),
        };
        cook_compressed(&image, TextureSemantic::BaseColorSrgb)
    };
    let (header, blocks) = cook(&texels);
    assert_eq!(header.is_opaque, 1);
    for block in blocks.as_chunks::<16>().0 {
        let mut decoded = [[0; 4]; 16];
        assert!(unpack_bc7(block, &mut decoded));
        assert!(decoded.iter().all(|texel| texel[3] == 255));
    }
    texels[63][3] = 254;
    assert_eq!(cook(&texels).0.is_opaque, 0);
}

#[test]
fn an_image_that_is_no_whole_number_of_blocks_stays_uncompressed() {
    for (width, height, expected) in [
        (8, 4, PixelFormat::Bc7Srgb),
        (6, 4, PixelFormat::Rgba8Srgb),
        (8, 1, PixelFormat::Rgba8Srgb),
    ] {
        let image = DecodedImage {
            width,
            height,
            pixels: Pixels::Rgba8(vec![255; (width * height * 4) as usize]),
        };
        let (header, _) = cook_compressed(&image, TextureSemantic::BaseColorSrgb);
        assert_eq!(header.pixel_format, expected, "{width}x{height}");
    }
}

#[test]
fn a_mip_averages_every_texel_of_an_uneven_image() {
    let mut pixels = vec![0; 5 * 3 * 4];
    for row in 0..3 {
        pixels[(row * 5 + 4) * 4..][..4].fill(255);
    }
    let image = DecodedImage {
        width: 5,
        height: 3,
        pixels: Pixels::Rgba8(pixels),
    };
    let semantic = TextureSemantic::LinearData;
    let texture = cook_decoded_texture(&image, semantic, Uuid::NIL, true, false).unwrap();
    let texture = Texture::read("", &texture.cooked.bytes).unwrap();
    assert_eq!(texture.mips.len(), 3);
    assert!(texture.mips[2].pixels[0] > 30);
}

#[test]
fn a_cut_off_image_is_an_error() {
    use image::ImageFormat::{Jpeg, Png, Tga};
    let picture = image::RgbImage::from_fn(64, 64, |x, y| {
        image::Rgb([x as u8 * 4, y as u8 * 4, (x * y) as u8])
    });
    for format in [Jpeg, Png, Tga] {
        let mut file = Cursor::new(Vec::new());
        picture.write_to(&mut file, format).unwrap();
        let bytes = file.into_inner();
        assert_eq!(decode_image(&bytes).unwrap().width, 64);
        let cut_off = &bytes[..bytes.len() * 6 / 10];
        assert_fails(
            decode_image(cut_off),
            "not a whole PNG, JPEG, TGA or HDR image",
        );
    }
}

#[test]
fn a_mip_of_a_normal_map_holds_whole_normals() {
    // Leans 60 degrees to the left and to the right by turns, so that their average is half as long as a normal.
    let to_byte = |part: f32| ((part * 0.5 + 0.5) * 255.0).round() as u8;
    let lean = 60_f32.to_radians();
    let texel = |side: f32| [to_byte(side * lean.sin()), 128, to_byte(lean.cos()), 255];
    let image = DecodedImage {
        width: 4,
        height: 4,
        pixels: Pixels::Rgba8([texel(-1.0), texel(1.0)].concat().repeat(8)),
    };
    let semantic = TextureSemantic::NormalMapLinear;
    let texture = cook_decoded_texture(&image, semantic, Uuid::NIL, true, false).unwrap();
    let texture = Texture::read("", &texture.cooked.bytes).unwrap();
    for (part, expected) in texture.mips[1].pixels.iter().zip([128, 128, 255]) {
        assert!(part.abs_diff(expected) <= 2, "{part} is not {expected}");
    }
}
