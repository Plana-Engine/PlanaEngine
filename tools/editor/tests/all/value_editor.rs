use std::sync::LazyLock;

use plana_core::json::Json;
use plana_core::math::Vec4;
use plana_core::reflect::FieldInfo;
use plana_core::string_id::StringId;
use plana_core::ui_control::{UiControlValue, UiTextEdit};
use plana_editor::color::PickedColor;
use plana_editor::fields::{FieldOwner, FieldValue, OpenValue, ValueNotice, ValueShape};
use plana_ui::resources::UiRequestedAction;

fn asked(action: &str) -> UiRequestedAction {
    UiRequestedAction {
        action: StringId::new(action),
        ..UiRequestedAction::default()
    }
}
fn typed(action: &str, text: &str) -> UiRequestedAction {
    UiRequestedAction {
        value: UiControlValue {
            text_edit: Some(UiTextEdit::Submitted),
            ..UiControlValue::default()
        },
        text: text.to_owned(),
        ..asked(action)
    }
}
fn parse(text: &str) -> Json {
    Json::parse(text.as_bytes()).unwrap()
}

fn value(field: &'static FieldInfo, shape: ValueShape, held: &Json) -> FieldValue {
    let mut values = Json::object();
    values.set(field.key, held.clone());
    FieldValue {
        shape,
        ..FieldValue::read(FieldOwner::Tuning("effect"), &[], field, &values)
    }
}
fn curve(keys: &str) -> FieldValue {
    static SCALE: LazyLock<FieldInfo> = LazyLock::new(|| FieldInfo::of::<f32>("Scale"));
    value(&SCALE, ValueShape::LifeKeys, &parse(keys))
}
fn color(held: &Json) -> FieldValue {
    static COLOR: LazyLock<FieldInfo> = LazyLock::new(|| {
        let mut field = FieldInfo::of::<plana_core::math::Vec3>("Color");
        field.flags.linear_color = true;
        field.maximum = Some(20.0);
        field
    });
    value(&COLOR, ValueShape::Plain, held)
}

fn is_near(left: Vec4, right: Vec4) -> bool {
    (left - right)
        .to_array()
        .iter()
        .all(|off| off.abs() < 0.0005)
}

#[test]
fn a_linear_color_is_the_same_again_after_it_was_picked() {
    for color in [
        Vec4::new(0.2, 0.6, 0.05, 0.5),
        Vec4::new(0.0, 0.01, 0.9, 1.0),
        Vec4::new(4.0, 1.0, 0.0, 1.0),
        Vec4::new(0.3, 0.3, 0.3, 1.0),
        Vec4::new(0.5, 0.1, 0.4, 1.0),
        Vec4::ZERO,
    ] {
        let picked = PickedColor::default().pick_linear(color);
        assert!(is_near(picked.to_linear(), color), "{color:?} {picked:?}");
    }
    let fire = PickedColor::default().pick_linear(Vec4::new(4.0, 1.0, 0.0, 1.0));
    assert!((fire.brightness - 4.0).abs() < 1e-4);
    assert!((fire.value - 1.0).abs() < 1e-4);
}

#[test]
fn a_grey_keeps_the_hue_and_a_black_the_saturation_picked_before() {
    let blue = PickedColor {
        hue: 0.6,
        saturation: 0.8,
        value: 0.5,
        ..PickedColor::default()
    };
    let grey = blue.pick_linear(Vec4::new(0.5, 0.5, 0.5, 1.0));
    assert_eq!([grey.hue, grey.saturation], [0.6, 0.0]);
    let black = blue.pick_linear(Vec4::new(0.0, 0.0, 0.0, 1.0));
    assert_eq!([black.saturation, black.value], [0.8, 0.0]);
}

#[test]
fn a_color_reads_the_hex_text_that_it_shows() {
    let bright = PickedColor {
        brightness: 3.0,
        ..PickedColor::default()
    };
    let orange = bright.read_hex_text("#ff8000").unwrap();
    assert_eq!(orange.to_hex_text(false), "#ff8000");
    assert_eq!([orange.brightness, orange.alpha], [3.0, 1.0]);
    let read = |text| Some(bright.read_hex_text(text)?.to_hex_text(true));
    assert_eq!(read("10203040").unwrap(), "#10203040");
    assert_eq!(read(" #f80").unwrap(), "#ff8800ff");
    assert_eq!(
        [read("#ff80"), read("orange"), read("")],
        [None, None, None]
    );
}

#[test]
fn the_fields_change_one_key_and_keep_the_keys_in_order() {
    let mut open = OpenValue::new(curve("[[0.0, 0.5], [0.4, 1.0], [1.0, 0.2]]"));
    let mut edit = |asked: UiRequestedAction| open.read_edit(&asked);
    let number = edit(typed("editor.value_number", "0.7"));
    assert_eq!(
        number.changed,
        Some(parse("[[0.0, 0.7], [0.4, 1.0], [1.0, 0.2]]"))
    );
    let life = edit(typed("editor.value_life", "0.9"));
    assert_eq!(
        life.changed,
        Some(parse("[[0.399, 0.5], [0.4, 1.0], [1.0, 0.2]]"))
    );
    assert_eq!(life.notice, Some(ValueNotice::AtMost(0.399)));
    let late = edit(typed("editor.value_life", "late"));
    assert_eq!(
        (late.changed, late.notice),
        (None, Some(ValueNotice::NotANumber))
    );
    let fewer = edit(asked("editor.value_remove_key"));
    assert_eq!(fewer.changed, Some(parse("[[0.4, 1.0], [1.0, 0.2]]")));
}

#[test]
fn the_fields_and_the_button_of_a_color_write_linear_colors() {
    let before = parse("[0.5, 0.25, 0.1]");
    let mut open = OpenValue::new(color(&before));
    let red = open
        .read_edit(&typed("editor.value_hex", "#ff0000"))
        .changed;
    let red = red.unwrap();
    assert_eq!(red, parse("[1.0, 0.0, 0.0]"));
    open.show(color(&red), None);
    // The text that is there already changes nothing.
    assert_eq!(
        open.read_edit(&typed("editor.value_hex", "#ff0000"))
            .changed,
        None
    );
    let brighter = open.read_edit(&typed("editor.value_brightness", "2.5"));
    assert_eq!(brighter.changed, Some(parse("[2.5, 0.0, 0.0]")));
    let brightest = open.read_edit(&typed("editor.value_brightness", "50"));
    assert_eq!(brightest.notice, Some(ValueNotice::AtMost(20.0)));
    let restored = open.read_edit(&asked("editor.value_restore"));
    assert_eq!(restored.changed, Some(before));
}
