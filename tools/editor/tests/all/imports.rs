use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;

use plana_editor::dialogs::EditorDialog;

use crate::yard::{LAMP, YARD, Yard, yard};

/// The cooker of this build, which only a test of the whole workspace has made already.
fn find_cooker() -> PathBuf {
    let tests = std::env::current_exe().unwrap();
    let mut folders = tests.ancestors();
    let programs = folders.find(|folder| folder.join(".cargo-lock").is_file());
    let programs = programs.expect("cargo made this test");
    let cooker = programs.join(format!("plana_cooker{}", std::env::consts::EXE_SUFFIX));
    if !cooker.is_file() {
        let mut build = Command::new(env!("CARGO"));
        build.args(["build", "--locked", "-p", "plana_cooker"]);
        assert!(build.status().unwrap().success());
    }
    cooker
}

pub fn yard_with_cooker() -> Yard {
    Yard::with_files(&[(YARD, &yard())], |config| {
        config.asset_cooker = Some(find_cooker());
    })
}

impl Yard {
    fn drop_file(&mut self, file: &Path) {
        let platform = self.commands.runtime_mut().platform();
        platform.inject_opened_file(file.to_str().unwrap());
    }
    fn dialog(&self) -> EditorDialog {
        let editor = self.editor.borrow();
        let view = editor.shell().views().resource::<EditorDialog>();
        view.unwrap().clone()
    }
}

#[test]
fn dropped_files_are_imported_one_at_a_time() {
    let mut yard = yard_with_cooker();
    let sources = yard.folder.path().join("sources");
    fs::create_dir_all(&sources).unwrap();
    let content = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../content");
    fs::copy(
        content.join("audio/blip.wav"),
        sources.join("Door Creak.wav"),
    )
    .unwrap();
    fs::write(sources.join("tree.blend"), "a file that nobody imports").unwrap();
    fs::write(sources.join("door.bin"), "with the .gltf").unwrap();
    let gltf = r#"{"asset":{"version":"2.0"},"buffers":[{"uri":"door.bin","byteLength":4}]}"#;
    fs::write(sources.join("door.gltf"), gltf).unwrap();
    for name in ["Door Creak.wav", "door.bin", "tree.blend", "door.gltf"] {
        yard.drop_file(&sources.join(name));
    }
    yard.step(4);
    assert_eq!(yard.dialog().lines[0].label, "Door Creak.wav");
    assert!(yard.shows("dialog_field"));

    // The sound goes where the dialog proposed, while the Editor runs on.
    yard.click("dialog_confirm");
    assert!(
        yard.file("game://audio/door_creak.wav").is_file(),
        "{:?}",
        yard.dialog()
    );
    yard.wait_until(|yard| !yard.shows("dialog_field"));
    assert!(
        yard.status().contains("door_creak.wav"),
        "{}",
        yard.status()
    );

    // Import does not take the next file, and says why.
    yard.wait_until(|yard| yard.dialog().lines.len() > 1);
    let refusal = &yard.dialog().lines[1].label;
    assert!(refusal.contains("Blender"), "{refusal}");
    yard.click("dialog_discard");
    // The .gltf goes by itself after "Import All", and the .bin came with it.
    yard.wait_until(|yard| !yard.shows("dialog_box"));
    assert!(yard.file("game://models/door/door.gltf").is_file());
    assert!(yard.file("game://models/door/door.bin").is_file());
}

#[test]
fn a_file_of_a_taken_name_replaces_it_only_when_the_dialog_said_so() {
    let mut yard = yard_with_cooker();
    let there = yard.file("game://audio/blip.wav");
    fs::create_dir_all(there.parent().unwrap()).unwrap();
    fs::write(&there, "the old one").unwrap();
    let source = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../content/audio/blip.wav");
    yard.drop_file(&source);
    yard.step(2);
    assert_eq!(yard.dialog().confirm, "Replace");
    yard.click("dialog_field");
    yard.type_text("2");
    assert_eq!(yard.dialog().confirm, "Import");

    yard.click("dialog_cancel");
    assert!(!yard.shows("dialog_box"));
    assert_eq!(fs::read_to_string(&there).unwrap(), "the old one");
}

#[test]
fn a_dropped_file_of_the_open_content_opens() {
    let mut yard = Yard::new();
    let scene = yard.file("game://scenes/other.scene.json");
    fs::copy(yard.file(YARD), &scene).unwrap();
    yard.drop_file(&scene);
    yard.step(2);
    assert_eq!(
        yard.commands.runtime().scene_path(),
        Some("game://scenes/other.scene.json")
    );

    let empty = yard.folder.path().join("empty");
    fs::create_dir_all(&empty).unwrap();
    yard.drop_file(&empty);
    yard.step(2);
    assert!(
        yard.status().contains("no files to import"),
        "{}",
        yard.status()
    );
    assert!(!yard.shows("dialog_box"));
    assert!(yard.file(LAMP).is_file());
}
