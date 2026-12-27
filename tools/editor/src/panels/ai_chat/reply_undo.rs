//! What the Undo button of the chat takes back: the world edits and the changed files of each reply. Git looks through
//! the files on another thread, so a reply begins once `prepare` says that the state before it is kept.

use std::path::PathBuf;
use std::thread::JoinHandle;

use log::warn;
use plana_agent::ai_chat::code_checkpoint::{
    CodeCheckpoint, FileBefore, read_checkpoints, write_checkpoints,
};
use plana_agent::{EditSource, EditorCommands};
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::json_object;

use crate::context::EditorContext;

/// The name of the chat's agent among the sessions that edit.
pub const CHAT_SESSION: &str = "ai_chat";
/// The replies whose changes are kept.
const MAX_REPLIES: usize = 20;
const COPIES_PREFIX: &str = "turn_";

type GitWork = JoinHandle<Result<CodeCheckpoint>>;

#[derive(Default)]
enum Phase {
    #[default]
    NoReply,
    Preparing(GitWork),
    /// Outside a repository, and when git failed, only the world edits can be taken back.
    Prepared(Option<CodeCheckpoint>),
    Open {
        group: u64,
        code: Option<CodeCheckpoint>,
    },
    Ending {
        /// `None` for a reply that began in an earlier run.
        group: Option<u64>,
        work: GitWork,
    },
}

/// One reply that changed something.
struct Reply {
    /// Its world edits are the undo steps of this group. `None` for a reply of an earlier run, and once they were taken
    /// back from under later edits, which leaves the steps listed.
    world_edits: Option<u64>,
    code: Option<CodeCheckpoint>,
}

/// What an undo did.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct UndoneReply {
    pub summary: String,
    pub problems: Vec<String>,
    /// Code went back, so the engine that runs no longer matches it.
    pub needs_rebuild: bool,
}

#[derive(Default)]
pub struct ReplyUndo {
    repository: Option<PathBuf>,
    /// Holds the copies of files.
    folder: PathBuf,
    replies: Vec<Reply>,
    phase: Phase,
    /// What the person wrote since the reply began and `code` does not know yet.
    persons_files: Vec<PathBuf>,
    has_last_changed_nothing: bool,
    last_checkpoint: u64,
}

fn chat_source() -> EditSource {
    EditSource::agent(CHAT_SESSION)
}

fn finish(mut checkpoint: CodeCheckpoint) -> GitWork {
    std::thread::spawn(move || {
        checkpoint.finish()?;
        Ok(checkpoint)
    })
}

/// `None`, with a warning, when git failed.
fn take_result(work: GitWork) -> Option<CodeCheckpoint> {
    let panicked = |_| Err(Error::new(ErrorCode::Internal, "the thread for git ended"));
    match work.join().unwrap_or_else(panicked) {
        Ok(checkpoint) => Some(checkpoint),
        Err(error) => {
            warn!("The file changes of this reply of the AI cannot be undone: {error}");
            None
        }
    }
}

fn delete_copies(checkpoint: &CodeCheckpoint) {
    _ = std::fs::remove_dir_all(checkpoint.storage());
}

impl Reply {
    /// False once its steps were undone with Ctrl+Z.
    fn has_world_edits(&self, commands: &EditorCommands) -> bool {
        let undo_stack = commands.undo_stack();
        self.world_edits
            .is_some_and(|group| undo_stack.has_step_of(group))
    }
    fn has_changes(&self, commands: &EditorCommands) -> bool {
        self.has_world_edits(commands) || self.code.is_some()
    }
    fn is_under_newer_edit(&self, commands: &EditorCommands) -> bool {
        let undo_stack = commands.undo_stack();
        self.world_edits.is_some_and(|group| {
            undo_stack.has_step_of(group) && undo_stack.has_later_edit_over(group)
        })
    }

    /// Keeps what was edited after the reply.
    fn take_back_world_edits(
        &mut self,
        commands: &mut EditorCommands,
        done: &mut Vec<String>,
        problems: &mut Vec<String>,
    ) {
        let Some(group) = self.world_edits else {
            return;
        };
        let mut run = |commands: &mut EditorCommands, command, params: &Json| {
            let answer = commands.invoke(command, params, &EditSource::Person);
            match &answer {
                Ok(answer) => {
                    done.push(answer.str_or("Summary", "").to_owned());
                    let told = answer.get("Problems").elements().iter();
                    problems.extend(told.filter_map(Json::as_str).map(str::to_owned));
                }
                Err(error) => problems.push(error.message.clone()),
            }
            answer.is_ok()
        };
        let count = |commands: &EditorCommands| commands.undo_stack().steps().len();
        let is_own = |commands: &EditorCommands, place: usize| {
            let step = commands.undo_stack().steps().get(place);
            step.is_some_and(|step| step.group() == group)
        };
        let mut place = count(commands);
        while place > 0 && is_own(commands, place - 1) {
            // It stays while the game is in another scene.
            if !run(commands, "edit_undo", &Json::object()) || count(commands) == place {
                return;
            }
            place = count(commands);
        }
        while place > 0 {
            place -= 1;
            if !is_own(commands, place) {
                continue;
            }
            let listed = count(commands);
            if !run(commands, "edit_revert", &json_object! { "Step": place }) {
                return;
            }
            self.world_edits = None;
            // The revert is a step of its own, which drops the oldest one once the history is full.
            if count(commands) == listed {
                place = place.saturating_sub(1);
            }
        }
    }
}

impl ReplyUndo {
    /// Without a repository only world edits can be taken back.
    pub fn new(repository: Option<PathBuf>, folder: PathBuf) -> Self {
        Self {
            repository,
            folder,
            ..Self::default()
        }
    }

    /// Takes over the replies of the run before, also the one that a crash cut off.
    pub fn continue_saved(&mut self) {
        let saved = match read_checkpoints(&self.folder) {
            Ok(saved) => saved,
            Err(error) => {
                warn!("The AI's earlier replies cannot be undone: {error}");
                return;
            }
        };
        for checkpoint in saved {
            let name = checkpoint.storage().file_name().unwrap_or_default();
            let number = name
                .to_str()
                .and_then(|name| name.strip_prefix(COPIES_PREFIX));
            let number = number.and_then(|number| number.parse().ok()).unwrap_or(0);
            self.last_checkpoint = self.last_checkpoint.max(number);
            if checkpoint.is_finished() {
                self.replies.push(Reply {
                    world_edits: None,
                    code: Some(checkpoint),
                });
            } else {
                self.phase = Phase::Ending {
                    group: None,
                    work: finish(checkpoint),
                };
            }
        }
    }

    pub fn forget(&mut self, commands: &mut EditorCommands) {
        self.stop(commands);
        if let Phase::Preparing(work) | Phase::Ending { work, .. } = std::mem::take(&mut self.phase)
        {
            // It writes into the folder until then.
            _ = work.join();
        }
        self.replies.clear();
        self.persons_files.clear();
        _ = std::fs::remove_dir_all(&self.folder);
    }
    pub fn stop(&mut self, commands: &mut EditorCommands) {
        commands.end_undo_group(&chat_source());
    }

    pub fn update(&mut self, commands: &mut EditorCommands) {
        let written = commands.take_files_written_by_person();
        if !matches!(self.phase, Phase::NoReply) {
            self.persons_files.extend(written);
        }
        self.phase = match std::mem::take(&mut self.phase) {
            Phase::Preparing(work) if work.is_finished() => {
                self.phase = Phase::Prepared(take_result(work));
                self.keep_persons_files();
                self.save();
                return;
            }
            Phase::Ending { group, work } if work.is_finished() => {
                let mut code = take_result(work);
                self.note_persons_files(code.as_mut());
                self.add_reply(commands, group, code);
                return;
            }
            phase => phase,
        };
        self.keep_persons_files();
    }

    /// Returns whether there were any.
    fn note_persons_files(&mut self, code: Option<&mut CodeCheckpoint>) -> bool {
        let Some(code) = code.filter(|_| !self.persons_files.is_empty()) else {
            return false;
        };
        for file in std::mem::take(&mut self.persons_files) {
            if let Err(error) = code.keep_persons_file(&file) {
                warn!("AI chat: {error}");
            }
        }
        true
    }
    fn keep_persons_files(&mut self) {
        let mut phase = std::mem::take(&mut self.phase);
        let mut is_noted = false;
        if let Phase::Prepared(code) | Phase::Open { code, .. } = &mut phase {
            is_noted = self.note_persons_files(code.as_mut());
        }
        self.phase = phase;
        if is_noted {
            self.save();
        }
    }

    /// Returns whether the files are kept as they are before the reply.
    pub fn prepare(&mut self) -> bool {
        if matches!(self.phase, Phase::NoReply) {
            self.persons_files.clear();
            self.phase = match self.repository.clone() {
                None => Phase::Prepared(None),
                Some(repository) => {
                    self.last_checkpoint += 1;
                    let copies = format!("{COPIES_PREFIX}{}", self.last_checkpoint);
                    let copies = self.folder.join(copies);
                    Phase::Preparing(std::thread::spawn(move || {
                        CodeCheckpoint::begin(&repository, &copies)
                    }))
                }
            };
        }
        matches!(self.phase, Phase::Prepared(_))
    }
    /// The reply that was prepared does not come.
    pub fn drop_prepared(&mut self) {
        if !matches!(self.phase, Phase::Prepared(_)) {
            return;
        }
        if let Phase::Prepared(Some(code)) = std::mem::take(&mut self.phase) {
            delete_copies(&code);
            self.save();
        }
    }
    pub fn begin_reply(&mut self, commands: &mut EditorCommands) {
        let code = match std::mem::take(&mut self.phase) {
            Phase::Prepared(code) => code,
            _ => None,
        };
        let group = commands.begin_undo_group(&chat_source(), Vec::new());
        self.phase = Phase::Open { group, code };
    }
    pub fn end_reply(&mut self, commands: &mut EditorCommands) {
        commands.end_undo_group(&chat_source());
        match std::mem::take(&mut self.phase) {
            Phase::Open {
                group,
                code: Some(code),
            } => {
                self.phase = Phase::Ending {
                    group: Some(group),
                    work: finish(code),
                };
            }
            Phase::Open { group, code: None } => self.add_reply(commands, Some(group), None),
            other => self.phase = other,
        }
    }
    pub fn is_reply_open(&self) -> bool {
        matches!(self.phase, Phase::Open { .. })
    }
    /// Git works on the other thread.
    pub fn is_working(&self) -> bool {
        matches!(self.phase, Phase::Preparing(_) | Phase::Ending { .. })
    }

    fn add_reply(
        &mut self,
        commands: &EditorCommands,
        world_edits: Option<u64>,
        code: Option<CodeCheckpoint>,
    ) {
        let unchanged = code.as_ref().filter(|code| !code.has_changes());
        unchanged.inspect(|code| delete_copies(code));
        let reply = Reply {
            world_edits,
            code: code.filter(CodeCheckpoint::has_changes),
        };
        self.has_last_changed_nothing = !reply.has_changes(commands);
        if !self.has_last_changed_nothing {
            self.replies.push(reply);
        }
        if self.replies.len() > MAX_REPLIES {
            let oldest = self.replies.remove(0);
            oldest.code.iter().for_each(delete_copies);
        }
        self.save();
    }

    fn save(&self) {
        if self.repository.is_none() {
            return;
        }
        let mut checkpoints: Vec<_> = self
            .replies
            .iter()
            .filter_map(|reply| reply.code.clone())
            .collect();
        if let Phase::Prepared(code) | Phase::Open { code, .. } = &self.phase {
            checkpoints.extend(code.clone());
        }
        if let Err(error) = write_checkpoints(&self.folder, &checkpoints) {
            warn!("AI chat: {error}");
        }
    }

    /// The newest reply with anything left to undo.
    fn find_next(&self, commands: &EditorCommands) -> Option<&Reply> {
        let mut replies = self.replies.iter().rev();
        replies.find(|reply| reply.has_changes(commands))
    }
    pub fn can_undo(&self, commands: &EditorCommands) -> bool {
        let next = self.find_next(commands);
        !self.is_working() && next.is_some_and(|next| !next.is_under_newer_edit(commands))
    }
    /// The files that the next undo changes.
    pub fn list_files(&self, cx: &EditorContext) -> Vec<String> {
        let code = self
            .find_next(cx.commands)
            .and_then(|next| next.code.as_ref());
        let Some(code) = code.filter(|code| self.can_undo(cx.commands) && !code.made_commit())
        else {
            return Vec::new();
        };
        let files = code.changed().iter();
        files
            .map(|file| match file.before {
                FileBefore::Missing => cx.text_with(
                    "editor.dialog.undo_reply_deletes",
                    [("path", file.path.as_str().into())],
                ),
                _ => file.path.clone(),
            })
            .collect()
    }

    /// What the next undo takes back, or why it does not.
    pub fn describe(&self, cx: &EditorContext) -> String {
        let Some(next) = self.find_next(cx.commands) else {
            return cx.text("editor.chat.undo_nothing");
        };
        if next.is_under_newer_edit(cx.commands) {
            return cx.text("editor.chat.undo_newer_edits");
        }
        let (mut entities, mut tunings, mut effects) = (0, 0, 0);
        let mut has_materials = false;
        for step in cx.commands.undo_stack().steps() {
            if Some(step.group()) == next.world_edits {
                let step = step.summarize(cx.runtime());
                entities += step.entities;
                tunings += step.tunings;
                effects += step.particle_effects;
                has_materials |= step.materials > 0;
            }
        }
        let count_text =
            |count: usize, key| (count > 0).then(|| cx.text_with(key, [("count", count.into())]));
        let files = next.code.as_ref().map(|code| {
            if code.made_commit() {
                cx.text("editor.chat.undo_files_committed")
            } else {
                let count = [("count", code.changed().len().into())];
                cx.text_with("editor.chat.undo_files", count)
            }
        });
        let changes = [
            count_text(entities, "editor.chat.undo_entities"),
            count_text(tunings, "editor.chat.undo_tuning"),
            has_materials.then(|| cx.text("editor.chat.undo_materials")),
            count_text(effects, "editor.chat.undo_effects"),
            files,
        ];
        let changes: Vec<_> = changes.into_iter().flatten().collect();
        let title = cx.text(if self.has_last_changed_nothing {
            "editor.chat.undo_earlier"
        } else {
            "editor.chat.undo_last"
        });
        let mut text = format!("{title} {}", changes.join(", "));
        if next.code.is_some() {
            text += "\n";
            text += &cx.text("editor.chat.undo_not_local");
        }
        text
    }

    pub fn undo(&mut self, cx: &mut EditorContext) -> UndoneReply {
        let mut undone = UndoneReply::default();
        let mut replies = self.replies.iter_mut().rev();
        let Some(next) = replies.find(|reply| reply.has_changes(cx.commands)) else {
            return undone;
        };
        let mut done = Vec::new();
        next.take_back_world_edits(cx.commands, &mut done, &mut undone.problems);
        if let Some(code) = next.code.take() {
            let files = code.undo();
            let tell = |key, path: String| cx.text_with(key, [("path", path.into())]);
            let restored = files.restored.into_iter();
            done.extend(restored.map(|path| tell("editor.chat.file_restored", path)));
            let skipped = files.skipped.into_iter();
            let skipped = skipped.map(|path| tell("editor.chat.file_changed_again", path));
            undone.problems.extend(skipped);
            undone.problems.extend(files.problems);
            undone.needs_rebuild = files.needs_rebuild;
            delete_copies(&code);
            self.save();
        }
        undone.summary = if done.is_empty() {
            cx.text("editor.chat.nothing_undone")
        } else {
            done.join("; ")
        };
        undone
    }
}
