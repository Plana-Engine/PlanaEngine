use std::path::{Path, PathBuf};

use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Vec2;
use plana_core::reflect::{FieldFilter, FieldValue, Reflect as _};
use plana_ui::binding::{UiBindSource, UiBindTarget, UiBinding};
use plana_ui::components::{Node, NodeRuntime, Slider, UiAnimationKey, UiEasing};
use plana_ui::register_types;
use plana_ui::values::{UiLength, UiTextArgs};
use plana_world::world::World;

fn read<T: FieldValue>(value: impl Into<Json>) -> Result<T, String> {
    T::from_json(&value.into(), FieldFilter::Saved).map_err(|error| error.message)
}

fn screen_files(folder: &Path, found: &mut Vec<PathBuf>) {
    for entry in folder.read_dir().unwrap() {
        let path = entry.unwrap().path();
        if path.is_dir() {
            screen_files(&path, found);
        } else if path.to_str().unwrap().ends_with(".ui.json") {
            found.push(path);
        }
    }
}

#[test]
fn every_screen_file_of_the_engine_and_the_games_fits_the_components() {
    let root = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
    let mut files = Vec::new();
    screen_files(&root.join("engine/content"), &mut files);
    screen_files(&root.join("samples"), &mut files);
    assert!(files.len() > 50, "{} files", files.len());
    let mut world = World::new(1);
    let names = register_types(&mut world);
    for path in files {
        let screen = Json::parse(&std::fs::read(&path).unwrap()).unwrap();
        for entity in screen["entities"].elements() {
            let mut components = entity["components"].clone();
            for name in components.members().keys() {
                assert!(names.contains(&name.as_str()), "{}: {name}", path.display());
            }
            // These name entities, which only the loader of the screen turns into references.
            components.remove("ChildOf");
            if components.contains("Splitter") {
                components["Splitter"].remove("target");
            }
            let checked = world.check_components_json(None, &components, FieldFilter::Saved);
            assert!(
                checked.is_ok(),
                "{}: {}: {checked:?}",
                path.display(),
                entity["name"].to_compact_text()
            );
        }
    }
}

#[test]
fn a_length_is_auto_pixels_or_a_percentage() {
    for (text, length) in [
        ("auto", UiLength::Auto),
        ("12px", UiLength::Px(12.0)),
        ("-1.5px", UiLength::Px(-1.5)),
        ("50%", UiLength::Percent(50.0)),
    ] {
        assert_eq!(read(text), Ok(length));
        assert_eq!(length.to_json(FieldFilter::Saved), Json::from(text));
    }
    for wrong in ["12", "px", "wide", "1e99px", "nan%", ""] {
        let error = read::<UiLength>(wrong).unwrap_err();
        assert!(error.contains(&format!("got \"{wrong}\"")), "{error}");
    }
    assert!(read::<UiLength>(12).is_err());
}

#[test]
fn a_binding_names_a_field_of_the_game_and_one_of_the_node() {
    let ammo = json_object! { "to": "Text.args.ammo", "from": "PlayerAmmo.current" };
    let binding: UiBinding = read(ammo.clone()).unwrap();
    assert!(matches!(&binding.to, UiBindTarget::TextArg(name) if name == "ammo"));
    assert!(!binding.from.is_item());
    assert_eq!(binding.to_json(FieldFilter::Saved), ammo);
    for source in ["item", "item.name"] {
        assert!(read::<UiBindSource>(source).unwrap().is_item());
    }
    for wrong in ["", "PlayerAmmo", "PlayerAmmo.", ".Current", "A.B.C"] {
        let error = read::<UiBindSource>(wrong).unwrap_err();
        assert!(error.contains("is not a source"), "{error}");
    }
    for target in ["Text.args.", "Node.color"] {
        let error = read::<UiBinding>(json_object! { "to": target, "from": "item" }).unwrap_err();
        assert!(error.contains("Text.args.<name>, Text.key"), "{error}");
    }
    assert!(read::<UiBinding>(json_object! { "to": "Text.key" }).is_err());
}

#[test]
fn the_arguments_of_a_text_are_plain_values() {
    let args: UiTextArgs = read(json_object! { "ammo": 12, "name": "Plana", "on": true }).unwrap();
    let shown: Vec<_> = args.0.values().map(UiTextArgs::format_value).collect();
    assert_eq!(shown, ["12", "Plana", "true"]);
    assert_eq!(UiTextArgs::format_value(&Json::from(0.5)), "0.5");
    let error = read::<UiTextArgs>(json_object! { "ammo": Json::array() }).unwrap_err();
    assert!(error.contains("'ammo'"), "{error}");
}

#[test]
fn a_key_of_an_animation_keeps_what_the_file_leaves_out() {
    let key: UiAnimationKey = read(json_object! { "time_sec": 1 }).unwrap();
    assert_eq!((key.scale, key.opacity), (Vec2::splat(1.0), 1.0));
    assert_eq!((key.easing, key.fill_color), (UiEasing::Linear, None));
    for wrong in [
        json_object! { "time_sec": -1 },
        json_object! { "opacity": 2 },
        json_object! { "alpha": 1 },
        Json::from(3),
    ] {
        assert!(read::<UiAnimationKey>(wrong).is_err());
    }
}

#[test]
fn the_edges_of_a_node_are_fields_of_their_own() {
    let mut node = Node::default();
    node.patch(&json_object! { "margin.left": "4px" }, FieldFilter::Saved)
        .unwrap();
    assert_eq!(node.margin.left, UiLength::Px(4.0));
    assert_eq!(node.margin.right, UiLength::Px(0.0));
}

#[test]
fn a_node_knows_the_areas_inside_its_border_and_padding() {
    let node = NodeRuntime {
        position_pixels: Vec2::new(10.0, 20.0),
        size_pixels: Vec2::new(100.0, 50.0),
        border_pixels: 5.0,
        padding_pixels: plana_core::math::Vec4::new(1.0, 2.0, 3.0, 4.0),
        content_size_pixels: Vec2::new(80.0, 100.0),
        ..NodeRuntime::default()
    };
    assert_eq!(node.inside_border().max_pixels(), Vec2::new(105.0, 65.0));
    assert_eq!(node.inside_padding().min_pixels, Vec2::new(16.0, 27.0));
    assert_eq!(node.inside_padding().size_pixels, Vec2::new(86.0, 34.0));
    assert_eq!(node.scroll_reach_pixels(), Vec2::new(0.0, 60.0));
}

#[test]
fn a_slider_takes_only_its_steps() {
    let slider = Slider {
        max: 10.0,
        step: 4.0,
        value: 5.0,
        ..Slider::default()
    };
    assert_eq!(slider.fraction(), 0.5);
    let taken = [-3.0, 5.0, 6.5, 99.0, f32::NAN].map(|asked| slider.clamp(asked));
    assert_eq!(taken, [0.0, 4.0, 8.0, 10.0, 0.0]);
    let endless = Slider {
        endless: true,
        ..slider
    };
    assert_eq!(endless.clamp(99.0), 99.0);
}
