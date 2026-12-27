use std::rc::Rc;
use std::sync::mpsc::{Receiver, RecvTimeoutError};
use std::time::Duration;

use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::logging::History;
use plana_core::names::describe_unknown_name;
use plana_core::{bail, json_object};
use plana_runtime::runtime::{FrameEnd, Runtime};
use plana_world::world::World;

use crate::claim::EngineClaim;
use crate::command::EditorCommand;
use crate::commands::list_commands;
use crate::edit_source::EditSource;
use crate::engine_handle::{EngineHandle, Job};

/// A build and restart that an agent asked for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RebuildRestart {
    /// The game goes on where it was.
    GoOn,
    /// The scene starts from its file.
    Fresh,
}

/// The running engine together with every command that edits or drives it.
pub struct EditorCommands {
    runtime: Runtime,
    history: History,
    /// The commands and the type names their schemas list: swapped game code can bring others.
    listed: Option<(Vec<String>, Rc<[EditorCommand]>)>,
    /// Of the command that runs now.
    running_source: Option<EditSource>,
    stop_asked: bool,
    commands_run: u64,
    commands_failed: u64,
    quit_requested: bool,
    takes_rebuild_restarts: bool,
    rebuild_restart: Option<RebuildRestart>,
    claim: EngineClaim,
    handle: EngineHandle,
    jobs: Receiver<Job>,
}

impl EditorCommands {
    /// `history` is made before the runtime, so that it also holds what the start logged.
    pub fn new(runtime: Runtime, history: History) -> Self {
        let (handle, jobs) = EngineHandle::new();
        Self {
            runtime,
            history,
            listed: None,
            running_source: None,
            stop_asked: false,
            commands_run: 0,
            commands_failed: 0,
            quit_requested: false,
            takes_rebuild_restarts: false,
            rebuild_restart: None,
            claim: EngineClaim::default(),
            handle,
            jobs,
        }
    }

    pub fn runtime(&self) -> &Runtime {
        &self.runtime
    }
    pub fn runtime_mut(&mut self) -> &mut Runtime {
        &mut self.runtime
    }
    pub fn history(&self) -> &History {
        &self.history
    }
    pub fn handle(&self) -> EngineHandle {
        self.handle.clone()
    }

    pub fn claim(&self) -> &EngineClaim {
        &self.claim
    }

    pub fn list(&mut self) -> Rc<[EditorCommand]> {
        let names = type_names(&self.runtime.world);
        if let Some((_, commands)) = self.listed.as_ref().filter(|(known, _)| *known == names) {
            return commands.clone();
        }
        let commands: Rc<[EditorCommand]> = list_commands(&self.runtime.world).into();
        self.listed = Some((names, commands.clone()));
        commands
    }

    pub fn invoke(&mut self, name: &str, params: &Json, source: &EditSource) -> Result<Json> {
        if !params.is_object() {
            bail!("{name} params must be a JSON object");
        }
        let commands = self.list();
        let Some(command) = commands.iter().find(|command| command.name == name) else {
            return Err(Error::new(
                ErrorCode::NotFound,
                describe_unknown_tool(name, &commands),
            ));
        };
        let outer = self.running_source.replace(source.clone());
        if outer.is_none() {
            self.stop_asked = false;
        }
        let result = (command.run)(self, params);
        self.running_source = outer;
        self.commands_run += 1;
        if result.is_err() {
            self.commands_failed += 1;
        }
        result
    }

    /// Answers the agents that wait and runs one frame; `Quit` also when a running command is to end.
    pub fn step_frame(&mut self) -> Result<FrameEnd> {
        while let Ok(job) = self.jobs.try_recv() {
            job(self);
        }
        let is_command_stopped = self.running_source.is_some() && self.stop_asked;
        if is_command_stopped || self.quit_requested {
            return Ok(FrameEnd::Quit);
        }
        self.runtime.step_frame()
    }

    /// Plays until the player or an agent quits.
    pub fn run(&mut self) -> Result<()> {
        while self.step_frame()? == FrameEnd::Continue {}
        Ok(())
    }

    /// Runs no frames of its own: only commands move the game.
    pub fn serve_until_quit(&mut self) {
        const BETWEEN_LOOKS: Duration = Duration::from_millis(50);
        while !self.quit_requested && !self.runtime.platform().should_quit() {
            match self.jobs.recv_timeout(BETWEEN_LOOKS) {
                Ok(job) => job(self),
                Err(RecvTimeoutError::Timeout) => {}
                Err(RecvTimeoutError::Disconnected) => return,
            }
        }
    }

    /// The person ends the running command before its next frame.
    pub fn stop_running_command(&mut self) {
        self.stop_asked = true;
    }

    pub fn request_quit(&mut self) {
        self.quit_requested = true;
        self.runtime.platform().request_quit();
    }
    pub fn is_quit_requested(&self) -> bool {
        self.quit_requested
    }

    /// Only the AI chat of the Editor can build and restart the engine.
    pub fn take_rebuild_restarts(&mut self, taken: bool) {
        self.takes_rebuild_restarts = taken;
        self.rebuild_restart = None;
    }
    pub fn requested_rebuild_restart(&mut self) -> Option<RebuildRestart> {
        self.rebuild_restart.take()
    }
    pub(crate) fn request_rebuild_restart(&mut self, restart: RebuildRestart) -> Result<()> {
        if !self.takes_rebuild_restarts {
            return Err(Error::new(
                ErrorCode::Refused,
                "engine_rebuild_restart works only from the Editor AI chat; ask the user to rebuild and restart the \
                 engine",
            ));
        }
        self.rebuild_restart = Some(restart);
        Ok(())
    }

    /// Every edit is a command, so nothing was edited while this stays the same.
    pub fn commands_run(&self) -> u64 {
        self.commands_run
    }

    pub fn inspect(&self) -> Json {
        json_object! {
            "Subsystem": "plana_agent::EditorCommands",
            "CommandsRun": self.commands_run,
            "CommandsFailed": self.commands_failed,
            "QuitRequested": self.quit_requested,
        }
    }
}

fn type_names(world: &World) -> Vec<String> {
    let components = world.component_types().into_iter().map(|kind| kind.name);
    let requests = world.request_types().into_iter().map(|kind| kind.name);
    let messages = world.message_types().into_iter().map(|kind| kind.name);
    components
        .chain(requests)
        .chain(messages)
        .map(str::to_owned)
        .collect()
}

/// "scene_open" shows the scene_ tools, and a name of no such group every tool.
fn describe_unknown_tool(name: &str, commands: &[EditorCommand]) -> String {
    let group = name.split(['_', '.']).next();
    let told = || commands.iter().filter(|command| !command.for_editor_only);
    let in_group: Vec<_> = told()
        .map(|command| command.name)
        .filter(|known| known.split('_').next() == group)
        .collect();
    if in_group.is_empty() {
        let all: Vec<_> = told().map(|command| command.name).collect();
        return describe_unknown_name("tool", name, &all);
    }
    describe_unknown_name("tool", name, &in_group)
}
