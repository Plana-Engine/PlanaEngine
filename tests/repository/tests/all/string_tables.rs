//! The strings of the engine's content, of the Editor and of each game, one table for each language.

use std::collections::{BTreeMap, BTreeSet};

use plana_core::json::Json;
use plana_ui::ENGINE_CONTENT_LANGUAGE;

use crate::files;

type Keys = BTreeSet<String>;

/// The keys of `<content>/localization/<prefix><language>.json` for each language.
fn read_tables(content: &str, prefix: &str) -> BTreeMap<String, Keys> {
    let folder = format!("{content}/localization");
    let mut tables = BTreeMap::new();
    for path in files::list(&folder, &[".json"]) {
        let name = &path[folder.len() + 1..path.len() - ".json".len()];
        if let Some(language) = name.strip_prefix(prefix) {
            let table = files::read_json(&path);
            let is_table = table.members().values().all(|text| text.as_str().is_some());
            assert!(is_table, "{path}: a string table holds keys and strings");
            tables.insert(
                language.to_owned(),
                table.members().keys().cloned().collect(),
            );
        }
    }
    tables
}

/// The keys that the texts of a screen show.
fn shown_keys(screen: &Json) -> Vec<&str> {
    let entities = screen["entities"].elements().iter();
    let keys = entities.map(|entity| &entity["components"]["Text"]["key"]);
    keys.filter_map(Json::as_str).collect()
}

/// `default_keys` are the strings of the default language, with those of the engine for a game.
fn check_strings(
    content: &str,
    tables: &BTreeMap<String, Keys>,
    default_language: &str,
    default_keys: &Keys,
) -> Vec<String> {
    let mut problems = Vec::new();
    if !tables.is_empty() && !tables.contains_key(default_language) {
        problems.push(format!(
            "{content}: no table for {default_language}, its default language"
        ));
    }
    for (language, keys) in tables {
        let unknown = keys.difference(default_keys);
        problems.extend(unknown.map(|key| {
            format!("{content}: '{key}' has a string in {language}, but none in {default_language}")
        }));
    }
    for path in files::list(content, &[".ui.json"]) {
        if content == "engine/content" && path.starts_with("engine/content/editor/") {
            continue;
        }
        let screen = files::read_json(&path);
        let missing = shown_keys(&screen)
            .into_iter()
            .filter(|key| !default_keys.contains(*key));
        problems.extend(missing.map(|key| format!("{path}: '{key}' has no string")));
    }
    problems
}

/// "editor.<group>.<name>" in quotes; "editor.save" names an action.
fn editor_keys(source: &str) -> impl Iterator<Item = &str> {
    source.split('"').filter(|text| {
        let mut parts = text.split('.');
        let is_word = |part: &str| {
            !part.is_empty()
                && part
                    .chars()
                    .all(|letter| letter.is_alphanumeric() || letter == '_')
        };
        parts.next() == Some("editor") && parts.clone().count() == 2 && parts.all(is_word)
    })
}

#[test]
fn an_editor_key_has_three_parts() {
    let source = r#"text("editor.menu.save"); run("editor.save"); path("editor.a.b.c")"#;
    assert_eq!(
        editor_keys(source).collect::<Vec<_>>(),
        ["editor.menu.save"]
    );
}

#[test]
fn every_shown_key_has_a_string_in_the_default_language() {
    let engine_tables = read_tables("engine/content", "engine_");
    let engine_keys = &engine_tables[ENGINE_CONTENT_LANGUAGE];
    let mut problems = check_strings(
        "engine/content",
        &engine_tables,
        ENGINE_CONTENT_LANGUAGE,
        engine_keys,
    );
    for project in files::list("samples", &["plana_project.json"]) {
        let game = project.trim_end_matches("/plana_project.json");
        let content = format!("{game}/content");
        let project = files::read_json(&project);
        let language = project.str_or("default_language", ENGINE_CONTENT_LANGUAGE);
        let tables = read_tables(&content, "");
        let mut keys = tables.get(language).cloned().unwrap_or_default();
        keys.extend(engine_tables.get(language).into_iter().flatten().cloned());
        problems.extend(check_strings(&content, &tables, language, &keys));
    }
    files::assert_no_problems("String tables:", &problems);
}

#[test]
fn the_editor_has_every_string_in_every_language() {
    let tables = read_tables("engine/content/editor", "");
    let all: Keys = tables.values().flatten().cloned().collect();
    let mut problems = check_strings(
        "engine/content/editor",
        &tables,
        ENGINE_CONTENT_LANGUAGE,
        &all,
    );
    for (language, keys) in &tables {
        let missing = all.difference(keys);
        problems.extend(missing.map(|key| format!("editor: '{key}' has no string in {language}")));
    }
    for path in files::list("tools/editor", &[".rs"]) {
        let source = files::read(&path);
        let missing = editor_keys(&source).filter(|key| !all.contains(*key));
        problems.extend(missing.map(|key| format!("{path}: '{key}' has no string")));
    }
    files::assert_no_problems("String tables:", &problems);
}
