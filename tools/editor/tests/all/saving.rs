//! The files that a person saves scenes, prefabs and settings to.

use std::fs;

use plana_core::asset_path::{PREFAB_SUFFIX, SCENE_SUFFIX};
use plana_core::input::KeyCode;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::scene_files::read_scene;
use plana_editor::dialogs::{PathDefaults, complete_file_path};

use crate::yard::{FIRST_LAMP, LAMP, POST, YARD, Yard, yard};

const PARK: &str = "game://scenes/park.scene.json";
const UNTITLED: &str = "game://scenes/untitled.scene.json";
const CTRL: [KeyCode; 1] = [KeyCode::LeftControl];

impl Yard {
    /// What all files of a scene hold, or the one file.
    pub fn read(&self, path: &str) -> String {
        let files = self.commands.runtime().files();
        if path.ends_with(SCENE_SUFFIX) {
            return read_scene(files, path).unwrap().to_canonical_text();
        }
        fs::read_to_string(self.file(path)).unwrap()
    }
    fn save(&mut self) {
        self.press(KeyCode::KeyS, &CTRL);
    }
}

#[test]
fn save_writes_the_open_scene_whoever_opened_it() {
    let mut yard = Yard::with_files(&[(YARD, &yard()), (PARK, &yard())], |_| {});
    let before = yard.read(YARD);
    yard.run_as_ai("scene_load", json_object! { "path": PARK })
        .unwrap();
    yard.run_as_ai("entity_despawn", json_object! { "uuid": FIRST_LAMP })
        .unwrap();
    yard.save();
    assert_eq!(yard.read(YARD), before);
    assert!(!yard.read(PARK).contains(FIRST_LAMP));
}

#[test]
fn save_as_goes_on_in_the_new_file() {
    let mut yard = Yard::new();
    let before = yard.read(YARD);
    yard.move_to(POST, 1.0);
    yard.select(&[POST]);
    yard.press(KeyCode::KeyF, &[]);
    yard.step(30);
    let viewer = |yard: &Yard| {
        let viewer = yard.commands.runtime().viewer_camera();
        viewer.pose.clone().expect("the camera is placed").position
    };
    let looked_from = viewer(&yard);

    yard.run_by_name("save scene as");
    yard.answer("nowhere://yard.scene.json");
    assert!(yard.shows("dialog_field"));
    assert_eq!(yard.scene_path(), Some(YARD));
    assert!(yard.is_unsaved(POST));

    yard.answer("park");
    assert!(!yard.shows("dialog_box"));
    assert_eq!(yard.scene_path(), Some(PARK));
    assert!(yard.unsaved().is_empty());
    assert_eq!(yard.x_of(POST), 1.0);
    assert_eq!(yard.read(YARD), before);
    assert_eq!(yard.selected(), [POST]);
    assert_eq!(viewer(&yard), looked_from);
    yard.close_window();
    assert!(yard.is_closed());
}

#[test]
fn closing_an_unsaved_new_scene_asks_for_its_file() {
    let start = || {
        let mut yard = Yard::new();
        yard.run_by_name("empty scene");
        yard.run("entity_spawn", json_object! { "name": "Bench" });
        yard.close_window();
        yard.click("dialog_confirm");
        assert!(yard.shows("dialog_field"));
        yard
    };
    let mut yard = start();
    yard.click("dialog_confirm");
    assert!(yard.read(UNTITLED).contains("Bench"));
    assert!(yard.is_closed());

    // A later save does not remember that the person wanted to close.
    let mut yard = start();
    yard.click("dialog_cancel");
    yard.save();
    yard.click("dialog_confirm");
    assert_eq!(yard.scene_path(), Some(UNTITLED));
    assert!(!yard.is_closed());
}

#[test]
fn a_taken_file_is_replaced_only_when_the_dialog_said_so() {
    let mut yard = Yard::with_files(&[(YARD, &yard()), (PARK, &yard())], |_| {});
    let before = yard.read(PARK);
    yard.run_by_name("empty scene");
    yard.run("entity_spawn", json_object! { "name": "Bench" });
    yard.save();
    yard.answer("park");
    assert_eq!(yard.dialog().confirm, "Replace");
    assert_eq!(yard.read(PARK), before);
    yard.click("dialog_confirm");
    assert!(yard.read(PARK).contains("Bench"));
    assert_eq!(yard.scene_path(), Some(PARK));
}

#[test]
fn save_writes_a_setting_that_an_agent_changed() {
    let mut yard = Yard::with_toon_kit(&yard());
    let patch = json_object! { "exposure_adaptation_per_sec": 0.5 };
    let params = json_object! { "domain": "render", "patch": patch };
    yard.run_as_ai("tuning_patch", params).unwrap();
    yard.save();
    assert!(yard.unsaved().is_empty());
    let written = yard.read("game://tuning/render.json");
    assert!(written.contains("exposure_adaptation_per_sec"), "{written}");
}

#[test]
fn undo_after_an_effect_is_saved_under_another_name_leaves_the_first_file_alone() {
    const FIRE: &str = "game://particles/fire.particle.json";
    const BLAZE: &str = "game://particles/blaze.particle.json";
    let fire = r#"{
        "schema_version": 1,
        "emitters": [{
            "name": "flames",
            "spawn": { "rate_per_sec": 40.0 },
            "init": [{ "type": "Lifetime", "sec": 0.5 }, { "type": "Size", "m": 0.2 }],
            "render": { "type": "Sprite" }
        }]
    }"#;
    let fire = Json::parse(fire.as_bytes()).unwrap();
    let mut yard = Yard::with_files(&[(YARD, &yard()), (FIRE, &fire)], |_| {});
    let before = yard.read(FIRE);
    yard.open(FIRE);
    let spawn = json_object! { "spawn": json_object! { "rate_per_sec": 90.0 } };
    let patch = json_object! { "emitters": json_object! { "flames": spawn } };
    yard.run("particle_patch", json_object! { "patch": patch });
    yard.run_by_name("save scene as");
    yard.answer("blaze");
    assert_eq!(yard.scene_path(), Some(BLAZE));
    assert!(yard.read(BLAZE).contains("90"));
    assert_eq!(yard.read(FIRE), before);

    yard.press(KeyCode::KeyZ, &CTRL);
    yard.save();
    assert_eq!(yard.read(FIRE), before);
}

#[test]
fn the_selected_entity_becomes_an_instance_of_a_new_prefab() {
    const MADE: &str = "game://prefabs/my_probe.prefab.json";
    let mut yard = Yard::new();
    yard.run(
        "entity_patch",
        json_object! { "uuid": POST, "name": "My Probe" },
    );
    yard.select(&[POST]);
    yard.run_by_name("make prefab");
    yard.click("dialog_confirm");
    assert!(!yard.shows("dialog_box"));
    assert!(yard.file(MADE).exists());
    assert_eq!(yard.selected(), [POST]);

    // An instance cannot become a second prefab.
    yard.run_by_name("make prefab");
    yard.click("dialog_confirm");
    assert!(yard.shows("dialog_box"));
    yard.press(KeyCode::Escape, &[]);
    yard.press(KeyCode::KeyZ, &CTRL);
    assert!(!yard.file(MADE).exists());
}

#[test]
fn a_variant_is_made_of_the_prefab_of_the_selected_instance() {
    let mut yard = Yard::new();
    yard.select(&[POST]);
    yard.run_by_name("make prefab variant");
    // The post is no instance, so nothing of this name can run.
    assert_eq!(yard.dialog().title, "Search commands");
    yard.press(KeyCode::Escape, &[]);

    yard.select(&[FIRST_LAMP]);
    yard.run_by_name("make prefab variant");
    yard.click("dialog_confirm");
    assert!(!yard.shows("dialog_box"));
    let variant = yard.read("game://prefabs/lamp_variant.prefab.json");
    let variant = Json::parse(variant.as_bytes()).unwrap();
    assert_eq!(variant["base_prefab"].as_str(), Some(LAMP));
    assert_eq!(variant["entities"].elements(), []);
}

#[test]
fn a_typed_name_becomes_the_whole_path_of_a_file() {
    let scene = PathDefaults {
        mount: "game",
        folder: "scenes",
        suffix: ".scene.json",
    };
    let complete = |typed| complete_file_path(typed, scene);
    for typed in [
        "arena",
        " arena ",
        "arena.json",
        "arena.scene",
        "scenes/arena",
        "game://scenes/arena",
        "scenes\\arena",
    ] {
        let path = complete(typed);
        assert_eq!(
            path.as_deref(),
            Some("game://scenes/arena.scene.json"),
            "{typed}"
        );
    }
    let deep = complete("caves/deep");
    assert_eq!(deep.as_deref(), Some("game://scenes/caves/deep.scene.json"));
    assert_eq!(complete(""), None);
    assert_eq!(complete("scenes/"), None);
}

#[test]
fn a_path_from_the_file_manager_is_the_one_in_the_content() {
    let mut yard = Yard::new();
    let on_disk = format!("\"{}\"", yard.file(PARK).display());
    yard.run_by_name("save scene as");
    yard.answer(&on_disk);
    assert_eq!(yard.scene_path(), Some(PARK));

    let prefab = PathDefaults {
        mount: "engine",
        folder: "prefabs",
        suffix: PREFAB_SUFFIX,
    };
    let crate_file = complete_file_path("crate", prefab);
    let expected = Some("engine://prefabs/crate.prefab.json");
    assert_eq!(crate_file.as_deref(), expected);
}

#[test]
fn a_scene_is_picked_by_its_tile_or_its_path() {
    const UNLISTED: &str = "game://levels/unlisted.scene.json";
    let names =
        ["a", "b", "c", "d", "e"].map(|name| format!("game://scenes/lot_{name}.scene.json"));
    let content = yard();
    let mut files: Vec<_> = names.iter().map(|name| (name.as_str(), &content)).collect();
    files.extend([(YARD, &content), (UNLISTED, &content)]);
    let mut yard = Yard::with_files(&files, |_| {});
    let search = |yard: &mut Yard, text: &str| {
        yard.run_by_name("load scene");
        assert!(yard.shows("dialog_tiles"));
        yard.type_text(text);
    };
    // Tiles are 208 pixels wide and 8 apart, under a heading of 24.
    let tile = |yard: &Yard, column: f32| {
        let tiles = yard.node("dialog_tiles");
        tiles.min_pixels + plana_core::math::Vec2::new(216.0 * column + 100.0, 120.0)
    };

    search(&mut yard, "no such scene");
    yard.click("dialog_confirm");
    assert!(yard.shows("dialog_box"));
    yard.press(KeyCode::Escape, &[]);
    assert!(!yard.shows("dialog_box"));
    assert_eq!(yard.scene_path(), Some(YARD));

    // A click only picks. Four tiles stand in a row, so Down from the second one ends on the fifth.
    search(&mut yard, "game://scenes/lot");
    yard.click_at(tile(&yard, 1.0), &[]);
    assert!(yard.shows("dialog_box"));
    yard.press(KeyCode::Down, &[]);
    yard.click("dialog_confirm");
    yard.step(1);
    assert!(!yard.shows("dialog_box"));
    assert_eq!(yard.scene_path(), Some(names[4].as_str()));

    search(&mut yard, "game://scenes/lot");
    let third = tile(&yard, 2.0);
    yard.click_at(third, &[]);
    yard.click_at(third, &[]);
    yard.step(1);
    assert_eq!(yard.scene_path(), Some(names[2].as_str()));

    search(&mut yard, UNLISTED);
    yard.click("dialog_confirm");
    yard.step(1);
    assert_eq!(yard.scene_path(), Some(UNLISTED));
}
