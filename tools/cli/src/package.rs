//! Makes the package of a game from an installed engine: the player program, the libraries and one file of content.

use std::env::consts::EXE_SUFFIX;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::AtomicBool;

use plana_core::error::{Error, ErrorCode, Result, ResultContext as _};
use plana_launch::project::PROJECT_FILE;
use plana_platform::disk::path_text;
use plana_platform::file_system::{FileSystem, FileSystemConfig};
use plana_platform::pak::PACKAGE_DATA_FOLDER_NAME;
use plana_platform::process::{executable_folder, run};
use plana_runtime::asset_cooking::find_cooker;
use plana_runtime::game_build::{OutsideProfile, outside_library};
use plana_runtime::game_library::library_file_name;
use plana_runtime::shader_cooking::cook_shaders;

use crate::game::{GameFolder, build_outside_game, find_games_folder};

const PLAYER: &str = "plana_player";

/// `output` must be new or empty. What is made on the way stays in the game's `target/package`, so that the next
/// package takes less time.
pub fn package_game(game: &GameFolder, output: &Path) -> Result<()> {
    let output = std::path::absolute(output)
        .map_err(|error| Error::new(ErrorCode::IoFailed, error.to_string()))?;
    if output.starts_with(&game.path) {
        let message = "a package lies outside the folder of its game";
        return Err(Error::new(ErrorCode::Refused, message));
    }
    if std::fs::read_dir(&output).is_ok_and(|mut files| files.next().is_some()) {
        let message = format!("{} already holds files", path_text(&output));
        return Err(Error::new(ErrorCode::Refused, message));
    }
    let engine = executable_folder();
    let cooker = find_cooker().ok_or_else(|| missing("plana_cooker"))?;
    let games = find_games_folder().ok_or_else(|| missing("games/"))?;
    let engine_content = games.with_file_name("content");
    let name = &game.project.name;
    let library = if game.has_outside_code() {
        build_outside_game(&game.path, OutsideProfile::Shipping)?;
        outside_library(&game.path, name, OutsideProfile::Shipping)
    } else {
        game.library_of_engine()
    };

    let build = game.path.join("target/package");
    let program = format!("plana_{name}{EXE_SUFFIX}");
    // Neither a shader that no longer exists nor the program of another engine may stay.
    let made_anew = ["shaders", "licenses"].map(|folder| build.join(folder));
    for folder in made_anew.iter().filter(|folder| folder.exists()) {
        std::fs::remove_dir_all(folder).map_err(|error| io_error(folder, &error))?;
    }
    copy(
        &engine.join(format!("{PLAYER}{EXE_SUFFIX}")),
        &build.join(&program),
    )?;
    copy_folder(&engine.join("licenses"), &build.join("licenses"), |_| true)?;
    copy_folder(&engine.join("shaders"), &build.join("shaders"), |file| {
        file.ends_with("LICENSE.txt") || file.extension().is_some_and(|kind| kind == "dds")
    })?;

    log::info!("Compressing the textures of '{name}'");
    let game_content = game.path.join("content");
    let built_game = Path::new("games").join(name).join("content");
    for (content, built) in [
        (&engine_content, Path::new("content")),
        (&game_content, &built_game),
    ] {
        let mut cook = Command::new(&cooker);
        cook.arg("--content").arg(content);
        cook.arg("--output").arg(build.join(built).join("cooked"));
        cook.arg("--compress-textures");
        run_step(cook).context(path_text(content))?;
    }
    log::info!("Compiling the shaders");
    let files = FileSystem::open(&FileSystemConfig {
        content_root: Some(engine_content.clone()),
        game_content_root: Some(game_content),
        ..FileSystemConfig::default()
    });
    cook_shaders(&files, &build.join("shaders/cooked"))?;

    let mut pack = Command::new(&cooker);
    pack.arg("--package").arg(&game.path);
    pack.arg("--engine-content").arg(&engine_content);
    pack.arg("--input").arg(&build).arg("--output").arg(&output);
    run_step(pack)?;
    let data = output.join(PACKAGE_DATA_FOLDER_NAME);
    copy(&game.path.join(PROJECT_FILE), &data.join(PROJECT_FILE))?;
    copy(&library, &output.join(library_file_name(name)))?;
    copy_folder(&engine, &output, is_library_of_every_game)?;

    // Everything that the content names is there, and the program starts.
    let mut check = Command::new(output.join(&program));
    check.arg("--content-check").current_dir(&output);
    run_step(check).context("the package does not run")?;
    log::info!("The package of '{name}' is in {}", path_text(&output));
    Ok(())
}

/// The engine, Rust's `std` and, on Windows, Microsoft's C++ runtime.
fn is_library_of_every_game(file: &Path) -> bool {
    let name = file.file_name().unwrap_or_default().to_string_lossy();
    let is_library = name.ends_with(std::env::consts::DLL_SUFFIX);
    let starts = ["std-", "libstd-", "vcruntime", "msvcp", "concrt"];
    *name == library_file_name("plana_dylib")
        || (is_library && starts.iter().any(|start| name.starts_with(start)))
}

fn missing(part: &str) -> Error {
    let message = format!("{part} is missing beside the engine; repair it in the launcher");
    Error::new(ErrorCode::NotFound, message)
}

fn io_error(path: &Path, error: &std::io::Error) -> Error {
    Error::new(ErrorCode::IoFailed, format!("{}: {error}", path_text(path)))
}

fn copy(from: &Path, to: &Path) -> Result<()> {
    if !from.is_file() {
        return Err(missing(&path_text(from)));
    }
    let folder = to.parent().unwrap_or(Path::new(""));
    std::fs::create_dir_all(folder)
        .and_then(|()| std::fs::copy(from, to))
        .map_err(|error| io_error(to, &error))?;
    Ok(())
}

/// The files right in the folder that are `chosen`.
fn copy_folder(from: &Path, to: &Path, chosen: impl Fn(&Path) -> bool) -> Result<()> {
    let entries = std::fs::read_dir(from).map_err(|_| missing(&path_text(from)))?;
    let files: Vec<PathBuf> = entries.flatten().map(|entry| entry.path()).collect();
    for file in files.iter().filter(|file| file.is_file() && chosen(file)) {
        copy(file, &to.join(file.file_name().unwrap_or_default()))?;
    }
    Ok(())
}

/// The error is what the program wrote when it failed.
fn run_step(command: Command) -> Result<()> {
    let done = run(command, &AtomicBool::new(false), || ())?;
    if done.exit_code == 0 {
        return Ok(());
    }
    let mut lines = done.output_lines;
    lines.extend(done.error_lines);
    let last = lines.split_off(lines.len().saturating_sub(20));
    Err(Error::new(ErrorCode::InvalidData, last.join("\n")))
}
