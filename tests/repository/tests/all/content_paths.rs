//! AGENTS.md rules `game-projects` and `local-only-content` for the data files in git.

use std::collections::BTreeSet;

use plana_core::json::Json;

use crate::files;

const DATA_ENDINGS: [&str; 2] = [".json", ".gltf"];

fn game_contents() -> Vec<String> {
    let games = files::folders_in("samples");
    let contents = games.iter().map(|game| format!("samples/{game}/content"));
    contents
        .filter(|content| files::exists(content))
        .chain(["tools/playtest/content".to_owned()])
        .collect()
}

/// The names of the folders that content files lie in.
fn content_folders() -> BTreeSet<String> {
    let contents = game_contents();
    let contents = contents
        .iter()
        .map(String::as_str)
        .chain(["engine/content"]);
    let mut folders: BTreeSet<String> = contents.flat_map(files::folders_in).collect();
    folders.insert("local".to_owned());
    folders
}

fn visit_texts(value: &Json, visit: &mut impl FnMut(&str)) {
    if let Some(text) = value.as_str() {
        visit(text);
    }
    let inside = value.elements().iter().chain(value.members().values());
    inside.for_each(|value| visit_texts(value, visit));
}

/// "scenes/x.scene.json" where "engine://scenes/x.scene.json" is meant.
fn lacks_its_root(text: &str, folders: &BTreeSet<String>) -> bool {
    let Some((folder, rest)) = text.split_once('/') else {
        return false;
    };
    let ending = rest.rsplit_once('.').map_or("", |(_, ending)| ending);
    folders.contains(folder)
        && !ending.is_empty()
        && ending.chars().all(|letter| letter.is_ascii_alphanumeric())
}

fn is_local_only(text: &str) -> bool {
    text.replace('\\', "/")
        .split('/')
        .rev()
        .skip(1)
        .any(|folder| folder == "local")
}

fn problems_of_file(path: &str, folders: &BTreeSet<String>) -> Vec<String> {
    let is_engine_content = path.starts_with("engine/content/");
    let needs_no_game = is_engine_content || path.starts_with("tools/playtest/content/");
    let file = files::read_json(path);
    let mut problems = Vec::new();
    if needs_no_game && !file["required_game_module"].is_null() {
        problems.push(format!(
            "{path}: a scene that needs a game belongs in samples/<name>/content/scenes"
        ));
    }
    visit_texts(&file, &mut |text| {
        if is_engine_content && text.starts_with("game://") {
            problems.push(format!("{path}: engine content uses {text}"));
        }
        if lacks_its_root(text, folders) {
            problems.push(format!("{path}: {text} lacks engine:// or game://"));
        }
        if is_local_only(text) {
            problems.push(format!(
                "{path}: {text} is on one computer only (AGENTS.md rule `local-only-content`)"
            ));
        }
    });
    problems
}

#[test]
fn paths_without_a_root_and_local_paths_are_found() {
    let folders = BTreeSet::from(["scenes".to_owned()]);
    assert!(lacks_its_root("scenes/a.scene.json", &folders));
    assert!(!lacks_its_root("engine://scenes/a.scene.json", &folders));
    assert!(!lacks_its_root("scenes/a and b", &folders));
    assert!(is_local_only("game://local/models/a.glb"));
    assert!(is_local_only(r"local\a.glb"));
    assert!(!is_local_only("game://models/local"));
}

#[test]
fn data_files_name_content_by_its_root() {
    let folders = content_folders();
    let problems: Vec<String> = files::list("engine/content", &DATA_ENDINGS)
        .into_iter()
        .chain(files::list("samples", &DATA_ENDINGS))
        .chain(files::list("tests", &DATA_ENDINGS))
        .flat_map(|path| problems_of_file(&path, &folders))
        .collect();
    files::assert_no_problems("AGENTS.md rule `game-projects`:", &problems);
}

#[test]
fn no_game_file_hides_an_engine_file() {
    let engine_files: BTreeSet<String> = files::list("engine/content", &[""]).into_iter().collect();
    let mut problems = Vec::new();
    for content in game_contents() {
        for path in files::list(&content, &[""]) {
            let same = format!("engine/content{}", &path[content.len()..]);
            if engine_files.contains(&same) {
                problems.push(format!("{path}: rename it or {same}"));
            }
        }
    }
    files::assert_no_problems("AGENTS.md rule `game-projects`:", &problems);
}
