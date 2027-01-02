//! Makes the package of a game: the player program, the libraries and one file of content.

use std::env::consts::EXE_SUFFIX;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::AtomicBool;

use plana_core::error::{Error, ErrorCode, Result, ResultContext as _};
use plana_gameplay::game::Game;
use plana_platform::disk::{path_text, real_path};
use plana_platform::known_games::{find_project_file, project_file_name};
use plana_platform::pak::PACKAGE_DATA_FOLDER_NAME;
use plana_platform::process::{executable_folder, run};
use plana_runtime::asset_cooking::find_cooker;
use plana_runtime::config::RuntimeConfig;
use plana_runtime::game_build::{OutsideBuild, find_checkout, outside_library};
use plana_runtime::game_library::library_file_name;
use plana_runtime::runtime::Runtime;

use crate::engine_parts::EngineParts;
use crate::game::{GameFolder, build_outside_game};

/// `output` must be new or empty. What is made on the way stays in the game's `target/package`, so that the next
/// package takes less time; in a checkout all games share the one of the checkout.
pub fn package_game(game: &GameFolder, output: &Path) -> Result<()> {
    let output = std::path::absolute(output)
        .map_err(|error| Error::new(ErrorCode::IoFailed, error.to_string()))?;
    let output = real_path(&output);
    if output.starts_with(real_path(&game.path)) {
        let message = "a package lies outside the folder of its game";
        return Err(Error::refused(message));
    }
    let checkout = find_checkout(&executable_folder());
    if let Some(checkout) = &checkout
        && output.starts_with(real_path(checkout))
    {
        // There it would find the content of the checkout, so nobody would see what it lacks.
        let message = "a package lies outside the checkout of the engine";
        return Err(Error::refused(message));
    }
    if std::fs::read_dir(&output).is_ok_and(|mut files| files.next().is_some()) {
        let message = format!("{} already holds files", path_text(&output));
        return Err(Error::refused(message));
    }
    let (engine, work) = match &checkout {
        Some(checkout) => (EngineParts::build(checkout)?, checkout),
        None => (EngineParts::installed()?, &game.path),
    };
    let [plana, cooker, player] = ["plana", "plana_cooker", "plana_player"]
        .map(|name| engine.programs.join(format!("{name}{EXE_SUFFIX}")));
    if !cooker.is_file() {
        return Err(missing("plana_cooker"));
    }
    let name = &game.project.name;
    let library = if game.has_outside_code() {
        build_outside_game(&game.path, OutsideBuild::Shipping)?;
        outside_library(&game.path, name, OutsideBuild::Shipping)
    } else {
        game.library_of_engine(&engine.programs)
    };

    let build = work.join("target/package");
    let program = format!("plana_{name}{EXE_SUFFIX}");
    // Neither a shader that no longer exists nor the program of another engine may stay.
    let made_anew = ["shaders", "licenses"].map(|folder| build.join(folder));
    for folder in made_anew.iter().filter(|folder| folder.exists()) {
        std::fs::remove_dir_all(folder).map_err(|error| io_error(folder, &error))?;
    }
    copy(&player, &build.join(&program))?;
    copy_folder(&engine.licenses, &build.join("licenses"), |_| true)?;
    copy_folder(&engine.shaders, &build.join("shaders"), |file| {
        file.ends_with("LICENSE.txt") || file.extension().is_some_and(|kind| kind == "dds")
    })?;

    log::info!("Compressing the textures of '{name}'");
    let game_content = game.path.join("content");
    // An installed engine has its content, and that of its samples, only cooked and compressed.
    let is_installed = checkout.is_none();
    for (content, built, is_only_cooked) in [
        (&engine.content, build.join("content"), is_installed),
        (
            &game_content,
            build_of_content(&build, game),
            is_installed && !game.is_outside,
        ),
    ] {
        let cooked = built.join("cooked");
        if is_only_cooked {
            copy_folder(&content.join("cooked"), &cooked, |_| true)?;
            continue;
        }
        let mut cook = Command::new(&cooker);
        cook.arg("--content").arg(content);
        cook.arg("--output").arg(cooked);
        cook.arg("--compress-textures");
        run_step(cook).context(path_text(content))?;
    }
    prepare_in_engine(&plana, game, &engine, &build)?;

    let mut pack = Command::new(&cooker);
    pack.arg("--package").arg(&game.path);
    pack.arg("--engine-content").arg(&engine.content);
    pack.arg("--input").arg(&build).arg("--output").arg(&output);
    run_step(pack)?;
    let data = output.join(PACKAGE_DATA_FOLDER_NAME);
    let project = find_project_file(&game.path)?;
    copy(&project, &data.join(project_file_name(name)))?;
    copy(&library, &output.join(library_file_name(name)))?;
    let folders = [Some(&engine.programs), engine.runtime.as_ref()];
    for folder in folders.into_iter().flatten() {
        copy_folder(folder, &output, is_library_of_every_game)?;
    }

    // Everything that the content names is there, and the program starts.
    let mut check = Command::new(output.join(&program));
    check.arg("--content-check").current_dir(&output);
    run_step(check).context("the package does not run")?;
    log::info!("The package of '{name}' is in {}", path_text(&output));
    Ok(())
}

/// What only the engine itself can make: the shaders and what it makes of whole levels.
fn prepare_in_engine(
    plana: &Path,
    game: &GameFolder,
    engine: &EngineParts,
    build: &Path,
) -> Result<()> {
    log::info!("Checking game content before baking levels");
    let mut levels = Command::new(plana);
    levels.arg("--game").arg(&game.path);
    levels.arg("--cook-levels").arg(build);
    run_step(levels).context("the levels were not baked")?;

    log::info!("Compiling the shaders");
    let mut compile = Command::new(plana);
    compile
        .arg("--cook-shaders")
        .arg(build.join("shaders/cooked"));
    compile.arg("--content-root").arg(&engine.content);
    compile
        .arg("--game-content-root")
        .arg(game.path.join("content"));
    run_step(compile).context("the shaders were not compiled")
}

/// Where a build has the content of the game.
pub fn build_of_content(build: &Path, game: &GameFolder) -> PathBuf {
    build
        .join("samples")
        .join(&game.project.name)
        .join("content")
}

/// `build` holds the cooked content of the engine, `game_content` that of the game.
pub fn cook_levels(
    config: RuntimeConfig,
    game: Option<Box<dyn Game>>,
    build: &Path,
    game_content: &Path,
) -> Result<()> {
    let cooker = find_cooker().ok_or_else(|| missing("plana_cooker"))?;
    let manifests = [&build.join("content"), game_content]
        .map(|content| path_text(&content.join("cooked/asset_manifest.json")));
    let config = RuntimeConfig {
        asset_manifests: manifests.into(),
        hot_reload: false,
        ..config
    };
    let runtime = Runtime::new(config, game)?;
    runtime.check_package_content().into_result()?;
    let cooked = runtime.cook_levels(&cooker, &game_content.join("cooked"))?;
    log::info!("The far views need {} meshes", cooked.far_meshes);
    let navigation = cooked.navigation;
    log::info!(
        "The navigation has {} tiles, {} of them new, in {:.1} MB",
        navigation.tiles,
        navigation.baked,
        navigation.size_bytes as f64 / 1e6
    );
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

pub(crate) fn missing(part: &str) -> Error {
    let message = format!("{part} is missing beside the engine; repair it in the launcher");
    Error::not_found(message)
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
    let entries = std::fs::read_dir(from).map_err(|error| io_error(from, &error))?;
    let files: Vec<PathBuf> = entries.flatten().map(|entry| entry.path()).collect();
    for file in files.iter().filter(|file| file.is_file() && chosen(file)) {
        copy(file, &to.join(file.file_name().unwrap_or_default()))?;
    }
    Ok(())
}

/// The error is what the program says is wrong.
pub(crate) fn run_step(command: Command) -> Result<()> {
    let done = run(command, &AtomicBool::new(false), || ())?;
    if done.exit_code == 0 {
        return Ok(());
    }
    Err(Error::invalid(done.engine_error()))
}
