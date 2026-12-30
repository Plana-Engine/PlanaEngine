//! Makes the folder of a new game from the engine's template, and later gives it code of its own.
//!
//! It lies outside the engine's folder, whose `samples/` holds only the engine's samples.

use std::path::{Path, PathBuf};

use plana_core::error::{Error, ErrorCode, Result, ResultContext as _};
use plana_core::json::Json;
use plana_platform::disk::{path_text, read_file, real_path, write_file_atomic};
use plana_platform::known_games::{find_project_file, project_file_name};
use plana_runtime::game_build::has_own_code;

use crate::game::{GameFolder, TEMPLATE};
use crate::old_content::{VERSION_KEY, current_content_version};

const TEMPLATE_STRUCT: &str = "Template3d";
const TEMPLATE_DISPLAY_NAME: &str = "빈 게임";
const TEMPLATE_CODE: [(&str, &str); 3] = [
    (
        "src/lib.rs",
        include_str!("../../../samples/template_3d/src/lib.rs"),
    ),
    (
        "src/pause.rs",
        include_str!("../../../samples/template_3d/src/pause.rs"),
    ),
    (
        "src/pause_view_model.rs",
        include_str!("../../../samples/template_3d/src/pause_view_model.rs"),
    ),
];
const MANIFEST: &str = include_str!("new_game/Cargo.toml.template");
const AGENTS: &str = include_str!("new_game/AGENTS.md");
const QUALITY: &str = include_str!("new_game/QUALITY.md");
const IGNORED_BY_GIT: &str = "/target/\n/content/cooked/\n/content/local\n";

const RUST_KEYWORDS: &str = "abstract as async await become box break const continue crate do dyn else enum extern \
    false final fn for gen if impl in let loop macro match mod move mut override priv pub ref return self static \
    struct super trait true try type typeof unsafe unsized use virtual where while yield";
const RUST_LIBRARIES: &str = "alloc core proc_macro std test";
const WINDOWS_DEVICES: &str = "con prn aux nul com1 com2 com3 com4 com5 com6 com7 com8 com9 lpt1 lpt2 lpt3 lpt4 lpt5 \
    lpt6 lpt7 lpt8 lpt9";

/// Why no game can have this name: it becomes a folder, a crate and a program.
pub fn explain_bad_name(name: &str) -> Option<&'static str> {
    let is_one_of = |names: &str| names.split_whitespace().any(|taken| taken == name);
    let is_snake_case = name.starts_with(|first: char| first.is_ascii_lowercase())
        && name
            .bytes()
            .all(|byte| byte.is_ascii_lowercase() || byte.is_ascii_digit() || byte == b'_');
    if !is_snake_case {
        Some("is not snake_case: lower-case letters, digits and _, with a letter first")
    } else if is_one_of(RUST_KEYWORDS) {
        Some("is a Rust keyword, and the name becomes a crate")
    } else if is_one_of(RUST_LIBRARIES) {
        Some("is a crate of Rust itself")
    } else if is_one_of(WINDOWS_DEVICES) {
        Some("is the name of a Windows device, so Windows makes no folder of that name")
    } else if name == "plana" || name.starts_with("plana_") || name == TEMPLATE {
        Some("is a name of the engine")
    } else {
        None
    }
}

/// `my_game` -> `MyGame`, as the struct of a game is named.
fn struct_name(name: &str) -> String {
    let mut text = String::new();
    for part in name.split('_') {
        let (first, rest) = part.split_at(part.len().min(1));
        text += &first.to_ascii_uppercase();
        text += rest;
    }
    text
}

fn renamed(text: &str, name: &str) -> String {
    text.replace(TEMPLATE, name)
        .replace(TEMPLATE_STRUCT, &struct_name(name))
}

fn is_free(folder: &Path) -> bool {
    match std::fs::read_dir(folder) {
        Ok(mut files) => files.next().is_none(),
        Err(_) => !folder.exists(),
    }
}

/// The folder's name is the game's. `template` is the folder of the game that it starts from. Returns the whole path.
pub fn make_game(template: &Path, folder: &Path, display_name: Option<&str>) -> Result<PathBuf> {
    let folder = std::path::absolute(folder)
        .map_err(|error| Error::new(ErrorCode::IoFailed, error.to_string()))?;
    let name = folder.file_name().unwrap_or_default().to_string_lossy();
    if let Some(problem) = explain_bad_name(&name) {
        return Err(Error::invalid(format!("'{name}' {problem}")));
    }
    // `template` is in the `samples/` of the engine's folder.
    let engine = template.ancestors().nth(2).map(real_path);
    if engine.is_some_and(|engine| real_path(&folder).starts_with(engine)) {
        let message = format!(
            "{} is in the engine's folder; a game lies outside it",
            path_text(&folder)
        );
        return Err(Error::refused(message));
    }
    if !is_free(&folder) {
        let message = format!("{} already holds files", path_text(&folder));
        return Err(Error::refused(message));
    }
    // Before anything is written: a folder with files in it could not be tried again.
    let mut project = read_project(template)?;
    let display_name = display_name.unwrap_or(&name);
    copy_template(
        &template.join("content"),
        &folder.join("content"),
        &name,
        display_name,
    )
    .context("the template was not copied")?;

    project.set("name", &*name);
    project.set("display_name", display_name);
    project.set("description", "");
    project.set(VERSION_KEY, current_content_version());
    let agents = AGENTS.replace("{display_name}", display_name);
    let agents = agents.replace("{name}", &name);
    write(&folder.join("AGENTS.md"), &agents)?;
    write(&folder.join("QUALITY.md"), QUALITY)?;
    write(&folder.join(".gitignore"), IGNORED_BY_GIT)?;
    // Last: with it the folder is a game.
    let project_file = folder.join(project_file_name(&name));
    write(&project_file, &project.to_canonical_text())?;
    log::info!("Made the game '{name}' in {}", path_text(&folder));
    Ok(folder)
}

fn read_project(game: &Path) -> Result<Json> {
    let file = find_project_file(game)?;
    Json::parse(&read_file(&file)?).context(path_text(&file))
}

fn write(file: &Path, text: &str) -> Result<()> {
    write_file_atomic(file, text.as_bytes())
}

/// Without what the cooker makes and what may not be handed on.
fn copy_template(from: &Path, to: &Path, name: &str, display_name: &str) -> Result<()> {
    let is_left_out = |folder: &Path| folder.ends_with("cooked") || folder.ends_with("local");
    let entries = std::fs::read_dir(from).map_err(|error| {
        Error::new(ErrorCode::IoFailed, format!("{}: {error}", path_text(from)))
    })?;
    for entry in entries.flatten() {
        let (source, target) = (entry.path(), to.join(entry.file_name()));
        if source.is_dir() {
            if !is_left_out(&source) {
                copy_template(&source, &target, name, display_name)?;
            }
            continue;
        }
        let bytes = read_file(&source)?;
        match std::str::from_utf8(&bytes) {
            Ok(text) => {
                let text = renamed(text, name).replace(TEMPLATE_DISPLAY_NAME, display_name);
                write(&target, &text)?;
            }
            Err(_) => write_file_atomic(&target, &bytes)?,
        }
    }
    Ok(())
}

/// The code does what the template did for the game until now.
pub fn add_code(game: &GameFolder) -> Result<()> {
    let folder = &game.path;
    if !game.is_outside || has_own_code(folder) {
        let message = format!("the game '{}' has code already", game.project.name);
        return Err(Error::refused(message));
    }
    let name = &game.project.name;
    if let Some(problem) = explain_bad_name(name) {
        return Err(Error::invalid(format!(
            "'{name}' in the .plana file {problem}"
        )));
    }
    let code = folder.join("src/lib.rs");
    if code.exists() {
        let message = format!("{} is there without a Cargo.toml", path_text(&code));
        return Err(Error::refused(message));
    }
    for (file, text) in TEMPLATE_CODE {
        write(&folder.join(file), &renamed(text, name))?;
    }
    write(
        &folder.join("Cargo.toml"),
        &MANIFEST.replace("{name}", name),
    )?;
    log::info!("The game's code is in {}", path_text(&code));
    Ok(())
}
