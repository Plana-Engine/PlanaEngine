use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Vec2, Vec3};
use plana_core::string_id::StringId;
use plana_editor::input_keys::{KeyRow, list_key_uses, read_keys, show_key, show_keys};
use plana_platform::input::KeyCode;
use plana_platform::input_actions::{FREE_FLY_CAMERA_INPUT_CONTEXT, InputBindingsParams};
use plana_platform::input_prompts::InputDeviceKind;
use plana_render_extract::RenderTuning;
use plana_world::world::TuningOwner;
use plana_world::{Reflect, Resource};

use crate::yard::Yard;

const LIST: &str = "project_settings_rows";

/// A color to pick
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(tuning = "color_probe")]
struct ColorProbe {
    #[field(default = Vec3::new(0.2, 0.4, 0.6), linear_color, range(0.0, 1.0))]
    tint: Vec3,
}

impl Yard {
    fn open_project_settings(&mut self) {
        let mut editor = self.editor.borrow_mut();
        editor.run_command(
            &mut self.commands,
            plana_editor::shortcuts::ShortcutCommand::OpenProjectSettings,
        );
        drop(editor);
        self.step(2);
    }
    fn search_settings(&mut self, text: &str) {
        self.click("project_settings_search");
        self.type_text(text);
    }
    fn pick_category(&mut self, place: u32) {
        let list = self.node("project_categories");
        let row = Vec2::new(40.0, 26.0 * place as f32 + 13.0);
        self.click_at(list.min_pixels + row, &[]);
        self.step(1);
    }
    fn has_auto_exposure(&self) -> bool {
        self.world().tuning::<RenderTuning>().auto_exposure_enabled
    }
    fn fly_up_keys(&self) -> Vec<KeyCode> {
        let bindings = self.world().tuning::<InputBindingsParams>();
        let context = &bindings.contexts[&FREE_FLY_CAMERA_INPUT_CONTEXT];
        context.actions[&StringId::new("fly_up")].0.clone()
    }
}

#[test]
fn a_search_goes_through_every_category_until_one_is_picked() {
    let mut yard = Yard::new();
    let start = yard.has_auto_exposure();
    yard.open_project_settings();
    assert_eq!(yard.labels_in(LIST)[0], "render");
    assert_eq!(yard.row_in(LIST, "render").note, "");
    yard.search_settings("AutoExposureEnabled");
    assert_eq!(yard.labels_in(LIST)[0], "Rendering: render");
    yard.click_at(yard.place_in(LIST, "Auto Exposure Enabled", 0.46), &[]);
    assert_ne!(yard.has_auto_exposure(), start);
    assert_eq!(
        yard.labels_in(LIST)[..2],
        ["Rendering: render *", "Auto Exposure Enabled *"]
    );
    yard.pick_category(1);
    assert_eq!(yard.labels_in(LIST), [""; 0]);

    yard.undo();
    assert_eq!(yard.has_auto_exposure(), start);
    yard.click("project_settings_close");
    assert!(!yard.shows("project_settings_window"));
}

#[test]
fn a_tuning_of_the_engine_says_that_it_is_for_every_game() {
    let mut yard = Yard::new();
    yard.open_project_settings();
    yard.pick_category(2);
    assert_eq!(yard.row_in(LIST, "physics_layers").note, "every game");
}

#[test]
fn unsaved_values_are_discarded_with_a_button() {
    let mut yard = Yard::new();
    yard.open_project_settings();
    let start = yard.has_auto_exposure();
    let labels = yard.labels_in(LIST);
    assert!(
        labels
            .last()
            .unwrap()
            .starts_with("Save game://tuning/render")
    );
    yard.run(
        "tuning_patch",
        json_object! { "Domain": "render", "Patch": json_object! { "AutoExposureEnabled": !start } },
    );
    yard.search_settings("auto exposure enabled");
    let discard = "Discard: back to the file's values";
    yard.click_at(yard.place_in(LIST, discard, 0.2), &[]);
    assert_eq!(yard.has_auto_exposure(), start);
    assert!(!yard.labels_in(LIST).contains(&discard.to_owned()));
}

#[test]
fn lists_of_keys_read_and_write_as_words() {
    use KeyCode::{Digit1, F10, GamepadSouth, KeyW, LeftShift};
    assert_eq!(
        show_keys(&[KeyW, Digit1, LeftShift, F10]),
        "W, 1, Left Shift, F10"
    );
    let read = read_keys("w, 1,left shift , F10,");
    assert_eq!(read, (vec![KeyW, Digit1, LeftShift, F10], Vec::new()));
    let read = read_keys("GamepadSouth, Jmp");
    assert_eq!(read, (vec![GamepadSouth], vec!["Jmp".to_owned()]));
    // The text of every key names that key and no other.
    for key in KeyCode::all() {
        assert_eq!(read_keys(&show_key(key)).0, [key]);
    }
}

#[test]
fn an_edit_replaces_the_keys_of_one_device() {
    use InputDeviceKind::{Gamepad, KeyboardMouse};
    use KeyCode::{Enter, GamepadEast, GamepadSouth, KeyJ, Space};
    let names = |names: &[&str]| Json::Array(names.iter().map(|name| (*name).into()).collect());
    let jump = KeyRow {
        path: ["Contexts", "Default", "Actions", "jump"]
            .map(str::to_owned)
            .into(),
        current: names(&["Space", "GamepadSouth", "KeyJ"]),
    };
    let replaced = jump.replace_keys_of(KeyboardMouse, &[Enter]);
    assert_eq!(replaced, names(&["Enter", "GamepadSouth"]));
    assert_eq!(
        jump.replace_keys_of(Gamepad, &[]),
        names(&["Space", "KeyJ"])
    );
    // The same keys again keep the list, its order included.
    assert_eq!(
        jump.replace_keys_of(KeyboardMouse, &[Space, KeyJ]),
        jump.current
    );
    let replaced = jump.replace_keys_of(KeyboardMouse, &[Space, GamepadSouth, GamepadEast]);
    assert_eq!(replaced, names(&["Space", "GamepadSouth", "GamepadEast"]));

    let context = json_object! {
        "Move": json_object! { "Forward": names(&["KeyJ"]) },
        "Actions": json_object! { "jump": jump.current.clone(), "duck": names(&["KeyJ"]) },
    };
    let bindings = json_object! { "Contexts": json_object! { "Default": context } };
    assert_eq!(
        list_key_uses(&bindings, &jump.path, KeyJ),
        "duck, Move/Forward"
    );
    assert_eq!(list_key_uses(&bindings, &jump.path, Space), "");
}

#[test]
fn a_pressed_key_is_added_to_an_action() {
    let mut yard = Yard::new();
    yard.open_project_settings();
    yard.search_settings("fly_up");
    let add = yard.place_in(LIST, "fly_up", 1.0) - Vec2::new(24.0, 0.0);
    let start = yard.fly_up_keys();
    yard.click_at(add, &[]);
    assert!(yard.status().contains("fly_up"), "{}", yard.status());
    // Escape ends the wait alone; the window stays.
    yard.press(KeyCode::Escape, &[]);
    assert!(yard.shows("project_settings_window"));
    assert_eq!(yard.fly_up_keys(), start);
    yard.click_at(add, &[]);
    yard.press(KeyCode::KeyT, &[]);
    let mut added = [start, vec![KeyCode::KeyT]].concat();
    assert_eq!(yard.fly_up_keys(), added);
    // The row waits for one key alone.
    yard.press(KeyCode::KeyY, &[]);
    assert_eq!(yard.fly_up_keys(), added);
    let bindings = yard.world().tuning::<InputBindingsParams>();
    let context = &bindings.contexts[&FREE_FLY_CAMERA_INPUT_CONTEXT];
    assert!(context.actions.contains_key(&StringId::new("fly_down")));

    // The gamepad's field is left of the button, and leaves the keyboard's keys alone.
    yard.click_at(add - Vec2::new(60.0, 0.0), &[]);
    yard.type_text("Gamepad South, Jmp");
    yard.click("project_settings_title_row");
    yard.step(1);
    added.push(KeyCode::GamepadSouth);
    assert_eq!(yard.fly_up_keys(), added);
    assert!(yard.status().contains("Jmp"), "{}", yard.status());
}

#[test]
fn a_color_is_picked_inside_the_window() {
    let mut yard = Yard::new();
    let world = &mut yard.commands.runtime_mut().world;
    world.register_tuning::<ColorProbe>(TuningOwner::Game);
    let tint = |yard: &Yard| yard.world().tuning::<ColorProbe>().tint;
    yard.open_project_settings();
    yard.search_settings("tint");
    let open = yard.place_in(LIST, "Tint", 0.46);
    yard.click_at(open, &[]);
    yard.step(2);
    let window = yard.node("project_settings_window");
    let square = yard.node("value_square");
    let list = yard.node(LIST);
    assert!(square.min_pixels.x > window.min_pixels.x);
    assert!(square.min_pixels.y > list.min_pixels.y + 48.0);
    assert!(square.max_pixels().y < window.max_pixels().y);

    let start = tint(&yard);
    yard.click_at(square.min_pixels + Vec2::new(4.0, 4.0), &[]);
    let picked = tint(&yard);
    assert_ne!(picked, start);
    // The top left corner is almost white.
    assert!(picked.x.min(picked.y).min(picked.z) > 0.8, "{picked:?}");
    // A click that closes a menu is none on the color under it.
    yard.click("menu_file");
    yard.click_at(square.min_pixels + square.size_pixels * 0.8, &[]);
    assert_eq!(tint(&yard), picked);

    yard.click("value_before");
    let back = tint(&yard);
    assert!((back - start).length() < 1e-3, "{back:?}");
    yard.click_at(open, &[]);
    yard.step(1);
    assert!(!yard.shows("value_square"));
}
