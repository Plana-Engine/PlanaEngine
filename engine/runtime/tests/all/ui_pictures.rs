//! Pictures of whole screens: letters, images, and what turns, fades and scrolls.

use std::path::Path;

use plana_asset::texture::Texture;
use plana_core::json::Json;
use plana_core::json_object;
use plana_platform::platform::PlatformMode;
use plana_render::Picture;

use crate::arena::{Disk, Play};
use crate::graphics::open_with;

const SCREEN: &str = "game://ui/shown.ui.json";

/// Colors by their names, and the styles made of them.
fn styles() -> Json {
    let panel = |color: &str| json_object! { "background_color": color };
    let framed = |color: &str| json_object! { "background_color": color, "border_color": "frame" };
    let text = |size_pixels: u32, color: &str| {
        json_object! { "size_pixels": size_pixels, "color": color }
    };
    json_object! {
        "palette": json_object! {
            "night": vec![0.05, 0.06, 0.08, 1.0], "dusk": vec![0.08, 0.09, 0.12, 1.0],
            "violet": vec![0.12, 0.1, 0.2, 1.0], "white": vec![1.0, 1.0, 1.0, 1.0],
            "light_green": vec![0.4, 0.95, 0.5, 1.0], "sand": vec![0.95, 0.85, 0.4, 1.0],
            "brick": vec![0.75, 0.25, 0.3, 1.0], "leaf": vec![0.25, 0.55, 0.35, 1.0],
            "gold": vec![0.95, 0.75, 0.2, 1.0], "blue": vec![0.2, 0.35, 0.7, 1.0],
            "frame": vec![0.9, 0.9, 1.0, 1.0], "pure_red": vec![1.0, 0.0, 0.0, 1.0],
            "pure_green": vec![0.0, 1.0, 0.0, 1.0], "pure_blue": vec![0.0, 0.0, 1.0, 1.0],
        },
        "panel_styles": json_object! {
            "night": panel("night"), "dusk": panel("dusk"), "brick": panel("brick"), "leaf": panel("leaf"),
            "gold": panel("gold"), "card": framed("blue"),
            "pure_red": panel("pure_red"), "pure_blue": panel("pure_blue"),
            "fade": json_object! { "background_color": "pure_red", "background_end_color": "pure_green" },
            "sliced": json_object! {
                "background_color": "violet", "image": "game://ui/frame.png",
                "slice_pixels": vec![24.0, 24.0, 24.0, 24.0],
            },
        },
        "text_styles": json_object! {
            "title": text(120, "white"), "health": text(72, "light_green"), "story": text(80, "sand"),
            "card": text(80, "white"),
            "outlined": json_object! {
                "size_pixels": 400, "color": "pure_red", "outline_color": "pure_green", "outline_pixels": 40,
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
    let content = Path::new(env!("CARGO_MANIFEST_DIR")).join("../content");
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
        config.hot_reload = true;
    })
}

/// A node that fills the screen in this style, and the nodes in it. Of these each names its parent, or lies in the root.
fn show(play: &mut Play, style: &str, root: Json, nodes: Vec<(&str, &str, Json)>) -> Picture {
    let fills = json_object! { "width": "100%", "height": "100%" };
    let mut node = fills;
    for (key, value) in root.members() {
        node.set(key, value.clone());
    }
    let panel = json_object! { "style": style };
    let root = json_object! {
        "name": "root", "components": json_object! { "Node": node, "Panel": panel },
    };
    let mut entities = vec![root];
    for (name, parent, mut components) in nodes {
        components.set("ChildOf", json_object! { "parent": parent });
        entities.push(json_object! { "name": name, "components": components });
    }
    let screen = json_object! {
        "schema_version": 5, "screen": "shown", "entities": Json::from(entities),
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

#[track_caller]
fn assert_looks_like(picture: &Picture, name: &str) {
    let folder = Path::new(env!("CARGO_MANIFEST_DIR")).join("tests/pictures");
    plana_pictures::reviewed::assert_looks_like(picture, &folder.join(name));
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
                "key": key, "style": style, "args": json_object! { "hp": 87, "max": 100 },
            },
            "TextLayout": json_object! { "justify": justify },
        }
    };
    let root = parse(
        r#"{"flex_direction": "Column", "row_gap": "32px", "padding.left": "64px", "padding.right": "64px",
            "padding.top": "64px", "padding.bottom": "64px"}"#,
    );
    let nodes = vec![
        ("title", "root", text("hud.title", "title", "Center")),
        ("health", "root", text("hud.health", "health", "Right")),
        ("story", "root", text("hud.story", "story", "Left")),
    ];
    let picture = show(&mut play, "dusk", root, nodes);
    assert_looks_like(&picture, "ui_text_mixed.png");
}

fn made_image(side: u32, paint: impl Fn(u32, u32) -> [u8; 4]) -> Texture {
    let pixels = (0..side * side).flat_map(|at| paint(at % side, at / side));
    Texture::from_rgba8(String::new(), (side, side), pixels.collect())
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
                "width": format!("{width}px"), "height": format!("{height}px"), "flex_shrink_factor": 0.0,
            },
            "Panel": json_object! { "style": "sliced" },
        }
    };
    let list = parse(
        r#"{"Node": {"width": "480px", "height": "720px", "flex_direction": "Column", "overflow_y": "Scroll",
                     "flex_shrink_factor": 0.0},
            "ScrollPosition": {"offset_pixels": [0.0, 90.0]}}"#,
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
            r#"{"height": "120px", "flex_shrink_factor": 0.0, "padding.left": "12px", "padding.right": "12px",
                "padding.top": "12px", "padding.bottom": "12px"}"#,
        );
        let panel = json_object! { "style": ["brick", "leaf"][index % 2] };
        nodes.push((row, "list", json_object! { "Node": node, "Panel": panel }));
        let image = json_object! {
            "Node": json_object! { "width": "96px" },
            "ImageNode": json_object! { "image": "game://ui/icon.png" },
        };
        nodes.push((icon, row, image));
    }
    let root = parse(
        r#"{"column_gap": "80px", "align_items": "FlexStart", "padding.left": "80px", "padding.right": "80px",
            "padding.top": "80px", "padding.bottom": "80px"}"#,
    );
    let picture = show(&mut play, "night", root, nodes);
    assert_looks_like(&picture, "ui_image_slices.png");
}

#[test]
fn a_node_fades_and_turns_with_all_that_lies_in_it() {
    let Some(mut play) = open((480, 270)) else {
        return;
    };
    let faded = |opacity: f32| {
        json_object! {
            "Node": json_object! { "width": "240px", "height": "240px", "flex_shrink_factor": 0.0 },
            "Panel": json_object! { "style": "gold" },
            "UiOpacity": json_object! { "value": opacity },
        }
    };
    let card = parse(
        r#"{"Node": {"width": "560px", "height": "320px", "flex_shrink_factor": 0.0, "border_pixels": 12.0,
                     "border_radius_pixels": [48.0, 48.0, 48.0, 48.0], "padding.left": "40px", "padding.right": "40px",
                     "padding.top": "40px", "padding.bottom": "40px"},
            "Panel": {"style": "card"},
            "UiTransform": {"scale": [1.25, 1.25], "rotation": 20.0}}"#,
    );
    let nodes = vec![
        ("gone", "root", faded(0.0)),
        ("half", "root", faded(0.5)),
        ("whole", "root", faded(1.0)),
        ("card", "root", card),
        (
            "title",
            "card",
            parse(r#"{"Node": {}, "Text": {"key": "card.title", "style": "card"}}"#),
        ),
    ];
    let root = parse(
        r#"{"column_gap": "80px", "align_items": "Center", "padding.left": "120px", "padding.right": "120px",
            "padding.top": "120px", "padding.bottom": "120px"}"#,
    );
    let picture = show(&mut play, "night", root, nodes);
    assert_looks_like(&picture, "ui_transform_fade.png");
}

#[test]
fn a_fill_fades_a_gauge_sweeps_like_a_clock_and_letters_get_an_outline() {
    let Some(mut play) = open((480, 270)) else {
        return;
    };
    let at = |left: u32, components: &str| {
        let node = json_object! {
            "position_type": "Absolute", "left": format!("{left}px"), "top": "400px", "width": "400px",
            "height": "400px",
        };
        let mut components = parse(components);
        components.set("Node", node);
        components
    };
    let nodes = vec![
        ("fade", "root", at(0, r#"{"Panel": {"style": "fade"}}"#)),
        (
            "gauge",
            "root",
            at(
                640,
                r#"{"Panel": {"style": "pure_red"}, "UiRadialFill": {"fraction": 0.25}}"#,
            ),
        ),
        (
            "bar",
            "root",
            at(1280, r#"{"Text": {"key": "bar", "style": "outlined"}}"#),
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

const ICON: &str = "game://ui/icon.svg";

fn icon(shapes: &str) -> String {
    format!(r#"<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 8 8">{shapes}</svg>"#)
}

fn show_icon(play: &mut Play, side: u32) -> Picture {
    let node = json_object! {
        "Node": json_object! { "width": format!("{side}px"), "height": format!("{side}px") },
        "ImageNode": json_object! { "image": ICON },
    };
    show(play, "night", Json::object(), vec![("icon", "root", node)])
}

#[test]
fn a_vector_image_is_drawn_sharp_at_its_size_and_anew_when_its_file_changes() {
    let Some(mut play) = open((480, 270)) else {
        return;
    };
    let halves = r##"<rect width="4" height="8" fill="#ff0000"/><rect x="4" width="4" height="8" fill="#0000ff"/>"##;
    play.disk.write("game/ui/icon.svg", icon(halves));
    let picture = show_icon(&mut play, 800);
    assert_eq!(play.ui_images().sizes_of(ICON), [(200, 200)]);
    let pixel = |picture: &Picture, x: u32, y: u32| {
        let first = ((y * picture.width + x) * 4) as usize;
        [0, 1, 2].map(|channel| picture.rgba8[first + channel])
    };
    assert_eq!(pixel(&picture, 99, 100), [255, 0, 0]);
    assert_eq!(pixel(&picture, 100, 100), [0, 0, 255]);

    let text = r##"<text x="4" y="7" font-size="8" text-anchor="middle" fill="#00ff00">M</text>"##;
    play.disk.write("game/ui/icon.svg", icon(text));
    play.frames(2);
    let picture = play.draw_settled_picture().unwrap();
    let count = |color| {
        let places = (0..200).flat_map(|y| (0..200).map(move |x| (x, y)));
        places
            .filter(|(x, y)| pixel(&picture, *x, *y) == color)
            .count()
    };
    assert_eq!(count([255, 0, 0]), 0);
    assert!(count([0, 255, 0]) > 4000, "{} pixels", count([0, 255, 0]));

    play.disk.write("game/ui/icon.svg", "<svg");
    play.frames(2);
    assert_eq!(play.draw_settled_picture().unwrap().rgba8, picture.rgba8);
    assert!(play.file_problems().contains_key(ICON));
}
