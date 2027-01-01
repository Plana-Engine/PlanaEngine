use std::collections::BTreeSet;
use std::path::PathBuf;
use std::rc::Rc;
use std::sync::mpsc::{Receiver, RecvTimeoutError};
use std::time::{Duration, Instant};

use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::logging::History;
use plana_core::names::describe_unknown_name;
use plana_core::uuid::Uuid;
use plana_core::{bail, json_object};
use plana_runtime::runtime::{FrameClock, FrameEnd, Runtime, SavedScene, StartedFrame};
use plana_world::scene::edits::SceneEditSet;
use plana_world::world::World;

use crate::claim::EngineClaim;
use crate::command::EditorCommand;
use crate::commands::list_commands;
use crate::edit_source::EditSource;
use crate::engine_handle::{EngineHandle, Job};
use crate::recorder::Recorder;
use crate::screenshot::save_screenshot_on_key_press;
use crate::test_guests::TestGuests;
use crate::undo::{UndoResult, UndoStack};
use crate::unsaved::{KeptEdits, UnsavedWork, WorkLostBy};
use crate::world_editor::WorldEditor;

/// A build and restart that an agent asked for.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RebuildRestart {
    /// The game goes on where it was.
    GoOn,
    /// The scene starts from its file.
    Fresh,
}

pub(crate) enum CommandOrigin {
    Direct,
    Playtest,
    /// All runs start with the author's edits, before any step of the scenario.
    PlaytestStart(Rc<SceneEditSet>),
}

/// A tool that works in every frame, also in those that a command runs. While it works, frames run without it.
pub trait FrameTool {
    /// Before the game takes the input.
    fn before_ticks(&mut self, commands: &mut EditorCommands, frame: &StartedFrame);
    /// Before the frame is shown.
    fn before_shown(&mut self, commands: &mut EditorCommands, frame: &StartedFrame);
    /// The person pressed the key for a screenshot.
    fn show_screenshot_outcome(&mut self, commands: &mut EditorCommands, outcome: Result<String>);
}

/// The running engine together with every command that edits or drives it.
pub struct EditorCommands {
    runtime: Runtime,
    history: History,
    /// The commands and the type names their schemas list: swapped game code can bring others.
    listed: Option<(Vec<String>, Rc<[EditorCommand]>)>,
    /// Of the command that runs now.
    running_source: Option<EditSource>,
    origin: CommandOrigin,
    stop_asked: bool,
    undo: UndoStack,
    kept_edits: KeptEdits,
    pub(crate) recorder: Recorder,
    test_guests: TestGuests,
    is_person_present: bool,
    written_by_person: BTreeSet<PathBuf>,
    commands_run: u64,
    commands_failed: u64,
    quit_requested: bool,
    takes_rebuild_restarts: bool,
    rebuild_restart: Option<RebuildRestart>,
    claim: EngineClaim,
    handle: EngineHandle,
    jobs: Receiver<Job>,
    frame_tool: Option<Box<dyn FrameTool>>,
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
            origin: CommandOrigin::Direct,
            stop_asked: false,
            undo: UndoStack::default(),
            kept_edits: KeptEdits::default(),
            recorder: Recorder::default(),
            test_guests: TestGuests::default(),
            is_person_present: false,
            written_by_person: BTreeSet::new(),
            commands_run: 0,
            commands_failed: 0,
            quit_requested: false,
            takes_rebuild_restarts: false,
            rebuild_restart: None,
            claim: EngineClaim::default(),
            handle,
            jobs,
            frame_tool: None,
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

    pub(crate) fn origin(&self) -> &CommandOrigin {
        &self.origin
    }

    pub fn invoke(&mut self, name: &str, params: &Json, source: &EditSource) -> Result<Json> {
        self.invoke_from(name, params, source, CommandOrigin::Direct)
    }

    pub(crate) fn invoke_from(
        &mut self,
        name: &str,
        params: &Json,
        source: &EditSource,
        origin: CommandOrigin,
    ) -> Result<Json> {
        if !params.is_object() {
            bail!("{name} params must be a JSON object");
        }
        let commands = self.list();
        let Some(command) = commands.iter().find(|command| command.name == name) else {
            return Err(Error::not_found(describe_unknown_tool(name, &commands)));
        };
        let outer_origin = std::mem::replace(&mut self.origin, origin);
        let outer = self.running_source.replace(source.clone());
        if outer.is_none() {
            self.stop_asked = false;
        }
        let has_own_group = !self.undo.has_open_group(source);
        if has_own_group {
            self.undo.begin_group(source, Vec::new());
        }
        let writes_before = self.runtime.files().write_count();
        let result = (command.run)(self, params);
        if !source.is_agent() {
            let written = self.runtime.files().list_files_written_since(writes_before);
            self.written_by_person.extend(written);
        }
        if has_own_group {
            self.end_undo_group(source);
        }
        self.running_source = outer;
        self.origin = outer_origin;
        self.commands_run += 1;
        if result.is_err() {
            self.commands_failed += 1;
        }
        result
    }

    /// Who runs the command that runs now.
    pub(crate) fn source(&self) -> &EditSource {
        self.running_source
            .as_ref()
            .expect("only the function of a command asks who runs it")
    }

    pub(crate) fn world_editor(&mut self) -> WorldEditor<'_> {
        let source = self
            .running_source
            .as_ref()
            .expect("only the function of a command edits the world");
        WorldEditor::new(&mut self.runtime, &mut self.undo, source)
    }

    pub fn undo_stack(&self) -> &UndoStack {
        &self.undo
    }
    /// Every edit of the source is one step until `end_undo_group`. No one else may change what is in `held`: entities
    /// by UUID, tunings by name, materials and particle effects by path.
    pub fn begin_undo_group(&mut self, source: &EditSource, held: Vec<String>) -> u64 {
        self.undo.begin_group(source, held)
    }
    pub fn end_undo_group(&mut self, source: &EditSource) {
        if let Some(step) = self.undo.find_open_step(source) {
            step.forget_unchanged(&mut self.runtime);
        }
        self.undo.end_group(source);
    }
    /// Makes what the source did in its open group the newest step, if nothing stands in the way. Returns whether it is.
    pub fn raise_undo_group(&mut self, source: &EditSource) -> bool {
        self.undo.raise_open_step(source, &self.runtime)
    }
    pub(crate) fn undo_newest(&mut self) -> UndoResult {
        self.undo.undo(&mut self.runtime)
    }
    pub(crate) fn redo_newest(&mut self) -> UndoResult {
        self.undo.redo(&mut self.runtime)
    }
    /// Takes back one step however old, as a new edit of the source.
    pub fn revert_step(&mut self, place: usize, source: &EditSource) -> UndoResult {
        self.undo.revert(place, &mut self.runtime, source)
    }

    /// Saves the edits of these entities, or all without any. What the save writes into prefab files goes into the
    /// open step of the source, so that undoing its edits puts the files back too.
    pub(crate) fn save_scene(&mut self, path: &str, entities: &[Uuid]) -> Result<SavedScene> {
        let Self {
            runtime,
            undo,
            running_source,
            ..
        } = self;
        let mut step = running_source
            .as_ref()
            .and_then(|source| undo.find_open_step(source));
        let mut prefabs = Vec::new();
        if let Some(step) = &mut step {
            let mut edits = runtime.scene_edits().clone();
            if !entities.is_empty() {
                let mut only = SceneEditSet::default();
                for &uuid in entities {
                    only.set(uuid, edits.find(uuid).cloned().unwrap_or_default());
                }
                edits = only;
            }
            prefabs = runtime.prefab_files_of_save(edits);
            for prefab in &prefabs {
                step.record_prefab_file_write(runtime.files(), prefab.as_str());
            }
        }
        let saved = if entities.is_empty() {
            runtime.save_scene(path)
        } else {
            runtime.save_entities(path, entities)
        };
        if let Some(step) = step {
            for prefab in &prefabs {
                step.note_prefab_file_written(runtime.files(), prefab.as_str());
            }
        }
        saved
    }

    /// While a person works in the Editor, no agent takes unsaved work away.
    pub fn set_person_present(&mut self, present: bool) {
        self.is_person_present = present;
    }
    /// A playtest protects unsaved edits even when no person is present.
    pub(crate) fn check_no_work_lost(&self, by: WorkLostBy) -> Result<()> {
        if matches!(self.origin, CommandOrigin::Direct)
            && (!self.is_person_present || !self.source().is_agent())
        {
            return Ok(());
        }
        let work = UnsavedWork::find(&self.runtime, by);
        if work.is_empty() {
            return Ok(());
        }
        let message = format!(
            "nothing changed, because this would lose unsaved work of the person or of you: {}. Take back what you \
             changed yourself (edit_undo, scene_discard); ask the person to save the rest or to do this step \
             themselves",
            work.describe()
        );
        Err(Error::refused(message))
    }
    /// The files on disk that the person's commands wrote since the last call.
    pub fn take_files_written_by_person(&mut self) -> BTreeSet<PathBuf> {
        std::mem::take(&mut self.written_by_person)
    }

    pub fn kept_edits(&self) -> &KeptEdits {
        &self.kept_edits
    }
    pub fn kept_edits_mut(&mut self) -> &mut KeptEdits {
        &mut self.kept_edits
    }
    /// The Editor calls it every frame.
    pub fn keep_unsaved_edits(&mut self, now: Instant) {
        self.kept_edits
            .update(&self.runtime, self.commands_run, now);
    }
    /// The run ends without asking the person about their edits, so the next Editor offers them.
    pub fn leave_unsaved_edits_for_next_run(&mut self) {
        self.kept_edits.leave_for_next_run(&self.runtime);
    }
    pub(crate) fn restore_kept_edits(&mut self) -> Result<Json> {
        self.kept_edits.restore_leftover(&mut self.runtime)
    }

    /// Answers the agents that wait and runs one frame; `Quit` also when a running command is to end.
    pub fn step_frame(&mut self) -> Result<FrameEnd> {
        self.step_frame_after(FrameClock::Configured, |_| {})
    }
    pub(crate) fn step_tick(&mut self) -> Result<FrameEnd> {
        self.step_frame_after(FrameClock::OneTick, |_| {})
    }
    pub(crate) fn step_frame_without_picture(&mut self) -> Result<FrameEnd> {
        self.step_frame_after(FrameClock::Configured, StartedFrame::skip_picture)
    }

    fn step_frame_after(
        &mut self,
        clock: FrameClock,
        prepare: impl FnOnce(&mut StartedFrame),
    ) -> Result<FrameEnd> {
        while let Ok(job) = self.jobs.try_recv() {
            job(self);
        }
        let is_command_stopped = self.running_source.is_some() && self.stop_asked;
        if is_command_stopped || self.quit_requested {
            return Ok(FrameEnd::Quit);
        }
        if let Some(outcome) = save_screenshot_on_key_press(&mut self.runtime) {
            self.with_frame_tool(|tool, commands| tool.show_screenshot_outcome(commands, outcome));
        }
        let Some(mut frame) = self.runtime.start_frame_with_clock(clock) else {
            return Ok(FrameEnd::Quit);
        };
        prepare(&mut frame);
        self.with_frame_tool(|tool, commands| tool.before_ticks(commands, &frame));
        self.runtime.play_frame(&mut frame)?;
        self.with_frame_tool(|tool, commands| tool.before_shown(commands, &frame));
        let end = self.runtime.finish_frame(&frame)?;
        self.film_frame();
        self.test_guests.update(&mut self.runtime);
        Ok(end)
    }

    /// How many people the next play has on this PC, the one at this engine included.
    pub fn people_of_play(&self) -> u32 {
        self.test_guests.people
    }
    /// Returns how many it had before.
    pub(crate) fn set_people_of_play(&mut self, people: u32) -> u32 {
        std::mem::replace(&mut self.test_guests.people, people)
    }
    /// The program that the others play in, when it is not the one that runs.
    pub fn set_program_of_others(&mut self, program: PathBuf) {
        self.test_guests.program = Some(program);
    }
    /// Refuses a play of several people whose scene is not saved.
    pub fn check_play_can_start(&self) -> Result<()> {
        self.test_guests.check_can_begin(&self.runtime)
    }

    pub fn set_frame_tool(&mut self, tool: Option<Box<dyn FrameTool>>) {
        self.frame_tool = tool;
    }
    fn with_frame_tool(&mut self, work: impl FnOnce(&mut dyn FrameTool, &mut Self)) {
        if let Some(mut tool) = self.frame_tool.take() {
            work(&mut *tool, self);
            self.frame_tool = Some(tool);
        }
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

    pub(crate) fn is_stop_asked(&self) -> bool {
        self.stop_asked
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
            return Err(Error::refused(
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
            "commands_run": self.commands_run,
            "commands_failed": self.commands_failed,
            "quit_requested": self.quit_requested,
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
