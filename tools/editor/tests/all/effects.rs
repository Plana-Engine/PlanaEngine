use std::fs;

use plana_core::input::{InputFrame, KeyCode};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Vec2;
use plana_editor::dialogs::EditorDialog;
use plana_editor::panels::EditorOutliner;

use crate::yard::{POST, YARD, Yard, yard};

pub const FIRE: &str = "game://particles/fire.particle.json";
const LIST: &str = "inspector_rows";

fn parse(text: &str) -> Json {
    Json::parse(text.as_bytes()).unwrap()
}

pub fn fire() -> Json {
    parse(
        r#"{
        "schema_version": 1,
        "emitters": [
            {
                "name": "flames",
                "spawn": {"rate_per_sec": 40.0},
                "init": [
                    {"type": "Lifetime", "sec": {"random": [0.5, 0.8]}},
                    {"type": "ConeVelocity", "half_angle_deg": 10.0, "speed_mps": 1.0},
                    {"type": "Size", "m": 0.5},
                    {"type": "Color", "color": [1.0, 0.5, 0.1, 1.0]}
                ],
                "update": [
                    {
                        "type": "ColorOverLife",
                        "color": {"gradient": [[0.0, [1.0, 0.5, 0.1, 1.0]], [1.0, [1.0, 0.1, 0.0, 0.0]]]}
                    },
                    {"type": "SizeOverLife", "scale": {"over_life": [[0.0, 0.5], [0.4, 1.0], [1.0, 0.2]]}}
                ],
                "render": {
                    "type": "Sprite",
                    "texture": "engine://particles/textures/soft_circle.png",
                    "blend_mode": "Additive",
                    "emissive_nits": 800.0
                }
            },
            {
                "name": "smoke",
                "spawn": {"rate_per_sec": 10.0},
                "init": [{"type": "Lifetime", "sec": 1.0}, {"type": "Size", "m": 0.3}],
                "render": {"type": "Sprite", "texture": "engine://particles/textures/soft_circle.png"}
            }
        ]
    }"#,
    )
}

struct Fire(Yard);

impl Fire {
    fn open() -> Self {
        let files = [(YARD, &yard()), (FIRE, &fire())];
        let mut yard = Yard::with_files(&files, |_| {});
        yard.run("scene_load", json_object! { "path": FIRE });
        yard.step(4);
        Self(yard)
    }
    /// Only the first emitter, with every section and group that the search leaves open.
    fn open_flames(search: &str) -> Self {
        let mut fire = Self::open();
        fire.0.click_at(fire.0.outliner_row(0), &[]);
        fire.0.search_details(search);
        fire
    }

    fn inspect(&mut self) -> Json {
        self.0.run("particle_inspect", Json::object())
    }
    /// What the emitter named flames holds at this place.
    fn flames(&mut self, path: &str) -> Json {
        let inspected = self.inspect();
        let flames = &inspected["effect"]["emitters"]["flames"];
        let found = path.split('/').fold(flames, |object, key| &object[key]);
        found.clone()
    }
    fn emitters(&mut self) -> Vec<String> {
        let inspected = self.inspect();
        let order = &inspected["effect"]["emitter_order"];
        let names = order.elements().iter().filter_map(Json::as_str);
        names.map(str::to_owned).collect()
    }
    fn outliner(&self) -> EditorOutliner {
        let editor = self.0.editor.borrow();
        editor
            .shell()
            .views()
            .resource::<EditorOutliner>()
            .unwrap()
            .clone()
    }
    fn selected(&self) -> Option<String> {
        let rows = self.outliner().entities;
        let selected = rows
            .iter()
            .find(|row| row.style.text() == "editor_selected");
        selected.map(|row| row.text.clone())
    }
    fn dialog(&self) -> EditorDialog {
        let editor = self.0.editor.borrow();
        editor
            .shell()
            .views()
            .resource::<EditorDialog>()
            .unwrap()
            .clone()
    }

    /// Replaces the text of the row's field at this part of its width.
    fn retype(&mut self, label: &str, part: f32, text: &str) {
        let at = self.0.in_row(label, part);
        self.0.retype(at, text);
    }
    /// A place in the open list of a row.
    fn option(&self, place: u32) -> Vec2 {
        const HEIGHT_PIXELS: f32 = 22.0;
        let options = self.0.node("options").min_pixels;
        options + Vec2::new(20.0, HEIGHT_PIXELS * (place as f32 + 0.5))
    }
    /// Drags the row's slider to the right without letting it go. 200 pixels are its whole length.
    fn hold_slider(&mut self, label: &str, moved_pixels: f32) -> Vec2 {
        let start = self.0.in_row(label, 0.55);
        self.0.point(start, true, true, &[]);
        let end = start + Vec2::new(moved_pixels, 0.0);
        self.0.point(end, true, false, &[]);
        end
    }
}

/// Of the row of a range: its two fields.
const LOW: f32 = 0.7;
const HIGH: f32 = 0.9;

#[test]
fn the_rows_show_every_value_of_an_emitter() {
    let fire = Fire::open_flames("flames");
    let rows = &fire.0;
    assert_eq!(rows.details().title, "fire.particle.json");
    assert_eq!(rows.labels_in(LIST)[0], "flames");
    assert!(!rows.labels_in(LIST).contains(&"smoke".to_owned()));
    assert_eq!(rows.row("Rate").value, "40");
    assert_eq!(rows.row("Burst Count").value, "0");
    let life = rows.row("Sec");
    assert_eq!([life.x, life.y], ["0.5", "0.8"]);
    assert!(rows.row("Scale").template.ends_with("/life_keys.ui.json"));
    let texture = rows.row("Texture");
    assert_eq!(
        texture.options[texture.selected as usize],
        "soft_circle.png"
    );
    assert_eq!(texture.value, "engine://particles/textures/soft_circle.png");
    assert_eq!(texture.options[0], "");
    let blend = rows.row("Blend Mode");
    assert_eq!(blend.options[blend.selected as usize], "Additive");
    // The same color at both ends shows twice, because either can be changed.
    assert_eq!(rows.row("Color from").y, "0.5");
    assert_eq!(rows.row("Color to").y, "0.5");
}

#[test]
fn a_range_that_closes_becomes_one_number_and_an_end_pushes_the_other() {
    let mut fire = Fire::open_flames("lifetime");
    fire.retype("Sec", HIGH, "1.5");
    assert_eq!(
        fire.flames("init/Lifetime/sec"),
        parse(r#"{"random": [0.5, 1.5]}"#)
    );
    fire.retype("Sec", LOW, "2");
    assert_eq!(fire.flames("init/Lifetime/sec"), Json::from(2.0));
    fire.retype("Sec", HIGH, "3");
    assert_eq!(
        fire.flames("init/Lifetime/sec"),
        parse(r#"{"random": [2.0, 3.0]}"#)
    );
    fire.retype("Sec", LOW, "soon");
    assert_eq!(
        fire.flames("init/Lifetime/sec"),
        parse(r#"{"random": [2.0, 3.0]}"#)
    );
    fire.0.undo();
    assert_eq!(fire.flames("init/Lifetime/sec"), Json::from(2.0));
}

#[test]
fn a_color_that_differs_between_particles_has_a_row_for_each_end() {
    let mut fire = Fire::open_flames("color to");
    let green = fire.0.middle_of("y");
    fire.0.retype(green, "0");
    let color = fire.flames("init/Color/color");
    let ends = &color["random"];
    assert_eq!(ends[0], parse("[1.0, 0.5, 0.1, 1.0]"), "{color:?}");
    assert_eq!(ends[1][1], Json::from(0.0));
}

#[test]
fn a_slider_without_ends_multiplies_what_the_drag_began_with() {
    let mut fire = Fire::open_flames("spawn");
    let end = fire.hold_slider("Rate", 50.0);
    assert_eq!(fire.flames("spawn/rate_per_sec"), Json::from(80.0));
    assert_eq!(fire.0.row("Rate").fraction, 0.75);
    fire.0.point(end - Vec2::new(100.0, 0.0), true, false, &[]);
    assert_eq!(fire.flames("spawn/rate_per_sec"), Json::from(20.0));
    fire.0.point(end - Vec2::new(100.0, 0.0), false, true, &[]);
    fire.0.step(2);
    assert_eq!(fire.0.row("Rate").fraction, 0.5);
    // The whole drag is one step.
    fire.0.undo();
    assert_eq!(fire.flames("spawn/rate_per_sec"), Json::from(40.0));

    fire.0.search_details("lifetime");
    let end = fire.hold_slider("Sec", 50.0);
    fire.0.point(end, false, true, &[]);
    assert_eq!(
        fire.flames("init/Lifetime/sec"),
        parse(r#"{"random": [1.0, 1.6]}"#)
    );
}

#[test]
fn no_texture_takes_the_value_away() {
    let mut fire = Fire::open_flames("alpha mask");
    let texture = "engine://particles/textures/campfire_flame_a_16x8.png";
    let patch = json_object! { "render": json_object! { "texture": texture } };
    let emitters = json_object! { "emitters": json_object! { "flames": patch } };
    fire.0
        .run("particle_patch", json_object! { "patch": emitters });
    fire.0.search_details("texture");
    let list = fire.0.in_row("Texture", 0.7);
    fire.0.click_at(list, &[]);
    assert_eq!(fire.flames("render/texture"), Json::from(texture));
    fire.0.click_at(fire.option(0), &[]);
    assert_eq!(fire.flames("render/texture"), Json::Null);
}

#[test]
fn the_list_to_add_from_has_only_what_the_emitter_can_take_and_lacks() {
    let mut fire = Fire::open_flames("");
    let offers = |fire: &Fire| -> Vec<String> {
        let choices = fire.dialog().choices.into_iter();
        choices.map(|choice| choice.label).collect()
    };
    let has = |offered: &[String], name: &str| offered.iter().any(|label| label == name);
    fire.0.search_details("Add to flames");
    let button = fire.0.in_row("Add to flames...", 0.1);
    fire.0.click_at(button, &[]);
    let offered = offers(&fire);
    assert!(
        has(&offered, "Drag") && has(&offered, "Flipbook"),
        "{offered:?}"
    );
    assert!(
        !has(&offered, "Size") && !has(&offered, "Sprite"),
        "{offered:?}"
    );
    fire.0.type_text("drag");
    fire.0.submit();
    assert_eq!(fire.flames("update/Drag"), parse(r#"{"per_sec": 1.0}"#));

    // What the new renderer cannot take goes, and the status bar says so.
    let patch = json_object! { "render": json_object! { "flipbook": Json::object() } };
    let emitters = json_object! { "emitters": json_object! { "flames": patch } };
    fire.0
        .run("particle_patch", json_object! { "patch": emitters });
    fire.0.search_details("type");
    let kind = fire.0.in_row("Type", 0.7);
    fire.0.click_at(kind, &[]);
    fire.0.click_at(fire.option(1), &[]);
    assert_eq!(fire.flames("render/type"), Json::from("Ribbon"));
    assert!(fire.0.status().contains("flipbook"), "{}", fire.0.status());
    fire.0.search_details("Add to flames");
    let button = fire.0.in_row("Add to flames...", 0.1);
    fire.0.click_at(button, &[]);
    let offered = offers(&fire);
    assert!(
        !has(&offered, "Flipbook") && !has(&offered, "Rotation"),
        "{offered:?}"
    );
}

#[test]
fn a_part_of_the_effect_goes_with_the_button_of_its_header() {
    let mut fire = Fire::open_flames("cone velocity");
    let header = fire.0.in_row("ConeVelocity", 0.97);
    fire.0.click_at(header, &[]);
    assert_eq!(fire.flames("init/ConeVelocity"), Json::Null);
    fire.0.search_details("flames");
    let header = fire.0.in_row("flames", 0.97);
    fire.0.click_at(header, &[]);
    assert_eq!(fire.emitters(), ["smoke"]);
    fire.0.search_details("");
    assert!(!fire.0.row("smoke").checked, "the last emitter stays");
}

#[test]
fn the_outliner_lists_the_emitters_and_their_eyes_hide_them() {
    let mut fire = Fire::open();
    let shown = fire.outliner();
    let names: Vec<_> = shown.entities.iter().map(|row| row.text.as_str()).collect();
    assert_eq!(names, ["flames", "smoke"]);
    assert_eq!(shown.count, "fire.particle.json  ·  2 emitters");

    fire.0.click("visibility");
    assert_eq!(&fire.inspect()["hidden_emitters"], &parse(r#"["flames"]"#));
    assert_eq!(fire.0.selected(), [""; 0]);
    fire.0.click("visibility");
    assert!(fire.inspect()["hidden_emitters"].is_empty());

    fire.0.click_at(fire.0.outliner_row(0), &[]);
    assert_eq!(fire.selected().as_deref(), Some("flames"));
    fire.0.click_at(fire.0.outliner_row(0), &[]);
    assert_eq!(fire.selected(), None);
}

#[test]
fn the_selected_emitter_is_copied_renamed_and_deleted_by_the_keys() {
    let mut fire = Fire::open();
    fire.0.click_at(fire.0.outliner_row(1), &[]);
    fire.0.press(KeyCode::KeyD, &[KeyCode::LeftControl]);
    assert_eq!(fire.emitters(), ["flames", "smoke", "smoke_2"]);
    assert_eq!(fire.selected().as_deref(), Some("smoke_2"));
    // A copy of a copy counts on.
    fire.0.press(KeyCode::KeyD, &[KeyCode::LeftControl]);
    assert_eq!(fire.selected().as_deref(), Some("smoke_3"));
    fire.0.press(KeyCode::Delete, &[]);
    assert_eq!(fire.emitters(), ["flames", "smoke", "smoke_2"]);
    assert_eq!(fire.selected(), None);

    fire.0.click_at(fire.0.outliner_row(2), &[]);
    fire.0.press(KeyCode::F2, &[]);
    for _ in 0.."smoke_2".len() {
        let platform = fire.0.commands.runtime_mut().platform();
        platform.inject_text_edit_key(KeyCode::Backspace, false);
    }
    fire.0.type_text("flames");
    fire.0.submit();
    // Two emitters cannot have one name, so the dialog stays.
    assert!(fire.0.shows("dialog_field"));
    fire.0.type_text("_low");
    fire.0.submit();
    assert_eq!(fire.emitters(), ["flames", "smoke", "flames_low"]);
    assert_eq!(fire.selected().as_deref(), Some("flames_low"));
}

#[test]
fn an_effect_plays_from_its_start() {
    let mut fire = Fire::open();
    fire.0
        .run("sim_set_paused", json_object! { "paused": true });
    let button = fire.0.in_row("Play from the start", 0.1);
    fire.0.click_at(button, &[]);
    assert!(!fire.0.commands.runtime().is_paused());
    // Nothing shows of an effect that stands at its start, so Stop plays it too.
    fire.0.click("stop");
    assert!(!fire.0.commands.runtime().is_paused());
    assert_eq!(fire.0.status(), "Playing the effect from its start");
}

#[test]
fn a_curve_is_edited_on_its_graph() {
    const SCALE: &str = "update/SizeOverLife/scale";
    const START: &str = r#"{"over_life": [[0.0, 0.5], [0.4, 1.0], [1.0, 0.2]]}"#;
    let mut fire = Fire::open_flames("scale");
    fire.0.click("preview");
    fire.0.step(2);
    let graph = fire.0.node("value_keys");
    let edge = Vec2::splat(8.0);
    // The graph ends a little above the largest value: at 1.5 for 1, at 0.75 for 0.5.
    let at = |life: f32, value: f32, top: f32| {
        let share = Vec2::new(life, 1.0 - value / top);
        graph.min_pixels + edge + (graph.size_pixels - edge * 2.0) * share
    };
    let key = |fire: &mut Fire, place: usize| {
        let keys = fire.flames(SCALE);
        let key = keys["over_life"][place].clone();
        [0, 1].map(|part| key[part].as_f64().unwrap())
    };
    let is_near = |key: [f64; 2], life, value| {
        f64::abs(key[0] - life) < 0.01 && f64::abs(key[1] - value) < 0.02
    };

    // The middle key follows the pointer.
    fire.0.drag(at(0.4, 1.0, 1.5), at(0.6, 0.5, 1.5));
    let moved = key(&mut fire, 1);
    assert!(is_near(moved, 0.6, 0.5), "{moved:?}");
    // A press beside every key adds one there.
    fire.0.click_at(at(0.3, 0.6, 0.75), &[]);
    let added = key(&mut fire, 1);
    assert!(is_near(added, 0.3, 0.6), "{added:?}");
    let count = |fire: &mut Fire| fire.flames(SCALE)["over_life"].elements().len();
    assert_eq!(count(&mut fire), 4);
    fire.0.click("value_remove_key");
    assert_eq!(count(&mut fire), 3);
    for _ in 0..3 {
        fire.0.click("toolbar_undo");
    }
    assert_eq!(fire.flames(SCALE), parse(START));
    // Next to the last key a press takes that key and adds none.
    let corner = graph.min_pixels + Vec2::new(graph.size_pixels.x - 2.0, 10.0);
    fire.0.click_at(corner, &[]);
    assert_eq!(fire.flames(SCALE), parse(START));

    // The last key left is a plain value.
    fire.0.click("value_remove_key");
    fire.0.click("value_remove_key");
    assert_eq!(fire.flames(SCALE), Json::from(0.5));
}

#[test]
fn closing_asks_about_an_unsaved_effect_and_a_refused_save_keeps_it() {
    let set_rate = |fire: &mut Fire, rate: f64| {
        let flames = json_object! { "spawn": json_object! { "rate_per_sec": rate } };
        let emitters = json_object! { "emitters": json_object! { "flames": flames } };
        fire.0
            .run("particle_patch", json_object! { "patch": emitters });
        fire.0.step(1);
    };
    let is_unsaved = |fire: &mut Fire| fire.inspect()["unsaved"].as_bool().unwrap();
    let mut fire = Fire::open();
    set_rate(&mut fire, 90.0);
    assert!(is_unsaved(&mut fire));
    assert!(
        fire.0
            .labels_in(LIST)
            .contains(&"Reset to the file".to_owned())
    );
    fire.0.click("toolbar_save");
    assert!(!is_unsaved(&mut fire));
    assert!(
        !fire
            .0
            .labels_in(LIST)
            .contains(&"Reset to the file".to_owned())
    );

    set_rate(&mut fire, 20.0);
    let close = InputFrame {
        quit_requested: true,
        ..InputFrame::default()
    };
    fire.0.commands.runtime_mut().platform().inject_input(close);
    fire.0.step(2);
    assert!(!fire.0.commands.runtime_mut().platform().should_quit());
    // Another program writes the file.
    let file = fire.0.file(FIRE);
    let saved = fs::read(&file).unwrap();
    fs::write(&file, fire_with_a_note()).unwrap();
    fire.0.click("dialog_confirm");
    assert!(!fire.0.commands.runtime_mut().platform().should_quit());
    assert!(is_unsaved(&mut fire));
    fs::write(&file, saved).unwrap();
    fire.0.click("dialog_confirm");
    assert!(fire.0.commands.runtime_mut().platform().should_quit());
    assert!(!is_unsaved(&mut fire));
}

#[test]
fn an_effect_edited_beside_a_scene_stays_unsaved_until_it_is_saved() {
    let mut fire = Fire::open();
    fire.0.open(YARD);
    let flames = json_object! { "spawn": json_object! { "rate_per_sec": 90.0 } };
    let patch = json_object! { "emitters": json_object! { "flames": flames } };
    let patch = json_object! { "path": FIRE, "patch": patch };
    fire.0.run("particle_patch", patch);
    fire.0.move_to(POST, 3.0);
    fire.0.run_by_name("empty scene");
    fire.0.click("dialog_discard");
    assert_eq!(fire.0.scene_path(), None);
    let is_unsaved = |fire: &Fire| {
        let runtime = fire.0.commands.runtime();
        runtime.unsaved_effects().contains_key(FIRE)
    };
    assert!(is_unsaved(&fire));
    fire.0.press(KeyCode::KeyS, &[KeyCode::LeftControl]);
    assert!(!is_unsaved(&fire));
}

fn fire_with_a_note() -> String {
    let mut fire = fire();
    fire.set("max_instances", 7_u32);
    fire.to_canonical_text()
}

#[test]
fn the_emitters_stay_listed_while_the_file_cannot_be_read() {
    let mut fire = Fire::open();
    fs::write(fire.0.file(FIRE), "{ broken").unwrap();
    fire.0.step(2);
    assert_eq!(fire.outliner().entities.len(), 2);
    assert!(fire.0.details().note.contains("fire.particle.json"));
    // An entity's row in this place would select its entity.
    fire.0.click_at(fire.0.outliner_row(0), &[]);
    assert_eq!(fire.0.selected(), [""; 0]);
}
