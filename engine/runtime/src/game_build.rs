//! Builds the code of a game while the engine runs.

use std::collections::BTreeSet;
use std::env::consts::{DLL_EXTENSION, EXE_SUFFIX};
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::AtomicBool;
use std::time::{Instant, UNIX_EPOCH};

use plana_core::error::{Error, Result, ResultContext as _};
use plana_core::json::Json;
use plana_dylib::{CRATES_OF_GAMES, ENGINE_BUILD};
use plana_platform::disk::{path_text, read_file, write_file_atomic};
use plana_platform::process::{ChildProcess, find_executable_on_path, run};

use crate::engine_files::{ENGINE_DYLIB, EngineFiles, built_time};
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

impl FinishedBuild {
    /// What cargo says is wrong: from the first error on.
    pub fn errors(&self) -> &str {
        let is_first = |place: &usize| *place == 0 || self.output[..*place].ends_with('\n');
        let mut places = self.output.match_indices("error").map(|(place, _)| place);
        &self.output[places.find(is_first).unwrap_or(0)..]
    }
}

/// A game outside the engine's folder waits for the files of the engine that it is compiled against.
struct WaitingGame {
    folder: PathBuf,
    build: OutsideBuild,
    checkout: PathBuf,
    /// Cargo's own list of what it made of the engine, one JSON object in a line.
    made: String,
}

struct RunningBuild {
    process: ChildProcess,
    start: Instant,
    output: String,
    waiting: Option<WaitingGame>,
}

/// Runs cargo beside the engine, one build at a time. Dropping it stops the build.
pub struct GameBuild {
    /// Since the start of the program: a build that failed after the engine was linked counts too.
    engine: EngineFiles,
    /// Where the program lies.
    programs: PathBuf,
    profile: String,
    running: Option<RunningBuild>,
}

impl GameBuild {
    /// For the program that runs.
    pub fn new(program: &Path) -> Self {
        let folder = program.parent().unwrap_or(Path::new(""));
        let library = folder.join(library_file_name(ENGINE_DYLIB));
        let engine = EngineFiles::of([program.to_owned(), library]);
        if cfg!(windows) {
            engine.make_room();
        }
        let name = folder.file_name().unwrap_or_default().to_string_lossy();
        let profile = if name == "debug" { "dev" } else { &name };
        Self {
            engine,
            programs: folder.to_owned(),
            profile: profile.to_owned(),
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

    /// Builds a game that lies outside the engine's folder against the engine that runs, or runs the tests of one. In a
    /// checkout the engine is built first, when its sources changed.
    pub fn start_outside(&mut self, game: &Path, build: OutsideBuild) -> Result<()> {
        self.cancel();
        let Some(checkout) = find_checkout(&self.programs) else {
            let tools = CodeTools::installed(&self.programs)?;
            return self.run(outside_build(&self.programs, game, build, &tools));
        };
        let mut cargo = checkout_build(&checkout);
        cargo.args(["--message-format", "json-render-diagnostics"]);
        let profile = match build {
            OutsideBuild::Shipping => "release",
            OutsideBuild::Making | OutsideBuild::Testing => &self.profile,
        };
        cargo.args(["--profile", profile]);
        self.run(cargo)?;
        if let Some(running) = &mut self.running {
            running.waiting = Some(WaitingGame {
                folder: game.to_owned(),
                build,
                checkout,
                made: String::new(),
            });
        }
        Ok(())
    }

    fn run(&mut self, cargo: Command) -> Result<()> {
        self.running = Some(RunningBuild {
            process: start_cargo(cargo)?,
            start: Instant::now(),
            output: String::new(),
            waiting: None,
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
        for line in running.process.take_output_lines() {
            let waiting = running.waiting.as_mut();
            let text = waiting.map_or(&mut running.output, |game| &mut game.made);
            *text += &line;
            text.push('\n');
        }
        for line in running.process.take_error_lines() {
            running.output += &line;
            running.output.push('\n');
        }
        let mut has_failed = exit_code? != 0;
        let mut running = self.running.take()?;
        if !has_failed && let Some(game) = running.waiting.take() {
            match self.start_waiting(&game) {
                Ok(process) => {
                    running.process = process;
                    self.running = Some(running);
                    return None;
                }
                Err(error) => {
                    has_failed = true;
                    running.output += &format!("error: {}\n", error.message);
                }
            }
        }
        Some(FinishedBuild {
            outcome: if has_failed {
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

    fn start_waiting(&self, game: &WaitingGame) -> Result<ChildProcess> {
        let tools = CodeTools::of_checkout(&game.checkout, &game.made)?;
        start_cargo(outside_build(
            &self.programs,
            &game.folder,
            game.build,
            &tools,
        ))
    }

    pub fn cancel(&mut self) {
        self.running = None;
    }
}

fn start_cargo(cargo: Command) -> Result<ChildProcess> {
    let mut process = ChildProcess::start(cargo).context("the build did not start")?;
    process.close_input();
    Ok(process)
}

/// The engine's samples, beside its programs or above them.
pub fn find_samples_folder(programs: &Path) -> Option<PathBuf> {
    /// As far as the content folders are looked for.
    const SEARCHED_LEVELS: usize = 4;
    let mut folders = programs.ancestors().take(SEARCHED_LEVELS);
    folders.find_map(|folder| Some(folder.join("samples")).filter(|games| games.is_dir()))
}

/// The checkout that these programs were built in.
pub fn find_checkout(programs: &Path) -> Option<PathBuf> {
    let root = find_samples_folder(programs)?.parent()?.to_owned();
    root.join("Cargo.lock").is_file().then_some(root)
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum OutsideBuild {
    /// Builds fast, for a game that is being made.
    Making,
    /// Builds what `Making` does and the tests of the game, and runs them.
    Testing,
    /// Runs fast, for a package.
    Shipping,
}

/// Whether the game in this folder has code of its own. Without, it runs that of the engine's template.
pub fn has_own_code(game: &Path) -> bool {
    game.join("Cargo.toml").is_file()
}

/// The library that a build makes of the game in this folder.
pub fn outside_library(game: &Path, name: &str, build: OutsideBuild) -> PathBuf {
    let folder = match build {
        OutsideBuild::Making | OutsideBuild::Testing => "target/debug",
        OutsideBuild::Shipping => "target/release",
    };
    game.join(folder).join(library_file_name(name))
}

/// What a game outside the engine's folder is compiled with.
struct CodeTools {
    /// Where the compiler that built the engine is installed.
    rust: PathBuf,
    /// They name the crates of the engine.
    flags: Vec<String>,
}

impl CodeTools {
    /// They lie beside the program of an installed engine.
    fn installed(programs: &Path) -> Result<Self> {
        let [rust, sdk] = ["rust", "sdk"].map(|name| programs.join(name));
        if !rust.is_dir() || !sdk.is_dir() {
            return Err(Error::not_found(
                "the game has code of its own, and the tools to build it are not installed; the launcher installs them",
            ));
        }
        let read_lines = |name: &str| -> Result<Vec<String>> {
            let text = String::from_utf8_lossy(&read_file(&sdk.join(name))?).into_owned();
            Ok(text.lines().map(str::to_owned).collect())
        };
        let mut flags = vec![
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
        let programs = path_text(programs);
        let own_flags = read_lines("flags.txt")?.into_iter();
        flags.extend(own_flags.map(|flag| flag.replace("{engine}", &programs)));
        Ok(Self { rust, flags })
    }

    /// What cargo has just made of the engine. `made`: its list of that.
    fn of_checkout(checkout: &Path, made: &str) -> Result<Self> {
        let mut ask = Command::new("rustc");
        ask.args(["--print", "sysroot"]).current_dir(checkout);
        without_cargo_run(&mut ask);
        let answer = run(ask, &AtomicBool::new(false), || ())?;
        let rust = answer.output_lines.first().map(PathBuf::from);
        let rust = rust.ok_or_else(|| Error::not_found("rustc does not say where it lies"))?;

        let (lines, built) = flags_of_engine(made)?;
        // Too many for a command line of Windows.
        let file = checkout.join("target/flags_of_games.txt");
        write_file_atomic(&file, lines.join("\n").as_bytes())?;
        let flags = vec![
            format!("@{}", path_text(&file)),
            format!("--cfg=plana_engine_build=\"{built}\""),
        ];
        Ok(Self { rust, flags })
    }
}

/// The compiler's flags that name the crates of the engine, and when the engine library was built.
fn flags_of_engine(made: &str) -> Result<(Vec<String>, u128)> {
    let mut flags = BTreeSet::new();
    let mut built = None;
    for line in made.lines() {
        let message = Json::parse(line.as_bytes())?;
        // The link of a game names the C libraries of the engine's crates, although it finds all in the engine library.
        for path in message["linked_paths"].elements() {
            flags.insert(format!("-L{}", path.as_str().unwrap_or_default()));
        }
        let name = message["target"]["name"].as_str().unwrap_or_default();
        let is_engine = name == ENGINE_DYLIB;
        let files = message["filenames"].elements().iter();
        let files = files.filter_map(|file| Some(Path::new(file.as_str()?)));
        for file in files {
            let ending = file.extension().unwrap_or_default().to_string_lossy();
            let is_library = DLL_EXTENSION == ending;
            if !(is_library || (ending == "rmeta" && !is_engine)) {
                continue;
            }
            let folder = path_text(file.parent().unwrap_or(file));
            flags.insert(format!("-Ldependency={folder}"));
            if is_engine || CRATES_OF_GAMES.contains(&name) {
                flags.insert(format!("--extern={name}={}", path_text(file)));
            }
            if is_engine {
                built = built_time(file);
            }
        }
    }
    if cfg!(windows) {
        flags.insert("-Clinker=rust-lld".to_owned());
    }
    let built = built.and_then(|time| time.duration_since(UNIX_EPOCH).ok());
    let built = built.ok_or_else(|| Error::not_found("cargo made no engine library"))?;
    Ok((flags.into_iter().collect(), built.as_nanos()))
}

/// The cargo command that builds a game outside the engine's folder. `programs`: where the program of the engine lies.
fn outside_build(programs: &Path, game: &Path, build: OutsideBuild, tools: &CodeTools) -> Command {
    let mut flags = vec![
        "-Cprefer-dynamic".to_owned(),
        // The tests of a game find there what its library needs.
        format!("-Ldependency={}", path_text(programs)),
    ];
    flags.extend_from_slice(&tools.flags);
    let program = |name| tools.rust.join("bin").join(format!("{name}{EXE_SUFFIX}"));
    let mut cargo = Command::new(program("cargo"));
    cargo.env("RUSTC", program("rustc"));
    cargo.env("CARGO_ENCODED_RUSTFLAGS", flags.join("\u{1f}"));
    cargo.current_dir(game);
    cargo.arg(match build {
        OutsideBuild::Testing => "test",
        OutsideBuild::Making | OutsideBuild::Shipping => "build",
    });
    cargo.args(["--color", "never"]);
    // `outside_library` looks there, whatever folder the user or a cargo config names.
    cargo.env("CARGO_TARGET_DIR", game.join("target"));
    match build {
        OutsideBuild::Making => {}
        OutsideBuild::Shipping => {
            cargo.arg("--release");
        }
        OutsideBuild::Testing => {
            // One test that fails hides no other.
            cargo.arg("--no-fail-fast");
            cargo.args(["--", "--show-output"]);
            find_libraries_in(&mut cargo, programs);
        }
    }
    without_cargo_run(&mut cargo);
    cargo
}

/// What the command starts finds shared libraries in this folder too.
fn find_libraries_in(command: &mut Command, folder: &Path) {
    let name = if cfg!(windows) {
        "PATH"
    } else {
        "LD_LIBRARY_PATH"
    };
    let known = std::env::var_os(name).unwrap_or_default();
    let known = std::env::split_paths(&known).filter(|known| !known.as_os_str().is_empty());
    let folders = [folder.to_owned()].into_iter().chain(known);
    if let Ok(folders) = std::env::join_paths(folders) {
        command.env(name, folders);
    }
}

/// The cargo command that builds the engine and all its games in their checkout, as they are released.
pub fn release_build(checkout: &Path) -> Command {
    if cfg!(windows) {
        let programs = checkout.join("target/release");
        let names = [
            format!("plana{EXE_SUFFIX}"),
            library_file_name(ENGINE_DYLIB),
        ];
        EngineFiles::of(names.map(|name| programs.join(name))).make_room();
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
