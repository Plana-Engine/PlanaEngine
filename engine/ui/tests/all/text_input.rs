use plana_core::json::Json;
use plana_core::math::Vec2;
use plana_core::reflect::Reflect;
use plana_core::ui_control::{UiControlValue, UiTextEdit};
use plana_ui::components::{
    NodeRuntime, Panel, ScrollPosition, TextInput, TextInputRuntime, TextRuntime,
};
use plana_ui::resources::{
    UiDirection, UiEdit, UiEditKey, UiInput, UiInputResult, UiRequestedAction,
};
use plana_world::ViewModel;
use plana_world::entity::EntityId;

use crate::support::{TestUi, at, id, json, pointer, replaced};

#[derive(Clone, Debug, Reflect, ViewModel)]
struct ProfileViewModel {
    name: String,
}

const NAME_ENTRY: &str = r#"{"schema_version": 5, "screen": "name_entry", "input_mode": "menu", "entities": [
    {"name": "name", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "100px", "width": "400px", "height": "60px",
               "overflow_x": "Scroll"},
      "Panel": {}, "Button": {"style": "text_input"},
      "TextInput": {"style": "text_input", "max_characters": 20},
      "ScrollPosition": {}, "UiAction": {"name": "profile.name"},
      "UiBind": {"bindings": [{"to": "TextInput.text", "from": "ProfileViewModel.name"}]}}},
    {"name": "value", "components": {
      "Node": {"flex_shrink_factor": 0}, "Text": {"key": "placeholder", "style": "body"},
      "TextLayout": {"line_break": "NoWrap"}, "ChildOf": {"parent": "name"}}},
    {"name": "ok", "components": {
      "Node": {"position_type": "Absolute", "left": "100px", "top": "300px", "width": "400px", "height": "60px"},
      "Button": {"style": "button"}}}]}"#;

const ON_NOTHING: Vec2 = Vec2::new(900.0, 500.0);

struct Field {
    test: TestUi,
    entity: EntityId,
    /// Everything asked for so far.
    asked: Vec<UiRequestedAction>,
}

impl Field {
    fn new() -> Self {
        Self::on(&json(NAME_ENTRY))
    }
    fn on(screen: &Json) -> Self {
        let profile = ProfileViewModel {
            name: String::new(),
        };
        let mut test = TestUi::new().with_game(profile);
        test.allow_actions(&["profile.name"]);
        test.load_json(screen);
        test.update();
        Self {
            entity: test.entity("name"),
            test,
            asked: Vec::new(),
        }
    }
    /// With the caret in it.
    fn edited() -> Self {
        let mut field = Self::new();
        field.click("name");
        field
    }

    fn input(&mut self, input: UiInput) -> UiInputResult {
        let result = self.test.input(input);
        self.asked.extend(result.actions.iter().cloned());
        self.test.update();
        result
    }
    fn click_at(&mut self, pixels: Vec2) {
        self.input(UiInput {
            pointer_pressed: true,
            pointer_down: true,
            ..pointer(pixels)
        });
        self.input(UiInput {
            pointer_released: true,
            ..pointer(pixels)
        });
    }
    fn click(&mut self, name: &str) {
        self.click_at(self.test.center(name));
    }
    fn edit(&mut self, edits: Vec<UiEdit>) -> UiInputResult {
        self.input(UiInput {
            edits,
            ..UiInput::default()
        })
    }
    fn press(&mut self, key: UiEditKey) -> UiInputResult {
        self.edit(vec![key.into()])
    }
    fn select(&mut self, key: UiEditKey) {
        self.edit(vec![UiEdit {
            extend: true,
            ..key.into()
        }]);
    }
    fn typed(&mut self, text: &str) -> UiInputResult {
        self.press(UiEditKey::Type(text.into()))
    }
    fn compose(&mut self, text: &str, edits: Vec<UiEdit>) -> UiInputResult {
        self.input(UiInput {
            composing_text: text.into(),
            edits,
            ..UiInput::default()
        })
    }
    fn set_name(&mut self, name: &str) {
        self.test.game_mut::<ProfileViewModel>().name = name.into();
    }
    fn change(&mut self, change: impl FnOnce(&mut TextInput)) {
        change(self.test.world().get_mut::<TextInput>(self.entity).unwrap());
    }

    fn text(&self) -> &str {
        &self.test.get::<TextInput>(self.entity).text
    }
    fn shown(&self) -> &str {
        &self.test.of::<TextRuntime>("value").string
    }
    fn state(&self) -> &TextInputRuntime {
        self.test.get(self.entity)
    }
    /// The selected end that stays, and the caret.
    fn selection(&self) -> (u32, u32) {
        (self.state().anchor_byte, self.state().caret_byte)
    }
    fn caret(&self) -> u32 {
        self.state().caret_byte
    }
    fn panel(&self) -> String {
        let panel: &Panel = self.test.get(self.entity);
        panel.style.text().to_owned()
    }
    fn last_edit(&self) -> (UiTextEdit, &str) {
        let last = self.asked.last().unwrap();
        let UiControlValue::TextEdit(edit) = last.value else {
            panic!("{:?} is no edit", last.value);
        };
        (edit, &last.text)
    }
    fn was_left_with(&self, text: &str) -> bool {
        let mut asked = self.asked.iter();
        asked.any(|it| it.value == UiControlValue::TextEdit(UiTextEdit::Left) && it.text == text)
    }
}

#[test]
fn a_field_shows_its_placeholder_until_something_is_typed() {
    let mut field = Field::new();
    assert_eq!(field.shown(), "placeholder");
    assert!(!field.state().editing);
    let style = |field: &Field| field.test.of::<TextRuntime>("value").style;
    assert_eq!(style(&field), Some(id("placeholder")));
    field.click("name");
    field.typed("a");
    field.test.update();
    assert_eq!(style(&field), Some(id("body")));
}

/// The field with a name typed into it.
fn type_mina() -> Field {
    let mut field = Field::edited();
    assert!(field.state().editing);
    let typed = field.typed("Mina");
    assert!(typed.text_area.is_some() && typed.all_input_used);
    field
}

#[test]
fn typing_asks_for_the_action_of_the_field_with_its_text() {
    let mut field = type_mina();
    assert_eq!(field.text(), "Mina");
    assert_eq!(field.shown(), "Mina");
    assert_eq!(field.caret(), 4);
    assert_eq!(field.asked.len(), 1);
    assert_eq!(field.asked[0].action, id("profile.name"));
    assert_eq!(field.asked[0].row, None);
    assert_eq!(field.last_edit(), (UiTextEdit::Typed, "Mina"));

    // The value of the game waits until the field is not edited.
    field.set_name("Old");
    field.test.update();
    assert_eq!(field.text(), "Mina");
}

#[test]
fn enter_submits_and_escape_only_ends_the_editing() {
    let mut field = type_mina();
    field.press(UiEditKey::Submit);
    assert!(!field.state().editing);
    assert_eq!(field.asked.len(), 2);
    assert_eq!(field.last_edit(), (UiTextEdit::Submitted, "Mina"));
    assert_eq!(field.test.focused(), None);
    assert_ne!(field.panel(), "text_input_hovered");

    let mut field = type_mina();
    field.press(UiEditKey::Cancel);
    assert!(!field.state().editing);
    assert_eq!(field.asked.len(), 1);
    field.set_name("Old name");
    field.test.update();
    assert_eq!(field.text(), "Old name");
}

#[test]
fn a_click_on_something_else_leaves_the_field() {
    let mut field = type_mina();
    field.set_name("Mina");
    field.click("ok");
    assert!(!field.state().editing);
    assert!(field.was_left_with("Mina"));
    assert_eq!(field.typed("x").text_area, None);
    assert_eq!(field.text(), "Mina");

    let mut field = type_mina();
    field.set_name("Mina");
    field.input(pointer(ON_NOTHING));
    field.test.update();
    assert!(field.state().editing);
    assert_eq!(field.panel(), "text_input_hovered");
    field.click_at(ON_NOTHING);
    field.test.update();
    assert!(!field.state().editing);
    assert_eq!(field.test.focused(), None);
    assert_eq!(field.panel(), "text_input");
    assert!(field.was_left_with("Mina"));
}

#[test]
fn the_end_of_editing_gives_up_the_focus_on_a_screen_over_the_game() {
    let mut field = Field::on(&json(&replaced(NAME_ENTRY, r#""input_mode": "menu","#, "")));
    field.click("name");
    assert!(field.state().editing);
    field.press(UiEditKey::Cancel);
    field.test.update();
    assert!(!field.state().editing);
    assert_eq!(field.test.focused(), None);
    assert_eq!(field.panel(), "text_input");
}

#[test]
fn leaving_a_field_that_nobody_typed_in_asks_for_nothing() {
    let mut field = Field::edited();
    // The old value on the screen must not come back over this one.
    field.set_name("Mina");
    field.click("ok");
    assert!(!field.state().editing);
    assert_eq!(field.asked, []);
    assert_eq!(field.text(), "Mina");
}

#[test]
fn a_program_can_start_the_editing_with_a_text() {
    let mut field = Field::new();
    assert!(field.test.ui.edit_text("name", Some("Mina".into())));
    assert!(field.state().editing);
    assert_eq!(field.selection(), (4, 4));
    assert_eq!(field.text(), "Mina");
    field.typed("!");
    assert_eq!(field.text(), "Mina!");
    for not_a_field in ["ok", "missing"] {
        assert!(!field.test.ui.edit_text(not_a_field, Some("x".into())));
    }
}

#[test]
fn hangul_being_composed_shows_at_the_caret_until_it_is_finished() {
    let mut field = Field::edited();
    field.typed("A");
    field.press(UiEditKey::Home);
    field.compose("ㅎ", vec![]);
    assert_eq!(field.shown(), "ㅎA");
    field.compose("하", vec![]);
    // The IME handles Backspace itself while it builds the syllable.
    field.compose("한", vec![UiEditKey::Backspace.into()]);
    assert_eq!(field.shown(), "한A");
    assert_eq!(field.text(), "A");
    assert_eq!(field.state().composition, "한");

    field.compose("ㄱ", vec![UiEditKey::Type("한".into()).into()]);
    assert_eq!(field.text(), "한A");
    assert_eq!(field.shown(), "한ㄱA");
    field.typed("글");
    assert_eq!(field.text(), "한글A");
    assert_eq!(field.state().composition, "");
    assert_eq!(field.caret(), 6);
}

#[test]
fn a_key_that_ends_a_syllable_also_moves_the_caret() {
    let mut field = Field::edited();
    field.compose("가", vec![]);
    let finished = UiEditKey::Type("가".into());
    field.edit(vec![finished.into(), UiEditKey::Left.into()]);
    assert_eq!(field.text(), "가");
    assert_eq!(field.caret(), 0);

    field.compose("나", vec![]);
    field.compose("나", vec![UiEditKey::End.into()]);
    assert_eq!(field.shown(), "나가");
}

#[test]
fn the_caret_stays_lit_while_hangul_is_composed() {
    let mut field = Field::edited();
    let mut moved_sec = |text: &str| {
        field.compose(text, vec![]);
        field.state().caret_moved_sec
    };
    let empty = moved_sec("");
    let first = moved_sec("ㅎ");
    let second = moved_sec("하");
    assert!(empty < first && first < second);
    assert_eq!(moved_sec("하"), second);
}

#[test]
fn the_ime_is_told_where_the_caret_is() {
    let mut field = Field::edited();
    let mut caret_offset = |typed: &str, composed: &str| {
        field.typed(typed);
        field.compose(composed, vec![]);
        let area = field.compose(composed, vec![]).text_area.unwrap();
        area.caret_offset_pixels
    };
    let empty = caret_offset("", "");
    let typed = caret_offset("가나", "");
    let composed = caret_offset("", "다");
    assert!(empty >= 0.0 && empty < typed && typed < composed);
}

#[test]
fn an_unfinished_syllable_stays_where_it_was_typed() {
    let compose = || {
        let mut field = Field::edited();
        field.typed("나다");
        field.press(UiEditKey::Home);
        field.compose("가", vec![]);
        field.asked.clear();
        field
    };
    let press_at = |field: &mut Field, pixels: Vec2| {
        field.input(UiInput {
            pointer_pressed: true,
            pointer_down: true,
            composing_text: "가".into(),
            ..pointer(pixels)
        })
    };

    let mut field = compose();
    let right_of_text = field.test.center("name") + at(150.0, 0.0);
    let pressed = press_at(&mut field, right_of_text);
    assert!(pressed.composition_committed && pressed.text_area.is_some());
    assert_eq!(field.text(), "가나다");
    assert_eq!(field.shown(), "가나다");
    assert_eq!(field.caret(), 9);

    let mut field = compose();
    let on_ok = field.test.center("ok");
    let pressed = press_at(&mut field, on_ok);
    assert!(pressed.composition_committed && pressed.text_area.is_none());
    assert!(field.was_left_with("가나다"));

    let mut field = compose();
    field.compose("가", vec![UiEditKey::Submit.into()]);
    assert_eq!(field.last_edit(), (UiTextEdit::Submitted, "가나다"));
}

#[test]
fn keys_select_erase_copy_and_paste_by_character() {
    let mut field = Field::edited();
    field.typed("한글 abc");
    field.press(UiEditKey::Left);
    field.select(UiEditKey::Left);
    field.select(UiEditKey::Left);
    assert_eq!(field.selection(), (9, 7));
    let copied = field.press(UiEditKey::Copy).copied_text;
    assert_eq!(copied.as_deref(), Some("ab"));
    field.press(UiEditKey::Backspace);
    assert_eq!(field.text(), "한글 c");

    field.press(UiEditKey::Home);
    field.press(UiEditKey::Delete);
    assert_eq!(field.text(), "글 c");
    field.press(UiEditKey::End);
    field.press(UiEditKey::Backspace);
    assert_eq!(field.text(), "글 ");

    field.input(UiInput {
        edits: vec![UiEditKey::Paste.into()],
        clipboard_text: "x\ny".into(),
        ..UiInput::default()
    });
    assert_eq!(field.text(), "글 x y");
    field.press(UiEditKey::SelectAll);
    let cut = field.press(UiEditKey::Cut).copied_text;
    assert_eq!(cut.as_deref(), Some("글 x y"));
    assert_eq!(field.text(), "");
    assert_eq!(field.shown(), "placeholder");
}

#[test]
fn a_paste_without_text_is_told_and_typing_goes_on() {
    let mut field = Field::edited();
    field.typed("a");
    field.press(UiEditKey::Paste);
    assert_eq!(field.last_edit(), (UiTextEdit::PastedNoText, "a"));
    field.typed("b");
    assert_eq!(field.text(), "ab");
}

#[test]
fn edits_are_undone_one_after_another_and_redone() {
    let mut field = Field::edited();
    field.typed("a");
    field.typed("b");
    field.press(UiEditKey::Left);
    field.typed("c");
    field.press(UiEditKey::SelectAll);
    field.press(UiEditKey::Delete);
    assert_eq!(field.text(), "");

    field.asked.clear();
    field.press(UiEditKey::Undo);
    assert_eq!(field.text(), "acb");
    assert_eq!(field.last_edit(), (UiTextEdit::Typed, "acb"));
    field.press(UiEditKey::Undo);
    assert_eq!(field.text(), "ab");
    assert_eq!(field.caret(), 1);
    // Letters typed in one go come back together.
    field.press(UiEditKey::Undo);
    assert_eq!(field.text(), "");
    field.press(UiEditKey::Undo);
    assert_eq!(field.text(), "");

    field.press(UiEditKey::Redo);
    field.press(UiEditKey::Redo);
    assert_eq!(field.text(), "acb");
    field.typed("d");
    field.press(UiEditKey::Redo);
    assert_eq!(field.text(), "acbd");

    field.test.ui.edit_text("name", Some("new".into()));
    field.press(UiEditKey::Undo);
    assert_eq!(field.text(), "new");
}

#[test]
fn a_field_that_empties_when_it_is_submitted_goes_on_typing() {
    let mut field = Field::new();
    field.change(|input| input.clear_on_submit = true);
    field.click("name");
    field.typed("hello");
    field.asked.clear();
    assert!(field.press(UiEditKey::Submit).text_area.is_some());
    assert_eq!(field.asked.len(), 1);
    assert_eq!(field.last_edit(), (UiTextEdit::Submitted, "hello"));
    assert_eq!(field.text(), "");
    assert!(field.state().editing);
    field.typed("w");
    assert_eq!(field.text(), "w");
}

#[test]
fn keys_also_go_by_word_and_a_click_with_shift_selects_up_to_it() {
    let mut field = Field::edited();
    field.typed("red lamp_2, on");
    let by_word = |field: &mut Field, key: UiEditKey, extend: bool| {
        field.edit(vec![UiEdit {
            key,
            extend,
            by_word: true,
        }]);
    };
    by_word(&mut field, UiEditKey::Left, false);
    assert_eq!(field.caret(), 12);
    by_word(&mut field, UiEditKey::Left, true);
    assert_eq!(field.selection(), (12, 4));
    by_word(&mut field, UiEditKey::Right, false);
    by_word(&mut field, UiEditKey::Backspace, false);
    assert!(!field.text().contains("lamp_2"));

    field.press(UiEditKey::End);
    let end = field.caret();
    let start = at(102.0, 130.0);
    field.input(UiInput {
        pointer_pressed: true,
        pointer_down: true,
        pointer_extends: true,
        ..pointer(start)
    });
    field.input(UiInput {
        pointer_released: true,
        ..pointer(start)
    });
    assert_eq!(field.selection(), (end, 0));
}

#[test]
fn a_double_click_selects_the_word_from_its_first_letter_to_its_last() {
    for (byte, aside) in [(4, 1.0), (6, 0.0), (8, -1.0)] {
        let mut field = Field::edited();
        field.typed("red lamp on");
        let value: &TextRuntime = field.test.of("value");
        let stop = value.caret_stops.iter().find(|stop| stop.byte == byte);
        let start = field.test.of::<NodeRuntime>("value").position_pixels;
        let place = start + at(stop.unwrap().x_pixels + aside, 5.0);
        field.test.update_after(10.0);
        field.click_at(place);
        field.click_at(place);
        assert_eq!(field.selection(), (4, 8), "{byte}");
    }
}

#[test]
fn a_field_that_selects_on_a_click_takes_a_new_value_at_once() {
    let mut field = Field::new();
    field.change(|input| input.select_on_click = true);
    field.set_name("10");
    field.test.update();
    assert_eq!(field.text(), "10");
    field.click("name");
    assert_eq!(field.selection(), (0, 2));
    field.typed("25");
    assert_eq!(field.text(), "25");
}

#[test]
fn a_field_takes_only_so_many_characters() {
    let mut field = Field::edited();
    field.typed("가나다라마바사아자차카타파하 one two three");
    assert_eq!(field.text(), "가나다라마바사아자차카타파하 one t");
}

#[test]
fn confirm_starts_the_editing_of_a_focused_field_and_navigation_waits_for_its_end() {
    let mut field = Field::new();
    let press = |field: &mut Field, press: fn(&mut UiInput)| {
        let mut input = UiInput::default();
        press(&mut input);
        field.input(input);
    };
    press(&mut field, |it| {
        it.pressed_direction = Some(UiDirection::Up);
    });
    assert_eq!(field.test.focused().unwrap(), "name");
    press(&mut field, |it| it.confirm_pressed = true);
    assert!(field.state().editing);
    assert_eq!(field.asked, []);
    press(&mut field, |it| {
        it.pressed_direction = Some(UiDirection::Down);
    });
    assert_eq!(field.test.focused().unwrap(), "name");

    // Enter is also Confirm, which must not start it again.
    press(&mut field, |it| {
        it.confirm_pressed = true;
        it.edits = vec![UiEditKey::Submit.into()];
    });
    assert!(!field.state().editing);
}

#[test]
fn a_long_text_scrolls_to_keep_the_caret_in_view() {
    let mut field = Field::edited();
    field.typed(&"w".repeat(20));
    field.test.update();
    let scrolled = |field: &Field| {
        let scroll: &ScrollPosition = field.test.get(field.entity);
        scroll.offset_pixels.x
    };
    assert!(scrolled(&field) > 0.0);
    field.test.update();
    assert!(field.test.of::<NodeRuntime>("value").position_pixels.x < 100.0);
    field.press(UiEditKey::Home);
    field.test.update();
    assert!(scrolled(&field) < 0.01);
}

#[test]
fn a_field_needs_a_scrolling_box_and_a_text_on_one_line() {
    let mut test = Field::new().test;
    for (old, new, reason) in [
        (
            r#""overflow_x": "Scroll""#,
            r#""overflow_x": "Clip""#,
            "overflow_x",
        ),
        (r#""TextLayout": {"line_break": "NoWrap"},"#, "", "NoWrap"),
        (
            r#"{"style": "text_input", "max"#,
            r#"{"style": "nope", "max"#,
            "nope",
        ),
        (r#""ScrollPosition": {},"#, "", "ScrollPosition"),
        (r#"{"flex_shrink_factor": 0}"#, "{}", "flex_shrink_factor"),
    ] {
        let error = test.load_error(&replaced(NAME_ENTRY, old, new));
        assert!(error.contains(reason), "{error}");
    }
}

/// Three fields in a row and one elsewhere.
fn make_size_entry() -> Json {
    let mut screen = json(
        r#"{"schema_version": 5, "screen": "size", "entities": [{"name": "row", "components": {
            "Node": {"position_type": "Absolute", "left": "0px", "top": "0px", "width": "600px", "height": "60px"}}}]}"#,
    );
    for name in ["name", "y", "z", "elsewhere"] {
        let place = if name == "elsewhere" {
            r#""Node": {"width": "100px", "height": "60px", "overflow_x": "Scroll", "margin.top": "200px"}"#
        } else {
            r#""Node": {"width": "100px", "height": "60px", "overflow_x": "Scroll"}, "ChildOf": {"parent": "row"}"#
        };
        let entities = &mut screen["entities"];
        entities.push(json(&format!(
            r#"{{"name": "{name}", "components": {{{place}, "Panel": {{}}, "Button": {{"style": "text_input"}},
                "TextInput": {{"style": "text_input"}}, "ScrollPosition": {{}},
                "UiAction": {{"name": "profile.name"}}}}}}"#
        )));
        entities.push(json(&format!(
            r#"{{"name": "{name}_value", "components": {{"Node": {{"flex_shrink_factor": 0}},
                "Text": {{"key": "placeholder", "style": "body"}}, "TextLayout": {{"line_break": "NoWrap"}},
                "ChildOf": {{"parent": "{name}"}}}}}}"#
        )));
    }
    screen
}

#[test]
fn tab_goes_on_in_the_next_field_beside_it_and_back_with_shift() {
    let mut field = Field::on(&make_size_entry());
    let text = |field: &Field, name: &str| field.test.of::<TextInput>(name).text.clone();
    let edited = |field: &Field| {
        let mut names = ["name", "y", "z", "elsewhere"].into_iter();
        names.find(|name| field.test.of::<TextInputRuntime>(name).editing)
    };
    assert!(field.test.ui.edit_text("y", Some("old".into())));
    field.test.update();
    field.click("name");
    // On a slow frame the letter and Tab come together.
    let one = UiEditKey::Type("1".into());
    let tabbed = field.edit(vec![one.into(), UiEditKey::NextField.into()]);
    assert!(tabbed.text_area.is_some());
    assert_eq!(field.last_edit(), (UiTextEdit::Left, "1"));
    assert_eq!(edited(&field), Some("y"));

    field.typed("2");
    assert_eq!(text(&field, "name"), "1");
    assert_eq!(text(&field, "y"), "2");
    field.select(UiEditKey::NextField);
    assert_eq!(edited(&field), Some("name"));
    field.press(UiEditKey::NextField);
    field.press(UiEditKey::NextField);
    field.typed("3");
    assert_eq!(text(&field, "z"), "3");

    assert_eq!(field.press(UiEditKey::NextField).text_area, None);
    assert_eq!(edited(&field), None);
    assert_eq!(field.last_edit().1, "3");
}

#[test]
fn the_letters_and_keys_of_one_frame_edit_in_their_order() {
    let mut field = Field::edited();
    let typed = |text: &str| UiEditKey::Type(text.into());
    let keys = [
        typed("a"),
        UiEditKey::Backspace,
        typed("bc"),
        UiEditKey::Left,
        typed("x"),
    ];
    field.edit(keys.map(UiEdit::from).to_vec());
    assert_eq!(field.text(), "bxc");
}

#[test]
fn a_field_of_many_lines_starts_new_ones_and_moves_between_them() {
    let mut field = Field::edited();
    field.typed("one");
    field.press(UiEditKey::NewLine);
    assert_eq!(field.text(), "one");

    field.change(|input| input.multi_line = true);
    let tall = r#"{"Node": {"height": "300px"}}"#;
    field.test.set(field.entity, tall);
    field.press(UiEditKey::NewLine);
    field.typed("two");
    field.press(UiEditKey::NewLine);
    assert_eq!(field.text(), "one\ntwo\n");
    assert_eq!(field.caret(), 8);

    field.press(UiEditKey::Up);
    assert_eq!(field.caret(), 4);
    field.press(UiEditKey::End);
    assert_eq!(field.caret(), 7);
    field.select(UiEditKey::Up);
    assert_eq!(field.selection(), (7, 3));
    field.press(UiEditKey::Home);
    assert_eq!(field.caret(), 0);

    field.asked.clear();
    field.press(UiEditKey::Up);
    assert_eq!(field.asked.len(), 1);
    assert_eq!(field.last_edit().0, UiTextEdit::Above);
    field.press(UiEditKey::Down);
    assert_eq!(field.caret(), 4);
    field.press(UiEditKey::Down);
    field.press(UiEditKey::Down);
    assert_eq!(field.last_edit().0, UiTextEdit::Below);
}

#[test]
fn up_and_down_leave_the_one_line_of_a_field() {
    let mut field = Field::edited();
    field.typed("7");
    field.press(UiEditKey::Up);
    assert_eq!(field.last_edit().0, UiTextEdit::Above);
    field.press(UiEditKey::Down);
    assert_eq!(field.last_edit().0, UiTextEdit::Below);
    assert_eq!(field.text(), "7");
}

#[test]
fn a_read_only_text_can_be_selected_and_copied() {
    let mut field = Field::new();
    field.set_name("Mina");
    field.change(|input| input.read_only = true);
    field.test.update();
    field.click("name");
    field.press(UiEditKey::SelectAll);
    for key in [UiEditKey::Copy, UiEditKey::Cut] {
        let copied = field.press(key).copied_text;
        assert_eq!(copied.as_deref(), Some("Mina"));
        field.typed("x");
    }
    field.press(UiEditKey::Backspace);
    assert_eq!(field.text(), "Mina");
    assert_eq!(field.asked, []);
}

#[test]
fn a_read_only_text_does_not_show_what_an_ime_composes() {
    let mut field = Field::new();
    field.set_name("Mina");
    field.change(|input| input.read_only = true);
    field.test.update();
    field.click("name");
    field.press(UiEditKey::SelectAll);
    field.compose("ㅎ", vec![]);
    field.compose("", vec![UiEditKey::Type("하".into()).into()]);
    assert_eq!(field.text(), "Mina");
    assert_eq!(field.asked, []);
}

fn field_screen(node: &str, input: &str, text_layout: &str) -> String {
    format!(
        r#"{{"schema_version": 5, "screen": "field", "input_mode": "menu", "entities": [
        {{"name": "field", "components": {{
          "Node": {{"position_type": "Absolute", "left": "100px", "top": "100px", "width": "400px", {node}}},
          "Panel": {{}}, "Button": {{"style": "text_input"}},
          "TextInput": {{"style": "text_input", {input}}},
          "ScrollPosition": {{}}, "UiAction": {{"name": "field.text"}}}}}},
        {{"name": "value", "components": {{
          "Node": {{"flex_shrink_factor": 0}}, "Text": {{"key": "placeholder", "style": "body"}},
          "TextLayout": {{{text_layout}}}, "ChildOf": {{"parent": "field"}}}}}}]}}"#
    )
}
fn open_field(screen: &str, text: &str) -> TestUi {
    let mut test = TestUi::new();
    test.allow_actions(&["field.text"]);
    test.load(screen);
    let field = test.entity("field");
    test.world().get_mut::<TextInput>(field).unwrap().text = text.into();
    test.update();
    test.click_on("field");
    assert!(test.of::<TextInputRuntime>("field").editing);
    test
}

#[test]
fn the_wheel_scrolls_a_field_that_is_typed_in() {
    let screen = field_screen(
        r#""height": "100px", "flex_direction": "Column", "overflow_x": "Clip", "overflow_y": "Scroll""#,
        r#""max_characters": 1000, "multi_line": true"#,
        "",
    );
    let mut test = open_field(&screen, "1\n2\n3\n4\n5\n6\n7\n8\n9\n10\n11\n12");
    test.key(|input| {
        input.edits = vec![UiEditKey::SelectAll.into(), UiEditKey::Right.into()];
    });
    test.update();
    test.update();
    let bottom = test.of::<ScrollPosition>("field").offset_pixels.y;
    assert!(bottom > 200.0, "the caret is at the end: {bottom}");
    let used = test.input(UiInput {
        wheel_steps: 1.0,
        ..pointer(at(300.0, 150.0))
    });
    assert!(used.wheel_used);
    for _ in 0..3 {
        test.update();
    }
    let offset = test.of::<ScrollPosition>("field").offset_pixels.y;
    assert!(offset < bottom - 50.0, "back at {offset} of {bottom}");
}
