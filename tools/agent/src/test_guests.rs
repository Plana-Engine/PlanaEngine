//! The people beside the one at this engine who play along when a multiplayer game is tested on one PC: each in another
//! run of this program, which joins by itself.

use std::path::PathBuf;
use std::process::Command;

use log::{error, info};
use plana_core::error::{Error, Result};
use plana_platform::process::{ChildProcess, hide_console};
use plana_runtime::runtime::Runtime;

use crate::own_program::content_arguments;

pub const MOST_PEOPLE: u32 = 4;
const WINDOW_SIZE: [&str; 4] = ["--width", "960", "--height", "540"];
/// Runs until the game ends, without a window.
const NO_WINDOW: [&str; 2] = ["--frames", "0"];

struct Guest {
    name: String,
    program: ChildProcess,
}

impl Guest {
    fn pass_on_errors(&mut self) {
        let mut told = self.program.take_output_lines();
        told.extend(self.program.take_error_lines());
        for line in told.iter().filter(|line| line.contains("[ERROR]")) {
            error!("{}: {line}", self.name);
        }
    }
}

pub(crate) struct TestGuests {
    /// The one at this engine included.
    pub people: u32,
    /// `None` starts the program that runs.
    pub program: Option<PathBuf>,
    has_begun: bool,
    guests: Vec<Guest>,
}

impl Default for TestGuests {
    fn default() -> Self {
        Self {
            people: 1,
            program: None,
            has_begun: false,
            guests: Vec::new(),
        }
    }
}

impl TestGuests {
    pub fn check_can_begin(&self, runtime: &Runtime) -> Result<()> {
        let is_begun = runtime.has_play_started() || runtime.is_in_multiplayer_game();
        if self.people == 1 || is_begun {
            return Ok(());
        }
        if runtime.scene_path().is_none() || !runtime.scene_edits().is_empty() {
            return Err(Error::refused(
                "the other players read the scene from its file, so save it before a play of several people",
            ));
        }
        Ok(())
    }

    /// After every frame: they come when a play starts, and leave when it ends.
    pub fn update(&mut self, runtime: &mut Runtime) {
        for guest in &mut self.guests {
            guest.pass_on_errors();
        }
        if !runtime.has_play_started() {
            self.guests.clear();
            self.has_begun = false;
            return;
        }
        if !std::mem::replace(&mut self.has_begun, true)
            && self.people > 1
            && !runtime.is_in_multiplayer_game()
            && let Err(problem) = self.begin(runtime)
        {
            error!("Only one person plays: {}", problem.message);
        }
    }

    fn begin(&mut self, runtime: &mut Runtime) -> Result<()> {
        let port = runtime.host_game_on_this_pc(self.people)?;
        for number in 2..=self.people {
            let name = format!("Player {number}");
            let program = ChildProcess::start(self.command(runtime, port, &name))?;
            self.guests.push(Guest { name, program });
        }
        info!("{} people play on this PC", self.people);
        Ok(())
    }

    fn command(&self, runtime: &Runtime, port: u16, name: &str) -> Command {
        let this_program = || std::env::current_exe().unwrap_or_default();
        let mut command = Command::new(self.program.clone().unwrap_or_else(this_program));
        let (address, config) = (format!("localhost:{port}"), runtime.config());
        command.args(["--join", &address, "--player", name]);
        command.args(["--tick-rate", &config.tick_hz.to_string()]);
        command.args(content_arguments(runtime, None));
        if config.has_window() {
            command.args(WINDOW_SIZE);
        } else {
            command.args(NO_WINDOW);
        }
        hide_console(&mut command);
        command
    }
}
