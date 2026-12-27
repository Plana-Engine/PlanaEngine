use std::fs;
use std::path::{Path, PathBuf};

use plana_core::json::Json;

/// Folders that git ignores: a person's own assets and what the cooker makes.
const IGNORED_FOLDERS: [&str; 2] = ["local", "cooked"];

pub fn root() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../..")
}

pub fn read(path: &str) -> String {
    fs::read_to_string(root().join(path)).unwrap_or_else(|problem| panic!("{path}: {problem}"))
}

pub fn read_json(path: &str) -> Json {
    Json::parse(read(path).as_bytes()).unwrap_or_else(|problem| panic!("{path}: {problem}"))
}

/// The folders directly inside `folder`, by name.
pub fn folders_in(folder: &str) -> Vec<String> {
    names_in(folder, true)
}

pub fn exists(path: &str) -> bool {
    root().join(path).exists()
}

/// Every file below `folder` whose name ends with one of `endings`, as a path from the repository's root.
pub fn list(folder: &str, endings: &[&str]) -> Vec<String> {
    let mut found: Vec<String> = names_in(folder, false)
        .into_iter()
        .filter(|name| endings.iter().any(|ending| name.ends_with(ending)))
        .map(|name| join(folder, &name))
        .collect();
    for name in folders_in(folder) {
        if !IGNORED_FOLDERS.contains(&name.as_str()) {
            found.extend(list(&join(folder, &name), endings));
        }
    }
    found
}

fn join(folder: &str, name: &str) -> String {
    format!("{folder}/{name}")
}

fn names_in(folder: &str, folders: bool) -> Vec<String> {
    let Ok(entries) = fs::read_dir(root().join(folder)) else {
        return Vec::new();
    };
    let mut names: Vec<String> = entries
        .map(|entry| entry.unwrap())
        .filter(|entry| entry.path().is_dir() == folders)
        .map(|entry| entry.file_name().into_string().unwrap())
        .collect();
    names.sort();
    names
}

#[track_caller]
pub fn assert_no_problems(rule: &str, problems: &[String]) {
    assert!(problems.is_empty(), "{rule}\n{}", problems.join("\n"));
}
