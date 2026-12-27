//! Builds the code of a game while the engine runs.

use std::path::Path;
use std::process::Command;
use std::time::Instant;

use plana_core::error::{Result, ResultContext as _};
use plana_platform::process::ChildProcess;

use crate::engine_files::{ENGINE_LIBRARY, EngineFiles};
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
    running: Option<RunningBuild>,
}

impl GameBuild {
    /// For the program that runs.
    pub fn new(program: &Path) -> Self {
        let folder = program.parent().unwrap_or(Path::new(""));
        let library = folder.join(library_file_name(ENGINE_LIBRARY));
        let engine = EngineFiles::of([program.to_owned(), library]);
        if cfg!(windows) {
            engine.make_room();
        }
        let folder = folder.file_name().unwrap_or_default().to_string_lossy();
        let profile = if folder == "debug" { "dev" } else { &folder };
        Self {
            engine,
            profile: profile.to_owned(),
            running: None,
        }
    }

    /// Builds the packages of the program and its game, with one cargo command so that both get the same features of
    /// every crate. Stops a build that still runs.
    pub fn start(&mut self, workspace: &Path, packages: &[&str]) -> Result<()> {
        self.cancel();
        let mut cargo = Command::new("cargo");
        cargo.current_dir(workspace);
        cargo.args(["build", "--color", "never", "--profile", &self.profile]);
        for package in packages {
            cargo.args(["--package", package]);
        }
        // Set by a `cargo run` that started this program; they are not for this build.
        for (name, _) in std::env::vars_os() {
            let text = name.to_string_lossy();
            if text.starts_with("CARGO_PKG") || text.starts_with("CARGO_MANIFEST") {
                cargo.env_remove(&name);
            }
        }
        let mut process = ChildProcess::start(cargo).context("the build did not start")?;
        process.close_input();
        self.running = Some(RunningBuild {
            process,
            start: Instant::now(),
            output: String::new(),
        });
        Ok(())
    }

    /// Builds a game that lies outside the engine's folder against the engine that runs.
    pub fn start_outside(&mut self, project: &Path) -> Result<()> {
        self.cancel();
        let mut process = ChildProcess::start(outside_build(project, "dev")?)
            .context("the build did not start")?;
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
}

/// The cargo command for a game outside the engine's folder: `sdk/` beside the program has what it is compiled against,
/// and `rust/` the compiler, unless the one of rustup is to be taken.
pub fn outside_build(project: &Path, profile: &str) -> Result<Command> {
    let engine = plana_platform::process::executable_folder();
    let sdk = engine.join("sdk");
    if !sdk.is_dir() {
        // Way B of the trial: the game's own Cargo.toml names the engine's source.
        let mut cargo = Command::new("cargo");
        cargo.current_dir(project);
        cargo.args([
            "build",
            "--workspace",
            "--color",
            "never",
            "--profile",
            profile,
        ]);
        return Ok(cargo);
    }
    let crates = plana_platform::disk::read_file(&sdk.join("externs.txt"))?;
    let crates = String::from_utf8_lossy(&crates);
    let mut flags = vec!["-Cprefer-dynamic".to_owned(), "-L".to_owned()];
    flags.push(format!("dependency={}", sdk.display()));
    for (name, file) in crates.lines().filter_map(|line| line.split_once('=')) {
        let file = sdk.join(file);
        flags.push("--extern".to_owned());
        flags.push(format!("{name}={}", file.display()));
    }
    let own_flags = std::fs::read_to_string(sdk.join("flags.txt")).unwrap_or_default();
    flags.extend(
        own_flags
            .lines()
            .map(|line| line.replace("{engine}", &engine.display().to_string())),
    );
    let rust = engine.join("rust/bin");
    let mut cargo = if rust.is_dir() {
        let mut cargo = Command::new(rust.join(format!("cargo{}", std::env::consts::EXE_SUFFIX)));
        cargo.env(
            "RUSTC",
            rust.join(format!("rustc{}", std::env::consts::EXE_SUFFIX)),
        );
        cargo
    } else {
        Command::new("cargo")
    };
    if let Ok(version) = std::fs::read_to_string(sdk.join("rust_version.txt")) {
        cargo.env("RUSTUP_TOOLCHAIN", version.trim());
    }
    cargo.current_dir(project);
    cargo.args(["build", "--color", "never", "--profile", profile]);
    cargo.env("CARGO_ENCODED_RUSTFLAGS", flags.join("\u{1f}"));
    Ok(cargo)
}
