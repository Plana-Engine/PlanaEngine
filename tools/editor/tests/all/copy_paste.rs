//! What the keys do with the selected entities, and what the status bar says when they cannot.

use plana_core::json::Json;
use plana_core::json_object;
use plana_platform::input::KeyCode;
use plana_world::components::PointLight;

use crate::yard::{Yard, entity, scene};

const GROUP: &str = "018f3a10-0000-4000-8000-0000000000a1";
const LAMP: &str = "018f3a10-0000-4000-8000-0000000000a2";
const CTRL: [KeyCode; 1] = [KeyCode::LeftControl];

/// A group with a lamp in it.
fn group() -> Yard {
    let lamp = json_object! {
        "Transform": Json::object(),
        "PointLight": Json::object(),
        "ChildOf": json_object! { "Parent": GROUP },
    };
    let root = json_object! { "Transform": Json::object() };
    let entities = vec![entity(GROUP, "group", root), entity(LAMP, "lamp", lamp)];
    Yard::with_scene(&scene(entities))
}

impl Yard {
    #[track_caller]
    pub fn assert_says(&self, text: &str) {
        assert!(self.status().contains(text), "{}", self.status());
    }
    #[track_caller]
    fn name_of_selected(&self) -> String {
        let selected = self.selected();
        assert_eq!(selected.len(), 1);
        self.world().name_of(self.find(&selected[0])).to_owned()
    }
}

#[test]
fn copied_entities_are_pasted_with_all_that_is_under_them_and_undone_in_one_step() {
    let mut yard = group();
    let before = yard.count_entities();
    yard.select(&[GROUP]);
    yard.press(KeyCode::KeyC, &CTRL);
    yard.assert_says("Copied group");
    yard.press(KeyCode::KeyV, &CTRL);
    assert_eq!(yard.count_entities(), before + 2);
    assert_eq!(yard.name_of_selected(), "group 2");
    yard.press(KeyCode::KeyZ, &CTRL);
    assert_eq!(yard.count_entities(), before);
}

#[test]
fn a_cut_entity_comes_back_under_the_same_name() {
    let mut yard = group();
    let before = yard.count_entities();
    yard.select(&[LAMP]);
    yard.press(KeyCode::KeyX, &CTRL);
    assert_eq!(yard.count_entities(), before - 1);
    yard.press(KeyCode::KeyV, &CTRL);
    assert_eq!(yard.count_entities(), before);
    assert_eq!(yard.name_of_selected(), "lamp");
    let pasted = yard.find(&yard.selected()[0]);
    assert!(yard.world().has::<PointLight>(pasted));
}

#[test]
fn a_clipboard_without_entities_is_not_pasted() {
    let mut yard = group();
    let before = yard.count_entities();
    for text in ["a sentence", "5", "{}", r#"{"Entities": 5}"#] {
        let platform = yard.commands.runtime_mut().platform();
        platform.set_clipboard_text(text);
        yard.press(KeyCode::KeyV, &CTRL);
        yard.assert_says("The clipboard holds no entities");
        assert_eq!(yard.count_entities(), before, "{text}");
    }
}

#[test]
fn a_duplicate_has_a_name_of_its_own() {
    let mut yard = group();
    yard.select(&[GROUP]);
    yard.press(KeyCode::KeyD, &CTRL);
    assert_eq!(yard.name_of_selected(), "group 2");
}

#[test]
fn keys_that_have_nothing_to_do_say_so() {
    let mut yard = group();
    for key in [KeyCode::Delete, KeyCode::F2] {
        yard.press(KeyCode::KeyV, &CTRL);
        yard.press(key, &[]);
        yard.assert_says("Select an entity first");
        assert!(!yard.shows("dialog_box"));
    }
    yard.press(KeyCode::F7, &[]);
    yard.assert_says("Pause a play first");
}

#[test]
fn deleting_an_entity_says_that_a_field_still_names_it() {
    let mut yard = Yard::with_scene(&scene(vec![
        entity(
            GROUP,
            "target",
            json_object! { "Transform": Json::object() },
        ),
        entity(
            LAMP,
            "lamp",
            json_object! {
            "Transform": Json::object(),
            "RectLight": json_object! { "SourceMesh": GROUP },
            },
        ),
    ]));
    yard.select(&[GROUP]);
    yard.press(KeyCode::Delete, &[]);
    yard.assert_says("fields still pointing to it: 1");

    yard.run("edit_undo", Json::object());
    yard.select(&[GROUP, LAMP]);
    yard.press(KeyCode::Delete, &[]);
    yard.assert_says("Deleted 2 entities");
    let said = yard.status();
    assert!(!said.contains("fields still pointing"), "{said}");
}
