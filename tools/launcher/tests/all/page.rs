use std::collections::BTreeSet;
use std::path::Path;
use std::sync::Arc;

use plana_core::error::Error;
use plana_core::json::Json;
use plana_launcher::page::{PageAction, PageContext, PageMode, page_json};
use plana_launcher::session::{DownloadProgress, LauncherPhase, LauncherState};

use crate::release;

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

fn keys(object: &Json) -> BTreeSet<&str> {
    object.members().keys().map(String::as_str).collect()
}

#[test]
fn the_page_reads_only_what_the_program_sends() {
    let newest = Some(Arc::new(release("1")));
    let state = LauncherState {
        phase: LauncherPhase::Ready,
        is_offline: false,
        is_engine_running: false,
        is_launcher_new: false,
        latest: newest.clone(),
        installed: newest,
        download: DownloadProgress::default(),
        kept_change_count: 0,
        failure: Some(Error::invalid("damaged")),
    };
    let context = PageContext {
        mode: PageMode::Launcher,
        install_folder: Path::new("/engine"),
        free_bytes: 1,
        notice: None,
        unsupported_graphics: None,
    };
    let page = page_json(&state, context);
    let read = words_after(SCRIPT, "state.");
    assert!(read.len() > 15, "{read:?}");
    assert!(read.is_subset(&keys(&page)), "{read:?}");

    let product = page.get("Products").at(0);
    let mut read = BTreeSet::new();
    for before in ["product.", "product?.", "selected.", "selected?."] {
        read.extend(words_after(SCRIPT, before));
    }
    assert!(read.len() > 5, "{read:?}");
    assert!(read.is_subset(&keys(product)), "{read:?}");
}

#[test]
fn the_program_knows_every_action_of_the_page() {
    let mut actions = words_after(SCRIPT, "send(\"");
    actions.extend(words_after(PAGE, "data-action=\""));
    actions.extend(words_after(PAGE, "data-confirm=\""));
    assert!(actions.len() > 15, "{actions:?}");
    for action in actions {
        let message = format!(r#"{{"Action": "{action}", "Product": "ui"}}"#);
        assert!(PageAction::parse(&message).is_ok(), "{action}");
    }
    let get = PageAction::parse(r#"{"Action": "get", "Product": "ui"}"#);
    assert_eq!(get, Ok(PageAction::Get("ui".to_owned())));
    assert!(PageAction::parse(r#"{"Action": "get"}"#).is_err());
    assert!(PageAction::parse(r#"{"Action": "dance"}"#).is_err());
}
