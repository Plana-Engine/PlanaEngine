//! Builds the code of a game while the engine runs.

use std::env::consts::EXE_SUFFIX;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::thread::JoinHandle;
use std::time::Instant;

use plana_core::error::{Error, Result, ResultContext as _};
use plana_dylib::ENGINE_BUILD;
use plana_platform::disk::{path_text, read_file};
use plana_platform::process::{ChildProcess, executable_folder, find_executable_on_path};

use crate::engine_files::{ENGINE_DYLIB, EngineFiles, make_room};
use crate::game_library::library_file_name;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BuildOutcome {
    Failed,
    /// `GameLibrary::reload` takes the new code.
    GameOnly,
    /// Only a restart of the program takes the new code.
    EngineChanged,
}

#[derive(Clone, Debug, PartialEq)]
pub struct FinishedBuild {
    pub outcome: BuildOutcome,
    pub build_sec: f64,
    /// What cargo wrote.
    pub output: String,
}

struct RunningBuild {
    process: ChildProcess,
    start: Instant,
    output: String,
}

/// Runs cargo beside the engine, one build at a time. Dropping it stops the build.
pub struct GameBuild {
    /// Since the start of the program: a build that failed after the engine was linked counts too.
    engine: EngineFiles,
    profile: String,
    /// Makes room for a new engine beside the one that runs. A build waits for it.
    preparation: Option<JoinHandle<()>>,
    running: Option<RunningBuild>,
}

impl GameBuild {
    /// For the program that runs.
    pub fn new(program: &Path) -> Self {
        let folder = program.parent().unwrap_or(Path::new(""));
        let library = folder.join(library_file_name(ENGINE_DYLIB));
        let files = [program.to_owned(), library];
        let engine = EngineFiles::of(files.clone());
        let preparation = cfg!(windows).then(|| std::thread::spawn(move || make_room(&files)));
        let folder = folder.file_name().unwrap_or_default().to_string_lossy();
        let profile = if folder == "debug" { "dev" } else { &folder };
        Self {
            engine,
            profile: profile.to_owned(),
            preparation,
            running: None,
        }
    }

    /// Builds the packages of the program and its game, with one cargo command so that both get the same features of
    /// every crate. Stops a build that still runs.
    pub fn start(&mut self, workspace: &Path, packages: &[&str]) -> Result<()> {
        self.cancel();
        let mut cargo = checkout_build(workspace);
        cargo.args(["--profile", &self.profile]);
        for package in packages {
            cargo.args(["--package", package]);
        }
        self.run(cargo)
    }

    /// Builds a game that lies outside the engine's folder against the engine that runs.
    pub fn start_outside(&mut self, game: &Path) -> Result<()> {
        self.cancel();
        self.run(outside_build(game, OutsideProfile::Making)?)
    }

    fn run(&mut self, cargo: Command) -> Result<()> {
        self.finish_preparation();
        let mut process = ChildProcess::start(cargo).context("the build did not start")?;
        process.close_input();
        self.running = Some(RunningBuild {
            process,
            start: Instant::now(),
            output: String::new(),
        });
        Ok(())
    }

    pub fn is_running(&self) -> bool {
        self.running.is_some()
    }

    /// The result of a build that has ended, once.
    pub fn take_result(&mut self) -> Option<FinishedBuild> {
        let running = self.running.as_mut()?;
        // Asked first: what cargo wrote before it ended is then there to be taken.
        let exit_code = running.process.exit_code();
        let lines = running.process.take_output_lines().into_iter();
        for line in lines.chain(running.process.take_error_lines()) {
            running.output += &line;
            running.output.push('\n');
        }
        let exit_code = exit_code?;
        let running = self.running.take()?;
        Some(FinishedBuild {
            outcome: if exit_code != 0 {
                BuildOutcome::Failed
            } else if self.engine.have_changed() {
                BuildOutcome::EngineChanged
            } else {
                BuildOutcome::GameOnly
            },
            build_sec: running.start.elapsed().as_secs_f64(),
            output: running.output,
        })
    }

    pub fn cancel(&mut self) {
        self.running = None;
    }

    fn finish_preparation(&mut self) {
        if let Some(preparation) = self.preparation.take() {
            // It has warned of what went wrong.
            _ = preparation.join();
        }
    }
}

impl Drop for GameBuild {
    fn drop(&mut self) {
        self.finish_preparation();
    }
}

/// Beside the program of an engine that can build games outside its folder: the compiler, and what games are compiled
/// against.
const TOOL_FOLDERS: [&str; 2] = ["rust", "sdk"];

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum OutsideProfile {
    /// Builds fast, for a game that is being made.
    Making,
    /// Runs fast, for a package.
    Shipping,
}

/// Whether the game in this folder has code of its own. Without, it runs that of the engine's template.
pub fn has_own_code(game: &Path) -> bool {
    game.join("Cargo.toml").is_file()
}

/// The library that `outside_build` makes of the game in this folder.
pub fn outside_library(game: &Path, name: &str, profile: OutsideProfile) -> PathBuf {
    let folder = match profile {
        OutsideProfile::Making => "target/debug",
        OutsideProfile::Shipping => "target/release",
    };
    game.join(folder).join(library_file_name(name))
}

/// The cargo command that builds a game outside the engine's folder, against the engine that runs.
pub fn outside_build(game: &Path, profile: OutsideProfile) -> Result<Command> {
    let engine = executable_folder();
    let [rust, sdk] = TOOL_FOLDERS.map(|name| engine.join(name));
    if !rust.is_dir() || !sdk.is_dir() {
        return Err(Error::not_found(
            "the game has code of its own, and the tools to build it are not installed; the launcher installs them, and \
             for an engine built from source scripts/release/make_code_tools.py makes them",
        ));
    }
    let engine = path_text(&engine);
    let read_lines = |name: &str| -> Result<Vec<String>> {
        let text = String::from_utf8_lossy(&read_file(&sdk.join(name))?).into_owned();
        Ok(text.lines().map(str::to_owned).collect())
    };
    let mut flags = vec![
        "-Cprefer-dynamic".to_owned(),
        format!("-Ldependency={}", path_text(&sdk)),
        // Cargo does not look into the files of the engine: only other flags make it build again after an update.
        format!("--cfg=plana_engine_build=\"{ENGINE_BUILD}\""),
    ];
    for line in read_lines("externs.txt")? {
        if let Some((name, file)) = line.split_once('=') {
            let file = path_text(&sdk.join(file));
            flags.push(format!("--extern={name}={file}"));
        }
    }
    let own_flags = read_lines("flags.txt")?.into_iter();
    flags.extend(own_flags.map(|flag| flag.replace("{engine}", &engine)));

    let program = |name| rust.join("bin").join(format!("{name}{EXE_SUFFIX}"));
    let mut cargo = Command::new(program("cargo"));
    cargo.env("RUSTC", program("rustc"));
    cargo.env("CARGO_ENCODED_RUSTFLAGS", flags.join("\u{1f}"));
    cargo.current_dir(game);
    cargo.args(["build", "--color", "never"]);
    if profile == OutsideProfile::Shipping {
        cargo.arg("--release");
    }
    without_cargo_run(&mut cargo);
    Ok(cargo)
}

/// The cargo command that builds the engine and all its games in their checkout, as they are released.
pub fn release_build(checkout: &Path) -> Command {
    if cfg!(windows) {
        let programs = checkout.join("target/release");
        let names = [
            format!("plana{EXE_SUFFIX}"),
            library_file_name(ENGINE_DYLIB),
        ];
        make_room(&names.map(|name| programs.join(name)));
    }
    let mut cargo = checkout_build(checkout);
    cargo.args(["--locked", "--release"]);
    cargo
}

fn checkout_build(checkout: &Path) -> Command {
    let mut cargo = Command::new("cargo");
    cargo.current_dir(checkout);
    cargo.args(["build", "--color", "never"]);
    if let Some(nasm) = find_nasm_outside_path() {
        cargo.env("NASM", nasm);
    }
    without_cargo_run(&mut cargo);
    cargo
}

/// The installer of NASM does not add its folder to PATH; the build of the video decoder reads `NASM` as well.
/// `scripts/dev/open_editor.ps1` looks in the same places, before there is a program to do it.
fn find_nasm_outside_path() -> Option<PathBuf> {
    if !cfg!(windows)
        || std::env::var_os("NASM").is_some()
        || find_executable_on_path("nasm").is_some()
    {
        return None;
    }
    let places = [
        ("ProgramFiles", "NASM/nasm.exe"),
        ("LOCALAPPDATA", "bin/NASM/nasm.exe"),
    ];
    let mut programs = places
        .into_iter()
        .filter_map(|(folder, file)| Some(Path::new(&std::env::var_os(folder)?).join(file)));
    programs.find(|program| program.is_file())
}

/// Takes out what a `cargo run` that started this program set for it.
fn without_cargo_run(cargo: &mut Command) {
    for (name, _) in std::env::vars_os() {
        let text = name.to_string_lossy();
        if text.starts_with("CARGO_PKG") || text.starts_with("CARGO_MANIFEST") {
            cargo.env_remove(&name);
        }
    }
}
