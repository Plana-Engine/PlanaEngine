//! The unsaved edits of Editors that crashed.

use std::fs;
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

use plana_core::json_object;
use plana_editor::EditorOptions;
use plana_editor::panels::ChatOptions;

use crate::ai_chat::chat_options;
use crate::yard::{POST, Yard, place};

fn keep_edits(folder: &Path, options: &mut EditorOptions) {
    options.chat = Some(ChatOptions {
        keeps_edits: true,
        ..chat_options(folder)
    });
}

/// The edits that an Editor kept which moved the post.
fn kept_by_a_crash() -> (Yard, String) {
    let mut yard = Yard::with_options(keep_edits);
    let components = json_object! { "Transform": place(3.0, 0.0, 0.0) };
    let params = json_object! { "uuid": POST, "components": components };
    yard.run("entity_patch", params);
    let later = Instant::now() + Duration::from_mins(1);
    yard.commands.keep_unsaved_edits(later);
    let file = yard.folder.path().join("ai_chat/unsaved_edits_engine.json");
    let kept = fs::read_to_string(file).expect("the edits are kept");
    (yard, kept)
}

/// An Editor that starts after another one, which used the second folder, crashed.
fn open_after_another_crashed() -> (Yard, PathBuf) {
    let (yard, edits) = kept_by_a_crash();
    let mut kept = PathBuf::new();
    let yard = yard.reopen_with(|folder, options| {
        kept = folder.join("ai_chat_2/unsaved_edits_engine.json");
        fs::create_dir(folder.join("ai_chat_2")).unwrap();
        fs::write(&kept, edits).unwrap();
        keep_edits(folder, options);
    });
    assert!(yard.shows("dialog_confirm"));
    assert_eq!(yard.x_of(POST), 0.0);
    (yard, kept)
}

#[test]
fn the_edits_of_another_editor_that_stopped_are_offered() {
    let (mut yard, kept) = open_after_another_crashed();
    yard.click("dialog_confirm");
    assert_eq!(yard.x_of(POST), 3.0);
    assert!(!kept.exists());
    assert!(!yard.shows("dialog_confirm"));
}

#[test]
fn later_is_an_answer_when_the_scene_does_not_open() {
    let (mut yard, kept) = open_after_another_crashed();
    fs::write(yard.file(crate::yard::YARD), "{").unwrap();
    yard.click("dialog_confirm");
    assert!(yard.shows("dialog_confirm"));
    yard.click("dialog_cancel");
    assert!(!yard.shows("dialog_confirm"));
    assert!(kept.exists());
}

#[test]
fn an_editor_that_still_runs_keeps_its_edits_to_itself() {
    let (yard, edits) = kept_by_a_crash();
    let mut other = None;
    let yard = yard.reopen_with(|folder, options| {
        let folder_of_other = folder.join("ai_chat_2");
        other = plana_editor::panels::ChatFolder::mark(&folder_of_other).ok();
        fs::write(folder_of_other.join("unsaved_edits_engine.json"), edits).unwrap();
        keep_edits(folder, options);
    });
    assert!(other.is_some());
    assert!(!yard.shows("dialog_confirm"));
}

#[test]
fn a_prefab_window_gets_its_edits_back_when_the_prefab_opens_again() {
    let mut yard = Yard::with_options(keep_edits);
    yard.open(crate::yard::LAMP);
    let later = Instant::now() + Duration::from_mins(1);
    yard.run("entity_spawn", json_object! { "name": "Added" });
    yard.step(1);
    yard.commands.keep_unsaved_edits(later);
    let windows = yard.folder.path().join("unsaved_window_edits");
    let mut files = fs::read_dir(&windows).unwrap();
    let file = files.next().expect("the window keeps them").unwrap().path();
    let edits = fs::read(&file).unwrap();

    let yard = yard.reopen_with(|folder, options| {
        fs::create_dir_all(&windows).unwrap();
        fs::write(&file, &edits).unwrap();
        keep_edits(folder, options);
    });
    let status = yard.editor.borrow().status().text.clone();
    assert!(status.contains(crate::yard::LAMP), "{status}");
    assert!(!yard.shows("dialog_confirm"));

    let mut yard = yard;
    yard.open(crate::yard::LAMP);
    assert!(yard.shows("dialog_confirm"));
}
