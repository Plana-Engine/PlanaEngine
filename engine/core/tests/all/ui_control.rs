use plana_core::json::Json;
use plana_core::reflect::{FieldFilter, FieldValue};
use plana_core::ui_control::{UiControlValue, UiTextEdit};

fn read(text: &str) -> Result<UiControlValue, String> {
    let json = Json::parse(text.as_bytes()).unwrap();
    UiControlValue::from_json(&json, FieldFilter::All).map_err(|error| error.message)
}

#[test]
fn a_control_value_is_written_as_its_kind_and_read_back() {
    for (value, text) in [
        (UiControlValue::Pressed, r#""Pressed""#),
        (UiControlValue::Checked(true), r#"{"Checked":true}"#),
        (UiControlValue::Slider(0.1), r#"{"Slider":0.1}"#),
        (UiControlValue::Option(2), r#"{"Option":2}"#),
        (
            UiControlValue::TextEdit(UiTextEdit::Left),
            r#"{"TextEdit":"Left"}"#,
        ),
    ] {
        assert_eq!(value.to_json(FieldFilter::All).to_compact_text(), text);
        assert_eq!(read(text), Ok(value));
    }
}

#[test]
fn a_wrong_control_value_says_what_is_allowed() {
    let refusal = |text| read(text).unwrap_err();
    assert!(refusal(r#"{"Cheked": true}"#).contains("Checked"));
    assert!(refusal(r#"{"Checked": 1}"#).starts_with("Checked: expected boolean"));
    assert!(refusal(r#"{"Checked": true, "Slider": 1}"#).contains("one kind of control"));
    assert!(refusal("null").contains("one kind of control"));
}
