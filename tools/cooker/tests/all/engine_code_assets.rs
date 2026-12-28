use std::path::{Path, PathBuf};

use plana_asset::source_files::{MODEL_EXTENSIONS, lower_extension};
use plana_cooker::asset_follower::find_asset_names;
use plana_cooker::files::files_under;
use plana_cooker::material::is_material_file_name;
use plana_cooker::texture::is_image_extension;
use plana_cooker::used_assets::EDITOR_CONTENT_PREFIX;

use crate::content;

/// Folders whose files the Editor lists; no asset is loaded by these names.
const LISTED_FOLDERS: [&str; 1] = ["engine://particles"];

fn engine_code() -> Vec<(String, PathBuf)> {
    let engine = content().join("..");
    let mut code = Vec::new();
    for part in std::fs::read_dir(engine).unwrap() {
        let source = part.unwrap().path().join("src");
        if source.is_dir() {
            let files = files_under("engine", &source, &[]).list_files().unwrap();
            code.extend(files);
        }
    }
    code.retain(|(path, _)| path.ends_with(".rs"));
    assert!(code.len() > 100);
    code
}

/// The files of engine:// that games load only as cooked assets.
fn cooked_sources() -> Vec<String> {
    let skipped = ["local", "cooked", "editor"];
    let files = files_under("engine", &content(), &skipped).list_files();
    let is_cooked = |path: &String| {
        let extension = lower_extension(Path::new(path));
        is_image_extension(&extension)
            || MODEL_EXTENSIONS.contains(&extension.as_str())
            || is_material_file_name(path)
    };
    files.unwrap().into_keys().filter(is_cooked).collect()
}

/// The names in quotes that begin the name of a cooked asset, also those that code puts more text behind.
fn cooked_asset_names(code: &str, sources: &[String]) -> Vec<String> {
    let mut names = find_asset_names(code.as_bytes(), "engine://");
    names.retain(|found| found.before.ends_with(b"\""));
    let names = names.into_iter().map(|found| found.name);
    names
        .filter(|name| name != "engine://" && !name.starts_with(EDITOR_CONTENT_PREFIX))
        .filter(|name| !LISTED_FOLDERS.contains(&name.as_str()))
        .filter(|name| sources.iter().any(|source| source.starts_with(name)))
        .collect()
}

#[test]
fn engine_code_names_cooked_assets_only_in_the_list_that_packages_take() {
    let sources = cooked_sources();
    let find = |code: &str| cooked_asset_names(code, &sources);
    let whole = r#"load("engine://particles/textures/soft_circle.png")"#;
    assert_eq!(find(whole).len(), 1);
    let start = r#"format!("engine://particles/textures/{name}.png")"#;
    assert_eq!(find(start).len(), 1);
    let others = r#""engine://", "engine://ui/default_styles.json", "engine://editor/icons/", "engine://particles", // engine://particles/"#;
    assert_eq!(find(others).len(), 0);

    let mut wrong = Vec::new();
    for (path, file) in engine_code() {
        if !path.ends_with("/engine_assets.rs") {
            let names = find(&std::fs::read_to_string(&file).unwrap());
            wrong.extend(names.into_iter().map(|name| (file.clone(), name)));
        }
    }
    assert!(
        wrong.is_empty(),
        "name them in engine/core/src/engine_assets.rs, or packages miss them: {wrong:?}"
    );
}
