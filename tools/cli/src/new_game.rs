//! Makes the folder of a new game from the engine's template, and later gives it code of its own.
//!
//! Beside the template in the engine's sources a game is a crate of their workspace: it has code and tests from the
//! start, and `cargo build` builds it.

use std::path::Path;

use plana_core::error::{Error, ErrorCode, Result, ResultContext as _};
use plana_core::json::Json;
use plana_launch::project::PROJECT_FILE;
use plana_platform::disk::{path_text, read_file, real_path, write_file_atomic};
use plana_runtime::game_build::has_own_code;

use crate::game::{GameFolder, TEMPLATE};

const TEMPLATE_STRUCT: &str = "Template3d";
const TEMPLATE_DISPLAY_NAME: &str = "빈 게임";
const SYSTEM_ORDER: &str = "system_order.txt";
const TEMPLATE_CODE: &str = include_str!("../../../games/template_3d/src/lib.rs");
const MANIFEST: &str = include_str!("new_game/Cargo.toml.template");
const AGENTS: &str = include_str!("new_game/AGENTS.md");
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

/// Why no crate of this workspace can have the name.
fn explain_taken_name(workspace: &Path, name: &str) -> Result<Option<&'static str>> {
    let locked = read_file(&workspace.join("Cargo.lock"))?;
    let line = format!("name = \"{name}\"");
    let is_library = String::from_utf8_lossy(&locked)
        .lines()
        .any(|locked| locked == line);
    let is_part = ["engine", "tools"]
        .iter()
        .any(|folder| workspace.join(folder).join(name).is_dir());
    Ok(if is_library {
        Some("is taken: the engine uses a library of that name")
    } else if is_part {
        Some("is taken: a part of the engine has that name")
    } else {
        None
    })
}

/// The reviewed order of the systems as its test writes it, by name within each stage, which another name of the game
/// changes.
fn sort_systems(text: &str) -> String {
    let mut stages = Vec::new();
    let mut systems: Vec<(usize, String)> = Vec::new();
    for line in text.split_inclusive('\n') {
        if line.starts_with(' ')
            && let Some((_, system)) = systems.last_mut()
        {
            system.push_str(line);
            continue;
        }
        let stage = line.split(' ').next().unwrap_or_default();
        let known = stages.iter().position(|known| *known == stage);
        let place = known.unwrap_or_else(|| {
            stages.push(stage);
            stages.len() - 1
        });
        systems.push((place, line.to_owned()));
    }
    systems.sort();
    systems.into_iter().map(|(_, system)| system).collect()
}

fn is_free(folder: &Path) -> bool {
    match std::fs::read_dir(folder) {
        Ok(mut files) => files.next().is_none(),
        Err(_) => !folder.exists(),
    }
}

/// The folder's name is the game's. `template` is the folder of the game that it starts from.
pub fn make_game(template: &Path, folder: &Path, display_name: Option<&str>) -> Result<()> {
    let folder = std::path::absolute(folder)
        .map_err(|error| Error::new(ErrorCode::IoFailed, error.to_string()))?;
    let name = folder.file_name().unwrap_or_default().to_string_lossy();
    if let Some(problem) = explain_bad_name(&name) {
        return Err(Error::invalid(format!("'{name}' {problem}")));
    }
    if !is_free(&folder) {
        let message = format!("{} already holds files", path_text(&folder));
        return Err(Error::new(ErrorCode::Refused, message));
    }
    let display_name = display_name.unwrap_or(&name);
    let games = template.parent().map(real_path);
    let is_in_workspace = has_own_code(template) && folder.parent().map(real_path) == games;
    let workspace = games.as_deref().and_then(Path::parent);
    let workspace = workspace.filter(|_| is_in_workspace);
    if let Some(workspace) = workspace {
        if let Some(problem) = explain_taken_name(workspace, &name)? {
            return Err(Error::invalid(format!("'{name}' {problem}")));
        }
        copy_template(template, &folder, &name, display_name)
    } else {
        copy_template(
            &template.join("content"),
            &folder.join("content"),
            &name,
            display_name,
        )
    }
    .context("the template was not copied")?;
    if let Some(workspace) = workspace {
        add_to_workspace(workspace, &name)?;
    }

    let mut project = read_project(template)?;
    project.set("Name", &*name);
    project.set("DisplayName", display_name);
    project.set("Description", "");
    if !is_in_workspace {
        let agents = AGENTS.replace("{display_name}", display_name);
        write(&folder.join("AGENTS.md"), &agents)?;
        write(&folder.join(".gitignore"), IGNORED_BY_GIT)?;
    }
    // Last: with it the folder is a game.
    write(&folder.join(PROJECT_FILE), &project.to_canonical_text())?;
    log::info!("Made the game '{name}' in {}", path_text(&folder));
    Ok(())
}

fn read_project(game: &Path) -> Result<Json> {
    let file = game.join(PROJECT_FILE);
    Json::parse(&read_file(&file)?).context(path_text(&file))
}

fn write(file: &Path, text: &str) -> Result<()> {
    write_file_atomic(file, text.as_bytes())
}

/// Names the game wherever the workspace names the template.
fn add_to_workspace(workspace: &Path, name: &str) -> Result<()> {
    let file = workspace.join("Cargo.toml");
    let manifest = read_file(&file)?;
    let template = format!("\"games/{TEMPLATE}\",");
    let mut text = String::new();
    for line in String::from_utf8_lossy(&manifest).split_inclusive('\n') {
        text += line;
        if line.trim() == template {
            text += &line.replace(TEMPLATE, name);
        }
    }
    write(&file, &text)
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
        if source.ends_with(PROJECT_FILE) {
            continue; // make_game writes it.
        }
        let bytes = read_file(&source)?;
        match std::str::from_utf8(&bytes) {
            Ok(text) => {
                let mut text = renamed(text, name).replace(TEMPLATE_DISPLAY_NAME, display_name);
                if source.ends_with(SYSTEM_ORDER) {
                    text = sort_systems(&text);
                }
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
        return Err(Error::new(ErrorCode::Refused, message));
    }
    let name = &game.project.name;
    if let Some(problem) = explain_bad_name(name) {
        return Err(Error::invalid(format!(
            "'{name}' in {PROJECT_FILE} {problem}"
        )));
    }
    let code = folder.join("src/lib.rs");
    if code.exists() {
        let message = format!("{} is there without a Cargo.toml", path_text(&code));
        return Err(Error::new(ErrorCode::Refused, message));
    }
    write(&code, &renamed(TEMPLATE_CODE, name))?;
    write(
        &folder.join("Cargo.toml"),
        &MANIFEST.replace("{name}", name),
    )?;
    log::info!("The game's code is in {}", path_text(&code));
    Ok(())
}
