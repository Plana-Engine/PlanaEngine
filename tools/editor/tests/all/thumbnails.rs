//! What the tiles show. That another program renders the pictures is tested where that program is, in tools/cli.

use std::fs;
use std::path::Path;
use std::sync::Arc;

use plana_asset::asset_manager::AssetManager;
use plana_core::hash::hash_string64;
use plana_editor::dialogs::LoadScene;
use plana_editor::thumbnails::SeenContent;
use plana_pictures::file::save_png;
use plana_platform::file_system::{Access, FileSystem};
use plana_render::Picture;

use crate::yard::{LAMP, YARD, Yard};

const MANIFEST: &str = "game://cooked/asset_manifest.json";

fn open_folder(folder: &Path) -> Arc<FileSystem> {
    let mut files = FileSystem::default();
    files.mount_folder("game", folder, 0, Access::ReadOnly);
    Arc::new(files)
}

fn write(folder: &Path, files: &[(&str, &str)]) {
    for (path, text) in files {
        let file = folder.join(path);
        fs::create_dir_all(file.parent().unwrap()).unwrap();
        fs::write(file, text).unwrap();
    }
}

#[test]
fn a_picture_is_old_once_anything_that_the_file_names_changed() {
    let folder = tempfile::tempdir().unwrap();
    let folder = folder.path();
    let cooked = |mesh: &str| {
        format!(
            r#"{{"schema_version": 3, "models": {{}}, "assets": {{
                "game://models/oak.glb/mesh_0": "cooked/{mesh}.passet"}}}}"#
        )
    };
    write(
        folder,
        &[
            (
                "tree.prefab.json",
                r#"{"base": "game://plant.prefab.json", "leaves": ["game://leaf.material.json"]}"#,
            ),
            (
                "plant.prefab.json",
                r#"{"mesh": "game://models/oak.glb/mesh_0", "model": "game://models/oak.glb"}"#,
            ),
            // A circle of names ends.
            (
                "leaf.material.json",
                r#"{"color": 1, "of": "game://tree.prefab.json"}"#,
            ),
            ("stone.prefab.json", "{}"),
            ("broken.prefab.json", "{"),
            ("cooked/asset_manifest.json", &cooked("first")),
        ],
    );
    let files = open_folder(folder);
    let assets = AssetManager::new(files.clone());
    assets.load_manifest(MANIFEST).unwrap();
    let mut seen = SeenContent::default();
    let mut look = |path: &str| {
        seen.follow_cooked_assets(&assets);
        seen.hash(&files, path)
    };
    let tree = "game://tree.prefab.json";
    let mut last = look(tree);
    assert!(last.is_some());
    assert_eq!(look(tree), last);

    let mut has_changed = |changed: &[(&str, &str)]| {
        write(folder, changed);
        if changed[0].0.starts_with("cooked/") {
            assets.load_manifest(MANIFEST).unwrap();
        }
        let now = look(tree);
        std::mem::replace(&mut last, now) != now
    };
    assert!(!has_changed(&[(
        "stone.prefab.json",
        r#"{"name": "stone"}"#
    )]));
    assert!(has_changed(&[("leaf.material.json", r#"{"color": 1.5}"#)]));
    assert!(has_changed(&[(
        "plant.prefab.json",
        r#"{"model": "game://models/oak.glb"}"#
    )]));
    assert!(!has_changed(&[("models/oak.glb", "not cooked yet")]));
    assert!(has_changed(&[(
        "cooked/asset_manifest.json",
        &cooked("second")
    )]));

    assert!(look("game://stone.prefab.json").is_some());
    assert_eq!(look("game://broken.prefab.json"), None);
    assert_eq!(look("game://missing.prefab.json"), None);
}

/// As one that was rendered before the file changed.
fn save_old_picture(yard: &Yard, path: &str, label: &str) {
    let folder = yard.folder.path().join("capture/thumbnails");
    fs::create_dir_all(&folder).unwrap();
    let name = format!("{label}-{:016x}-{:016x}.png", hash_string64(path), 1);
    let picture = Picture {
        width: 2,
        height: 1,
        rgba8: vec![255; 8],
    };
    save_png(&folder.join(name), &picture, None).unwrap();
}

#[test]
fn a_tile_shows_the_last_picture_of_its_file() {
    let mut yard = Yard::new();
    save_old_picture(&yard, LAMP, "lamp");
    yard.open_content_browser();
    let tiles = yard.content().tiles;
    assert_eq!(tiles[0].texture, format!("thumbnail:{LAMP}"));
    assert_eq!(tiles[1].texture, "", "a scene has only its icon");
}

#[test]
fn a_scene_without_a_picture_has_a_mark_until_there_is_one() {
    let mut yard = Yard::new();
    let open = |yard: &mut Yard| {
        let mut editor = yard.editor.borrow_mut();
        editor.act(&mut yard.commands, |cx, _| cx.open_dialog(LoadScene));
        drop(editor);
        yard.step(3);
        yard.click("dialog_field");
        yard.type_text("yard");
        let tile = yard.dialog().tiles.pop().unwrap();
        assert_eq!(tile.path, YARD);
        yard.click("dialog_cancel");
        (tile.texture, tile.mark)
    };
    assert_eq!(open(&mut yard), (String::new(), "?".to_owned()));
    save_old_picture(&yard, YARD, "yard");
    let shown = (format!("thumbnail:{YARD}"), String::new());
    // It looked already, and nothing changed since.
    assert_eq!(open(&mut yard).1, "?");
    let post = yard.file("game://scenes/yard.scene/Post.entity.json");
    let mut entity = fs::read_to_string(&post).unwrap();
    entity.push('\n');
    fs::write(post, entity).unwrap();
    assert_eq!(open(&mut yard), shown);
}
