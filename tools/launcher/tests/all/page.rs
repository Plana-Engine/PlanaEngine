use std::collections::BTreeSet;

use plana_launcher::page::PageAction;

const SCRIPT: &str = include_str!("../../ui/launcher.js");
const PAGE: &str = include_str!("../../ui/index.html");

/// The words that follow `before` in the text.
fn words_after<'a>(text: &'a str, before: &str) -> BTreeSet<&'a str> {
    let is_in_word = |c: char| c.is_alphanumeric() || c == '_';
    text.match_indices(before)
        .filter(|(start, _)| !text[..*start].ends_with(is_in_word))
        .map(|(start, _)| {
            let rest = &text[start + before.len()..];
            &rest[..rest.find(|c| !is_in_word(c)).unwrap_or(rest.len())]
        })
        .collect()
}

#[test]
fn the_program_knows_every_action_of_the_page() {
    let mut actions = words_after(SCRIPT, "send(\"");
    actions.extend(words_after(PAGE, "data-action=\""));
    actions.extend(words_after(PAGE, "data-confirm=\""));
    assert!(actions.len() > 15, "{actions:?}");
    for action in actions {
        let named = r#""product": "ui", "folder": "/a", "name": "a", "display_name": "A""#;
        let message = format!(r#"{{"action": "{action}", {named}}}"#);
        assert!(PageAction::parse(&message).is_ok(), "{action}");
    }
    let get = PageAction::parse(r#"{"action": "get", "product": "ui"}"#);
    assert_eq!(get, Ok(PageAction::Get("ui".to_owned())));
    assert!(PageAction::parse(r#"{"action": "get"}"#).is_err());
    assert!(PageAction::parse(r#"{"action": "dance"}"#).is_err());
}
