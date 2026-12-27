//! Pictures of whole screens: letters, images, and what turns, fades and scrolls.

use std::fs::File;
use std::io::{BufReader, BufWriter};
use std::path::Path;

use plana_asset::format::{PixelFormat, TextureHeader};
use plana_asset::texture::{Mip, Texture};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::uuid::Uuid;
use plana_platform::platform::PlatformMode;
use plana_render::Picture;

use crate::arena::{Disk, Play};
use crate::graphics::open_with;

const SCREEN: &str = "game://ui/shown.ui.json";

/// Colors by their names, and the styles made of them.
fn styles() -> Json {
    let panel = |color: &str| json_object! { "BackgroundColor": color };
    let framed = |color: &str| json_object! { "BackgroundColor": color, "BorderColor": "frame" };
    let text = |size_pixels: u32, color: &str| {
        json_object! { "SizePixels": size_pixels, "Color": color }
    };
    json_object! {
        "Palette": json_object! {
            "night": vec![0.05, 0.06, 0.08, 1.0], "dusk": vec![0.08, 0.09, 0.12, 1.0],
            "violet": vec![0.12, 0.1, 0.2, 1.0], "white": vec![1.0, 1.0, 1.0, 1.0],
            "light_green": vec![0.4, 0.95, 0.5, 1.0], "sand": vec![0.95, 0.85, 0.4, 1.0],
            "brick": vec![0.75, 0.25, 0.3, 1.0], "leaf": vec![0.25, 0.55, 0.35, 1.0],
            "gold": vec![0.95, 0.75, 0.2, 1.0], "blue": vec![0.2, 0.35, 0.7, 1.0],
            "frame": vec![0.9, 0.9, 1.0, 1.0], "pure_red": vec![1.0, 0.0, 0.0, 1.0],
            "pure_green": vec![0.0, 1.0, 0.0, 1.0], "pure_blue": vec![0.0, 0.0, 1.0, 1.0],
        },
        "PanelStyles": json_object! {
            "night": panel("night"), "dusk": panel("dusk"), "brick": panel("brick"), "leaf": panel("leaf"),
            "gold": panel("gold"), "card": framed("blue"),
            "pure_red": panel("pure_red"), "pure_blue": panel("pure_blue"),
            "fade": json_object! { "BackgroundColor": "pure_red", "BackgroundEndColor": "pure_green" },
            "sliced": json_object! {
                "BackgroundColor": "violet", "Image": "game://ui/frame.png",
                "SlicePixels": vec![24.0, 24.0, 24.0, 24.0],
            },
        },
        "TextStyles": json_object! {
            "title": text(120, "white"), "health": text(72, "light_green"), "story": text(80, "sand"),
            "card": text(80, "white"),
            "outlined": json_object! {
                "SizePixels": 400, "Color": "pure_red", "OutlineColor": "pure_green", "OutlinePixels": 40,
            },
        },
    }
}

const TEXTS: &str = r#"{
  "hud.title": "PlanaEngine 한글 UI",
  "hud.health": "체력 {hp} / {max}",
  "hud.story": "다람쥐 헌 쳇바퀴에 타고파. The quick brown fox jumps over the lazy dog 0123456789",
  "card.title": "PLANA 카드",
  "bar": "ㅡ"
}"#;

/// `None` on a machine that cannot draw.
fn open(size: (u32, u32)) -> Option<Play> {
    let disk = Disk::with_menu();
    const FONT: &str = "fonts/pretendard/Pretendard-SemiBold.otf";
    let content = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../content");
    disk.write(
        &format!("engine/{FONT}"),
        std::fs::read(content.join(FONT)).unwrap(),
    );
    disk.write("game/ui/styles.json", styles().to_compact_text());
    disk.write("game/localization/ko.json", TEXTS);
    disk.write("game/localization/en.json", TEXTS);
    open_with(disk, PlatformMode::Headless, |config| {
        config.platform.window.width = size.0;
        config.platform.window.height = size.1;
    })
}

/// A node that fills the screen in this style, and the nodes in it. Of these each names its parent, or lies in the root.
fn show(play: &mut Play, style: &str, root: Json, nodes: Vec<(&str, &str, Json)>) -> Picture {
    let fills = json_object! { "Width": "100%", "Height": "100%" };
    let mut node = fills;
    for (key, value) in root.members() {
        node.set(key, value.clone());
    }
    let panel = json_object! { "Style": style };
    let root = json_object! {
        "Name": "root", "Components": json_object! { "Node": node, "Panel": panel },
    };
    let mut entities = vec![root];
    for (name, parent, mut components) in nodes {
        components.set("ChildOf", json_object! { "Parent": parent });
        entities.push(json_object! { "Name": name, "Components": components });
    }
    let screen = json_object! {
        "SchemaVersion": 5, "Screen": "shown", "Entities": Json::from(entities),
    };
    play.disk
        .write("game/ui/shown.ui.json", screen.to_compact_text());
    play.load_ui_screen(SCREEN).unwrap();
    play.frames(2);
    play.draw_settled_picture().unwrap()
}

fn parse(text: &str) -> Json {
    Json::parse(text.as_bytes()).unwrap()
}

/// The drawn picture is left beside the build for a look at it.
fn assert_looks_like(picture: &Picture, name: &str, largest_mean_difference: f64) {
    let drawn = Path::new(env!("CARGO_TARGET_TMPDIR")).join(name);
    let file = BufWriter::new(File::create(&drawn).unwrap());
    let mut encoder = png::Encoder::new(file, picture.width, picture.height);
    encoder.set_color(png::ColorType::Rgba);
    let mut writer = encoder.write_header().unwrap();
    writer.write_image_data(&picture.rgba8).unwrap();

    let folder = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/pictures");
    let file = BufReader::new(File::open(folder.join(name)).unwrap());
    let mut decoder = png::Decoder::new(file);
    decoder.set_transformations(png::Transformations::ALPHA);
    let mut reader = decoder.read_info().unwrap();
    let mut wanted = vec![0; reader.output_buffer_size().unwrap()];
    let info = reader.next_frame(&mut wanted).unwrap();
    assert_eq!((picture.width, picture.height), (info.width, info.height));
    let bytes = picture.rgba8.iter().zip(&wanted);
    let sum: f64 = bytes.map(|(a, b)| f64::from(a.abs_diff(*b))).sum();
    let difference = sum / (255.0 * wanted.len() as f64);
    println!("{name}: {difference}");
    assert!(
        difference <= largest_mean_difference,
        "{difference}: {}",
        drawn.display()
    );
}

#[test]
fn text_of_two_scripts_is_wrapped_and_aligned() {
    let Some(mut play) = open((320, 180)) else {
        return;
    };
    let text = |key: &str, style: &str, justify: &str| {
        json_object! {
            "Node": Json::object(),
            "Text": json_object! {
                "Key": key, "Style": style, "Args": json_object! { "hp": 87, "max": 100 },
            },
            "TextLayout": json_object! { "Justify": justify },
        }
    };
    let root = parse(
        r#"{"FlexDirection": "Column", "RowGap": "32px", "Padding.Left": "64px", "Padding.Right": "64px",
            "Padding.Top": "64px", "Padding.Bottom": "64px"}"#,
    );
    let nodes = vec![
        ("title", "root", text("hud.title", "title", "Center")),
        ("health", "root", text("hud.health", "health", "Right")),
        ("story", "root", text("hud.story", "story", "Left")),
    ];
    let picture = show(&mut play, "dusk", root, nodes);
    assert_looks_like(&picture, "ui_text_mixed.png", 0.002);
}

fn made_image(side: u32, paint: impl Fn(u32, u32) -> [u8; 4]) -> Texture {
    let pixels = (0..side * side).flat_map(|at| paint(at % side, at / side));
    let header = TextureHeader {
        width: side,
        height: side,
        array_layers: 1,
        mip_levels: 1,
        pixel_format: PixelFormat::Rgba8Srgb,
        is_cubemap: 0,
        is_normal_map: 0,
        is_srgb: 1,
        reserved: [0; 3],
    };
    Texture {
        header,
        mips: vec![Mip {
            level: 0,
            layer: 0,
            width: side,
            height: side,
            pixels: pixels.collect(),
        }],
        logical_path: String::new(),
        content_hash: Uuid::default(),
    }
}

#[test]
fn images_are_cut_into_nine_slices_and_a_scrolled_list_is_cut_off_at_its_box() {
    let Some(mut play) = open((480, 270)) else {
        return;
    };
    let frame = made_image(64, |x, y| {
        let (across, down) = (x.min(63 - x), y.min(63 - y));
        if across.min(down) < 4 || across.max(down) < 12 {
            [255; 4]
        } else if across.min(down) < 24 {
            [230, 170, 40, 255]
        } else {
            [0; 4]
        }
    });
    let icon = made_image(16, |x, y| match (x / 4 + y / 4) % 2 {
        0 => [40, 200, 220, 255],
        _ => [20, 40, 90, 255],
    });
    let _frame = play.assets().add_made("game://ui/frame.png", frame);
    let _icon = play.assets().add_made("game://ui/icon.png", icon);

    let framed = |width: u32, height: u32| {
        json_object! {
            "Node": json_object! {
                "Width": format!("{width}px"), "Height": format!("{height}px"), "FlexShrinkFactor": 0.0,
            },
            "Panel": json_object! { "Style": "sliced" },
        }
    };
    let list = parse(
        r#"{"Node": {"Width": "480px", "Height": "720px", "FlexDirection": "Column", "OverflowY": "Scroll",
                     "FlexShrinkFactor": 0.0},
            "ScrollPosition": {"OffsetPixels": [0.0, 90.0]}}"#,
    );
    let names: Vec<_> = (0..12)
        .map(|row| (format!("row_{row}"), format!("icon_{row}")))
        .collect();
    let mut nodes = vec![
        ("small", "root", framed(240, 240)),
        ("wide", "root", framed(520, 240)),
        ("high", "root", framed(240, 720)),
        ("list", "root", list),
    ];
    for (index, (row, icon)) in names.iter().enumerate() {
        let node = parse(
            r#"{"Height": "120px", "FlexShrinkFactor": 0.0, "Padding.Left": "12px", "Padding.Right": "12px",
                "Padding.Top": "12px", "Padding.Bottom": "12px"}"#,
        );
        let panel = json_object! { "Style": ["brick", "leaf"][index % 2] };
        nodes.push((row, "list", json_object! { "Node": node, "Panel": panel }));
        let image = json_object! {
            "Node": json_object! { "Width": "96px" },
            "ImageNode": json_object! { "Image": "game://ui/icon.png" },
        };
        nodes.push((icon, row, image));
    }
    let root = parse(
        r#"{"ColumnGap": "80px", "AlignItems": "FlexStart", "Padding.Left": "80px", "Padding.Right": "80px",
            "Padding.Top": "80px", "Padding.Bottom": "80px"}"#,
    );
    let picture = show(&mut play, "night", root, nodes);
    assert_looks_like(&picture, "ui_image_slices.png", 0.001);
}

#[test]
fn a_node_fades_and_turns_with_all_that_lies_in_it() {
    let Some(mut play) = open((480, 270)) else {
        return;
    };
    let faded = |opacity: f32| {
        json_object! {
            "Node": json_object! { "Width": "240px", "Height": "240px", "FlexShrinkFactor": 0.0 },
            "Panel": json_object! { "Style": "gold" },
            "UiOpacity": json_object! { "Value": opacity },
        }
    };
    let card = parse(
        r#"{"Node": {"Width": "560px", "Height": "320px", "FlexShrinkFactor": 0.0, "BorderPixels": 12.0,
                     "BorderRadiusPixels": [48.0, 48.0, 48.0, 48.0], "Padding.Left": "40px", "Padding.Right": "40px",
                     "Padding.Top": "40px", "Padding.Bottom": "40px"},
            "Panel": {"Style": "card"},
            "UiTransform": {"Scale": [1.25, 1.25], "Rotation": 20.0}}"#,
    );
    let nodes = vec![
        ("gone", "root", faded(0.0)),
        ("half", "root", faded(0.5)),
        ("whole", "root", faded(1.0)),
        ("card", "root", card),
        (
            "title",
            "card",
            parse(r#"{"Node": {}, "Text": {"Key": "card.title", "Style": "card"}}"#),
        ),
    ];
    let root = parse(
        r#"{"ColumnGap": "80px", "AlignItems": "Center", "Padding.Left": "120px", "Padding.Right": "120px",
            "Padding.Top": "120px", "Padding.Bottom": "120px"}"#,
    );
    let picture = show(&mut play, "night", root, nodes);
    assert_looks_like(&picture, "ui_transform_fade.png", 0.002);
}

#[test]
fn a_fill_fades_a_gauge_sweeps_like_a_clock_and_letters_get_an_outline() {
    let Some(mut play) = open((480, 270)) else {
        return;
    };
    let at = |left: u32, components: &str| {
        let node = json_object! {
            "PositionType": "Absolute", "Left": format!("{left}px"), "Top": "400px", "Width": "400px",
            "Height": "400px",
        };
        let mut components = parse(components);
        components.set("Node", node);
        components
    };
    let nodes = vec![
        ("fade", "root", at(0, r#"{"Panel": {"Style": "fade"}}"#)),
        (
            "gauge",
            "root",
            at(
                640,
                r#"{"Panel": {"Style": "pure_red"}, "UiRadialFill": {"Fraction": 0.25}}"#,
            ),
        ),
        (
            "bar",
            "root",
            at(1280, r#"{"Text": {"Key": "bar", "Style": "outlined"}}"#),
        ),
    ];
    let picture = show(&mut play, "pure_blue", Json::object(), nodes);
    let pixel = |x: u32, y: u32| {
        let first = ((y * picture.width + x) * 4) as usize;
        [0, 1, 2].map(|channel| picture.rgba8[first + channel])
    };
    let is_near = |a: [u8; 3], b: [u8; 3]| a.iter().zip(b).all(|(a, b)| a.abs_diff(b) <= 3);
    const RED: [u8; 3] = [255, 0, 0];
    const GREEN: [u8; 3] = [0, 255, 0];
    const BLUE: [u8; 3] = [0, 0, 255];
    let ([red, green, _], bottom) = (pixel(50, 101), pixel(50, 198));
    assert!(red > green + 150, "the top of the fade");
    assert!(bottom[1] > bottom[0] + 150, "the bottom of the fade");
    assert!(is_near(pixel(235, 125), RED), "the first quarter");
    assert!(is_near(pixel(185, 125), BLUE), "the last quarter");
    assert!(is_near(pixel(235, 175), BLUE), "the second quarter");
    let count = |color| {
        (100..200)
            .filter(|y| is_near(pixel(370, *y), color))
            .count()
    };
    assert!(count(RED) > 3, "the letter has {} pixels", count(RED));
    let outline = count(GREEN);
    assert!((16..=22).contains(&outline), "{outline} pixels of outline");
}
