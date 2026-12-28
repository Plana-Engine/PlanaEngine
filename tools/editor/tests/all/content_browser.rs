use std::fs;
use std::thread::sleep;
use std::time::Duration;

use plana_core::input::KeyCode;
use plana_core::math::Vec2;
use plana_editor::panels::EditorContent;
use plana_editor::shortcuts::ShortcutCommand;

use crate::yard::{LAMP, POST, YARD, Yard};

impl Yard {
    pub fn content(&self) -> EditorContent {
        let editor = self.editor.borrow();
        let view = editor.shell().views().resource::<EditorContent>();
        view.expect("the Content Browser has a view").clone()
    }
    pub fn content_paths(&self) -> Vec<String> {
        let tiles = self.content().tiles.into_iter();
        tiles.map(|tile| tile.path).collect()
    }
    /// The files are looked up beside the frames.
    #[track_caller]
    pub fn wait_until(&mut self, mut is_reached: impl FnMut(&Self) -> bool) {
        for _ in 0..2000 {
            if is_reached(self) {
                return;
            }
            self.step(5);
            sleep(Duration::from_millis(2));
        }
        panic!("it did not happen");
    }
    #[track_caller]
    pub fn open_content_browser(&mut self) {
        self.click("tab_content_browser");
        self.wait_until(|yard| !yard.content().tiles.is_empty());
        self.step(2);
    }
    #[track_caller]
    pub fn tile(&self, path: &str) -> Vec2 {
        let tiles = self.content_paths();
        let place = tiles.iter().position(|shown| shown == path);
        let place = place.unwrap_or_else(|| panic!("no tile '{path}' in {tiles:?}"));
        // The tiles of the yard fit in one line.
        let first = self.node("tile");
        first.min_pixels + first.size_pixels * Vec2::new(0.5, 0.5) + {
            let width = first.size_pixels.x + 8.0;
            Vec2::new(width * place as f32, 0.0)
        }
    }
}

#[test]
fn the_browser_shows_added_and_deleted_files_by_itself() {
    let mut yard = Yard::new();
    yard.open_content_browser();
    assert_eq!(yard.content_paths(), [LAMP, YARD]);
    assert_eq!(yard.content().tiles[0].label, "lamp");

    let copy = yard.file("game://prefabs/old/lamp.prefab.json");
    fs::create_dir_all(copy.parent().unwrap()).unwrap();
    fs::copy(yard.file(LAMP), &copy).unwrap();
    yard.wait_until(|yard| yard.content().tiles.len() == 3);
    // Files of one name say their folder too.
    let labels: Vec<_> = yard
        .content()
        .tiles
        .into_iter()
        .map(|tile| tile.label)
        .collect();
    assert_eq!(labels, ["lamp (prefabs)", "lamp (old)", "yard"]);

    fs::remove_file(&copy).unwrap();
    yard.wait_until(|yard| yard.content_paths() == [LAMP, YARD]);
}

#[test]
fn a_search_finds_files_by_path_and_by_kind_and_the_check_box_adds_those_of_the_engine() {
    let mut yard = Yard::new();
    yard.open_content_browser();
    yard.click("content_search");
    yard.type_text("scene");
    assert_eq!(yard.content_paths(), [YARD]);
    yard.type_text("ry");
    assert_eq!(yard.content_paths(), [""; 0]);
    assert_eq!(yard.content().note.text(), "editor.content.no_match");

    for _ in 0.."scenery".len() {
        let platform = yard.commands.runtime_mut().platform();
        platform.inject_text_edit_key(KeyCode::Backspace, false);
    }
    yard.step(2);
    yard.click("content_engine");
    yard.wait_until(|yard| yard.content().tiles.len() > 2);
    let paths = yard.content_paths();
    assert_eq!(paths[..2], [LAMP, YARD]);
    assert!(
        !paths
            .iter()
            .any(|path| path.starts_with("engine://editor/"))
    );
}

#[test]
fn the_picked_file_takes_the_keys_that_would_delete_the_selected_entity() {
    let mut yard = Yard::new();
    yard.select(&[POST]);
    yard.open_content_browser();
    let tile = yard.tile(LAMP);
    yard.click_at(tile, &[]);
    assert_eq!(
        yard.content().tiles[0].label_style.text(),
        "editor_selected"
    );
    let delete = |yard: &mut Yard| {
        let mut editor = yard.editor.borrow_mut();
        editor.run_command(&mut yard.commands, ShortcutCommand::DeleteSelected);
    };
    delete(&mut yard);
    assert!(yard.status().contains("lamp"), "{}", yard.status());
    yard.find(POST);

    yard.click("page_outliner");
    yard.select(&[POST]);
    let before = yard.count_entities();
    delete(&mut yard);
    assert_eq!(yard.count_entities(), before - 1);
}

#[test]
fn a_tile_dragged_onto_the_view_spawns_its_prefab_there() {
    let mut yard = Yard::new();
    yard.open_content_browser();
    let before = yard.count_entities();
    let view = yard.middle_of("viewport_image");
    yard.drag(yard.tile(LAMP), view);
    // The lamp and its bulb.
    assert_eq!(yard.count_entities(), before + 2);
    assert_eq!(yard.selected().len(), 1);
    let spawned = yard.selected().remove(0);
    // A level view puts it on the ground ahead.
    let place = yard.place_of(&spawned);
    assert_eq!(place.y, 0.0);
    assert!((yard.pixels_of(place).x - view.x).abs() < 2.0);
    assert!(yard.status().contains("lamp"), "{}", yard.status());
    assert!(
        yard.content()
            .tiles
            .iter()
            .all(|tile| tile.label_style.text() != "editor_selected")
    );
}

#[test]
fn a_new_particle_effect_is_written_and_its_file_opened() {
    let mut yard = Yard::new();
    yard.open_content_browser();
    yard.right_click_at(yard.tile(LAMP));
    assert!(yard.shows("content_menu_popup"));

    yard.press(KeyCode::Escape, &[]);
    let ask_for_copy_of_campfire = |yard: &mut Yard| {
        yard.run_by_name("New Particle Effect");
        assert!(yard.dialog().show_tiles);
        yard.answer("campfire");
    };
    ask_for_copy_of_campfire(&mut yard);
    let typed = |yard: &Yard| {
        let editor = yard.editor.borrow();
        editor.shell().field_text("dialog_field").to_owned()
    };
    assert_eq!(typed(&yard), "game://particles/new_effect.particle.json");
    yard.answer("sparks");
    assert!(!yard.shows("dialog_field"));
    assert!(yard.status().contains("sparks"), "{}", yard.status());
    let sparks = yard
        .folder
        .path()
        .join("game/particles/sparks.particle.json");
    let written = fs::read(&sparks).unwrap();
    let campfire = "engine://particles/campfire.particle.json";
    let campfire = yard.commands.runtime().files().read_bytes(campfire);
    assert_eq!(written, campfire.unwrap());

    // The file of the first one stays, and so does the question.
    ask_for_copy_of_campfire(&mut yard);
    yard.answer("sparks");
    assert!(yard.shows("dialog_field"));
    assert_eq!(fs::read(&sparks).unwrap(), written);
}
