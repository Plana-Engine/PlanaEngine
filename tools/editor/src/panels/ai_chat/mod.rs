//! The AI Chat page: a conversation with an AI agent that works on this engine.

mod agents;
mod attachments;
mod dialogs;
mod folder;
mod instructions;
mod reply_undo;
mod rows;
mod toolbar;

use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::{Duration, Instant};

use log::warn;
use plana_agent::HeldEngine;
use plana_agent::ai_chat::ChatSession;
use plana_agent::ai_chat::agents::AiAgent;
use plana_agent::ai_chat::attachments::PersonMessage;
use plana_agent::ai_chat::entries::EntryKind;
use plana_agent::ai_chat::installer::{AgentInstaller, AgentSource, Internet};
use plana_agent::ai_chat::reload_notice::ReloadNotice;
use plana_agent::ai_chat::restart::crash_message;
use plana_agent::ai_chat::session::{NoticeOrder, is_agent_command};
use plana_agent::editor_commands::RebuildRestart;
use plana_agent::server::AgentServer;
use plana_core::string_id::StringId;
use plana_core::ui_control::{UiControlValue, UiTextEdit};
use plana_platform::crash::find_crash_report;
use plana_platform::disk::path_text;
use plana_platform::file_system::ai_agents_folder;
use plana_platform::process::executable_folder;
use plana_ui::resources::UiRequestedAction;
use plana_world::{Reflect, Resource};

use crate::context::EditorContext;
use crate::kept_edits::{self, LastRun};
use crate::panel::{Panel, PanelAction};
use crate::play::PlayState;
use crate::rebuild::{self, Restarted};
use crate::shell::Shell;

use attachments::pick_files;
use dialogs::UndoReply;
use folder::{keep_text, take_kept_text};
use instructions::describe_editor;
use rows::{Row, Rows};

pub use attachments::EditorChatFile;
pub use folder::ChatFolder;
pub use reply_undo::{CHAT_SESSION, ReplyUndo, UndoneReply};
pub use rows::{EditorChatItem, SHOWN_ROWS};

pub(crate) const CHAT_ROWS: &str = "chat_rows";
const PAGE: &str = "page_ai_chat";
const INPUT_FIELD: &str = "chat_input";

/// What the AI Chat page shows
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct EditorChat {
    pub agent: String,
    pub show_agent: bool,
    pub mode: String,
    pub show_mode: bool,
    /// String key
    #[field(default = StringId::new("editor.chat.not_connected"))]
    pub status: StringId,
    /// The {text} of the status
    pub status_text: String,
    #[field(default = StringId::new("editor_question"))]
    pub status_style: StringId,
    #[field(default = StringId::new("editor_icon_muted"))]
    pub status_icon_style: StringId,
    /// The ring that turns while the person waits for the AI
    pub show_working: bool,
    /// String key of the button that stops or connects
    #[field(default = StringId::new("editor.chat.connect"))]
    pub button: StringId,
    /// String key
    #[field(default = StringId::new("editor.chat.connect_tip"))]
    pub button_tip: StringId,
    pub button_disabled: bool,
    #[field(default = true)]
    pub undo_disabled: bool,
    pub undo_tip: String,
    pub show_context: bool,
    /// How full the agent's memory of the conversation is
    pub context_percent: u64,
    pub show_log: bool,
    /// Since the agent was last told of the log
    pub log_errors: u64,
    pub log_warnings: u64,
    #[field(default = StringId::new("editor_question"))]
    pub log_style: StringId,
    pub rows: Vec<EditorChatItem>,
    /// That go with the next message
    pub files: Vec<EditorChatFile>,
}

pub struct ChatOptions {
    /// Other Editors that run take numbered copies of it.
    pub folder: PathBuf,
    /// Holds the agents that the chat downloads and which one was picked last, for every engine of this person.
    pub agents_folder: PathBuf,
    pub agent_source: Arc<dyn AgentSource>,
    /// `None` for an installed engine, which has no code to change.
    pub repository: Option<PathBuf>,
    pub connects_at_start: bool,
    /// In the folder of the chat, or else a crash loses the unsaved edits.
    pub keeps_edits: bool,
}

/// The Editor whose place this one takes.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct RunBefore {
    /// Its process, when it crashed: its edits come back without a question.
    pub crashed_process: Option<u32>,
    /// It did not end by itself after a build.
    pub had_to_be_stopped: bool,
}

impl ChatOptions {
    /// Beside this program, which connects as soon as it runs.
    pub fn of_this_program() -> Self {
        let program = executable_folder();
        Self {
            folder: program.join("ai_chat"),
            agents_folder: ai_agents_folder().unwrap_or_else(|| program.join("ai_agents")),
            agent_source: Arc::new(Internet),
            repository: find_repository(&program),
            connects_at_start: true,
            keeps_edits: true,
        }
    }
}

fn find_repository(inside: &Path) -> Option<PathBuf> {
    let is_repository =
        |folder: &&Path| folder.join("AGENTS.md").is_file() && folder.join("Cargo.toml").is_file();
    inside
        .ancestors()
        .find(is_repository)
        .map(Path::to_path_buf)
}

/// What the chat works with outside the engine.
struct Place {
    folder: ChatFolder,
    /// Which agent was picked last.
    picked_agent_file: PathBuf,
    repository: Option<PathBuf>,
    installer: AgentInstaller,
    connects_at_start: bool,
    keeps_edits: bool,
}

#[derive(Default)]
pub struct AiChat {
    /// `None` leaves the page empty.
    place: Option<Place>,
    chat: ChatSession,
    undo: ReplyUndo,
    rows: Rows,
    server: Option<AgentServer>,
    /// Agents outside the Editor look for an engine that no chat works on.
    held_engine: Option<HeldEngine>,

    agents: Vec<AiAgent>,
    selected_agent: usize,
    session_id: Option<String>,
    picked_mode_id: Option<String>,
    wants_to_connect: bool,
    /// The entry that asks which agent to use, until it is answered.
    agent_question: Option<usize>,
    /// The entry that shows how far the download of the selected agent is.
    download_note: Option<usize>,

    /// Goes to the agent with the next message.
    untold: String,
    log_seen_until: u64,
    reload_notice: ReloadNotice,
    last_reply_end: Option<Instant>,

    /// What the agent reads first: how the restart or the crash of the last run went.
    news_of_start: Option<String>,
    /// Sent by the person in the last run, and not given to the agent.
    kept_messages: Vec<PersonMessage>,
    /// What was typed in the last run and not sent.
    kept_draft: String,
    /// Goes with the next message.
    attached: Vec<PathBuf>,
    /// The sent message that the input field shows again, and what was typed there before.
    recalled_message: Option<usize>,
    typed_before_recall: String,
    focuses_input: bool,

    /// Of `ChatSession::answer_count`: a short answer begins and ends within one frame.
    ended_answers: u64,
    was_asking: bool,
    was_playing: bool,
    has_new_reply: bool,
    scrolls_to_end: bool,
}

impl AiChat {
    pub(crate) fn open(
        &mut self,
        cx: &mut EditorContext,
        options: ChatOptions,
        run_before: RunBefore,
    ) {
        let folder = ChatFolder::claim(&options.folder);
        self.undo = ReplyUndo::new(options.repository.clone(), folder.undo_folder());
        let restarted = rebuild::come_back(cx.runtime_mut(), &folder, run_before.had_to_be_stopped);
        let continues = run_before.crashed_process.is_some()
            || restarted.as_ref().map_or(true, Option::is_some);
        if continues {
            self.undo.continue_saved();
            self.untold = take_kept_text(&folder.untold_file());
            self.kept_draft = take_kept_text(&folder.draft_file());
            self.attach(take_kept_text(&folder.draft_files_file()).lines());
        } else {
            self.undo.forget(cx.commands);
        }
        self.wants_to_connect = options.connects_at_start;
        self.place = Some(Place {
            folder,
            picked_agent_file: options.agents_folder.join("picked_agent.json"),
            repository: options.repository,
            installer: AgentInstaller::new(options.agents_folder, options.agent_source),
            connects_at_start: options.connects_at_start,
            keeps_edits: options.keeps_edits,
        });
        if !continues {
            self.delete_pasted();
        }
        self.read_agents();
        self.read_saved_chat(continues);

        if let Some(place) = self.place.as_ref().filter(|place| place.keeps_edits) {
            let last_run = match &restarted {
                Ok(Some(restarted)) if restarted.went_on() => LastRun::GoesOn,
                _ if run_before.crashed_process.is_some() => LastRun::Crashed,
                _ => LastRun::Ended,
            };
            kept_edits::open(cx, &place.folder, last_run);
        }
        match restarted {
            Ok(Some(Restarted { note, came_back })) => {
                self.news_of_start = Some(note.message(&came_back));
                self.kept_messages = note.person_messages;
            }
            Ok(None) => {}
            Err(error) => warn!("AI chat: how the restart went is not known: {error}"),
        }
        if let Some(process) = run_before.crashed_process {
            self.news_of_start = Some(crash_message(find_crash_report(process).as_deref()));
        }
        cx.commands.take_rebuild_restarts(true);
    }
    /// Once the Editor has brought the unsaved edits back.
    fn send_news_of_start(&mut self, cx: &mut EditorContext) {
        let Some(news) = self.news_of_start.take() else {
            return;
        };
        self.ensure_runs(cx);
        let context = self.make_context(cx);
        let order = NoticeOrder::AfterWaitingMessages;
        self.chat.send_engine_notice(&news, &context, order);
        let messages = std::mem::take(&mut self.kept_messages);
        self.chat.queue_person_messages(messages, &context);
    }

    pub(crate) fn close(&mut self, cx: &mut EditorContext) {
        cx.commands.take_rebuild_restarts(false);
        if let Some(place) = &self.place {
            place.installer.cancel();
        }
        self.chat.stop();
        self.undo.stop(cx.commands);
        self.held_engine = None;
        self.server = None;
    }

    /// `None` in an Editor without a chat.
    pub fn folder(&self) -> Option<&ChatFolder> {
        self.place.as_ref().map(|place| &place.folder)
    }
    pub(crate) fn repository(&self) -> Option<&Path> {
        self.place.as_ref()?.repository.as_deref()
    }

    /// Also while git still works through what the last reply changed.
    pub(crate) fn is_reply_open(&self) -> bool {
        self.undo.is_reply_open() || self.undo.is_working()
    }
    /// Sent by the person, and not given to the agent yet.
    pub(crate) fn waiting_person_messages(&self) -> Vec<PersonMessage> {
        let waiting = self.chat.waiting_messages();
        let of_person = waiting.filter(|message| message.from_person);
        let messages = of_person.map(|message| PersonMessage {
            text: message.text.clone(),
            files: message.files.clone(),
        });
        messages.collect()
    }
    /// What the agent is not told yet, and what is typed but not sent.
    pub fn keep_for_next_run(&self, shell: &Shell) {
        if let Some(place) = &self.place {
            keep_text(&place.folder.untold_file(), &self.untold);
            keep_text(&place.folder.draft_file(), shell.field_text(INPUT_FIELD));
            let files = self.attached.iter().map(|file| path_text(file));
            let files = files.collect::<Vec<_>>().join("\n");
            keep_text(&place.folder.draft_files_file(), &files);
        }
    }
    pub(crate) fn add_note(&mut self, kind: EntryKind, text: String) {
        self.chat.add_note(kind, text);
    }

    /// Goes to the agent with the next message.
    pub(crate) fn tell_agent(&mut self, text: &str) {
        // Every line says whose it is, so a continued conversation does not show it as the person's.
        const SPEAKER: &str = "[Plana Editor";
        for line in text.lines() {
            if !self.untold.is_empty() {
                self.untold.push('\n');
            }
            if !line.starts_with(SPEAKER) {
                self.untold.push_str(SPEAKER);
                self.untold.push_str("] ");
            }
            self.untold.push_str(line);
        }
    }
    /// Wakes the agent, before it gets the messages that wait.
    pub fn send_as_engine(&mut self, cx: &mut EditorContext, text: &str) {
        self.ensure_runs(cx);
        let context = self.make_context(cx);
        let order = NoticeOrder::BeforeWaitingMessages;
        self.chat.send_engine_notice(text, &context, order);
    }

    /// The chat says why when it could not start.
    fn ensure_runs(&mut self, cx: &mut EditorContext) -> bool {
        if !self.chat.is_running() {
            self.start_chat(cx);
        }
        self.chat.is_running()
    }

    /// The [Plana Editor] lines before a message.
    fn make_context(&mut self, cx: &EditorContext) -> String {
        let mut context = describe_editor(cx);
        let (errors, warnings) = self.count_new_problems(cx);
        if errors + warnings > 0 {
            context += &format!(
                "\n[Plana Editor] log: {errors} new errors, {warnings} new warnings (log_read after_sequence={})",
                self.log_seen_until
            );
        }
        self.log_seen_until = cx.commands.history().last_sequence();
        if cx.commands.kept_edits().leftover().is_some() {
            context += "\n[Plana Editor] unsaved edits from before a crash wait for the person's answer (Restore in \
                        the dialog, or scene_recover); edits made before that are not kept";
        }
        if !self.untold.is_empty() {
            context.push('\n');
            context += &std::mem::take(&mut self.untold);
        }
        context
    }
    fn count_new_problems(&self, cx: &EditorContext) -> (usize, usize) {
        let history = cx.commands.history();
        let count = |level| history.count_after(self.log_seen_until, level);
        (count(log::Level::Error), count(log::Level::Warn))
    }

    /// Returns false when no agent could start.
    fn send_input(&mut self, cx: &mut EditorContext, typed: &str) -> bool {
        let text = typed.trim();
        if text.is_empty() && self.attached.is_empty() {
            return true;
        }
        if !self.ensure_runs(cx) {
            return false;
        }
        let context = if is_agent_command(text) {
            String::new()
        } else {
            self.make_context(cx)
        };
        let message = PersonMessage {
            text: text.to_owned(),
            files: std::mem::take(&mut self.attached),
        };
        self.chat.send(message, &context);
        self.scrolls_to_end = true;
        self.reload_notice.note_person_message();
        true
    }

    /// The message that was sent before or after the one in the input field, as in a terminal.
    fn recall_message(&mut self, cx: &mut EditorContext, goes_back: bool, typed: &str) {
        let entries = self.chat.entries().iter();
        let sent = entries.filter(|entry| entry.kind == EntryKind::User);
        let mut sent: Vec<_> = sent.map(|entry| entry.text.clone()).collect();
        let waiting = self.waiting_person_messages().into_iter();
        sent.extend(waiting.map(|message| message.text));
        // Of files alone.
        sent.retain(|text| !text.is_empty());

        let from = self
            .recalled_message
            .map_or(sent.len(), |place| place.min(sent.len()));
        let to = if goes_back {
            from.checked_sub(1)
        } else {
            Some(from + 1).filter(|&to| to <= sent.len())
        };
        let Some(to) = to else {
            return;
        };
        if self.recalled_message.is_none() {
            typed.clone_into(&mut self.typed_before_recall);
        }
        self.recalled_message = (to < sent.len()).then_some(to);
        let text = sent.get(to).unwrap_or(&self.typed_before_recall);
        cx.shell.edit_text(INPUT_FIELD, Some(text.clone()));
    }

    /// Something would be lost with the conversation.
    fn has_conversation(&self, cx: &EditorContext) -> bool {
        let mut entries = self.chat.entries().iter();
        self.is_busy(cx)
            || self.undo.can_undo(cx.commands)
            || entries.any(|entry| entry.kind == EntryKind::User)
    }
    fn is_busy(&self, cx: &EditorContext) -> bool {
        self.chat.is_busy() || cx.rebuild.is_pending()
    }

    fn start_new_chat(&mut self, cx: &mut EditorContext, agent: Option<&str>) {
        let Some(place) = &self.place else {
            return;
        };
        self.wants_to_connect = place.connects_at_start && agent.is_none();
        self.cancel_rebuild(cx);
        self.stop_download(cx);
        self.agent_question = None;
        self.chat.stop();
        self.chat.clear();
        self.undo.forget(cx.commands);
        self.delete_pasted();
        self.untold.clear();
        self.read_agents();
        self.select_agent(agent);
        self.rows = Rows::default();
        self.recalled_message = None;
        self.has_new_reply = false;
        self.last_reply_end = None;
        self.ended_answers = self.chat.answer_count();
        self.focuses_input = true;
        if agent.is_some() {
            self.connect_or_download(cx);
        }
    }

    fn cancel_rebuild(&mut self, cx: &mut EditorContext) {
        if cx.rebuild.is_pending() {
            cx.rebuild.cancel();
            self.add_note(EntryKind::Status, cx.text("editor.chat.rebuild_stopped"));
            self.tell_agent(
                "rebuild: the person stopped it, so the game still runs the code from before",
            );
        }
    }

    /// Asks again when `files`, which the person saw, are no longer those that change.
    fn undo_reply(&mut self, cx: &mut EditorContext, files: &[String]) {
        if !self.undo.can_undo(cx.commands) || self.chat.is_busy() {
            return;
        }
        let changing = self.undo.list_files(cx);
        if changing != files {
            cx.open_dialog(UndoReply { files: changing });
            return;
        }
        let undone = self.undo.undo(cx);
        let summary = [("summary", undone.summary.as_str().into())];
        let text = cx.text_with("editor.chat.undone", summary);
        self.add_note(EntryKind::Status, text);
        self.tell_agent(&format!(
            "undo: the person undid your previous reply ({})",
            undone.summary
        ));
        for problem in undone.problems {
            self.tell_agent(&format!("undo problem: {problem}"));
            self.add_note(EntryKind::Error, problem);
        }
        if undone.needs_rebuild {
            cx.rebuild.request(RebuildRestart::GoOn);
            self.add_note(EntryKind::Status, cx.text("editor.chat.rebuild_after_undo"));
        }
    }

    /// Shows a person who looks elsewhere that a reply ended or a question waits.
    fn update_attention(&mut self, cx: &mut EditorContext, is_shown: bool) {
        let begun = self.chat.answer_count();
        let has_ended = !self.chat.is_answering() && begun != self.ended_answers;
        let is_asking = self.chat.is_waiting_for_permission();
        let begins_to_ask = !std::mem::replace(&mut self.was_asking, is_asking) && is_asking;
        if has_ended {
            self.ended_answers = begun;
            self.last_reply_end = Some(Instant::now());
        }
        self.scrolls_to_end |= begins_to_ask;
        self.has_new_reply = !is_shown && (self.has_new_reply || has_ended);
        let window = cx.runtime_mut().platform();
        if (has_ended || begins_to_ask) && !window.has_window_focus() {
            window.flash_window();
        }
    }
    fn say_that_ai_plays(&mut self, cx: &mut EditorContext) {
        let is_playing = cx.play_state() == PlayState::Playing;
        let begins = !std::mem::replace(&mut self.was_playing, is_playing) && is_playing;
        if begins && !cx.desk.person_plays && self.chat.is_answering() {
            cx.say("editor.status.ai_plays");
        }
    }

    fn update_input_field(&mut self, cx: &mut EditorContext) {
        let draft = std::mem::take(&mut self.kept_draft);
        let mut lines = vec![draft];
        for message in self.chat.take_unsent_messages() {
            lines.push(message.text);
            self.attach(message.files);
        }
        for line in lines.iter().filter(|line| !line.is_empty()) {
            cx.shell.add_field_line(INPUT_FIELD, line);
        }
        if self.place.is_some() {
            self.take_given_files(cx);
        }
    }

    fn send_reload_notice(&mut self, cx: &mut EditorContext) {
        /// The agent is woken only for what it probably changed itself. A person who edits a file finishes it in
        /// peace.
        const OWN_CHANGE_TIME: Duration = Duration::from_secs(30);
        let is_idle = self.chat.is_running() && !self.chat.is_busy();
        let now = Instant::now();
        let problems = cx.runtime().file_problems();
        let Some(notice) = self.reload_notice.update(problems, is_idle, now) else {
            return;
        };
        let last_end = self.last_reply_end;
        if last_end.is_some_and(|end| now.duration_since(end) < OWN_CHANGE_TIME) {
            let context = self.make_context(cx);
            let order = NoticeOrder::AfterWaitingMessages;
            self.chat.send_engine_notice(&notice, &context, order);
        } else {
            self.tell_agent(&notice);
        }
    }

    /// A message goes out once the undo has kept the state before its reply, and no new code comes in between.
    fn update_replies(&mut self, cx: &mut EditorContext) {
        self.undo.update(cx.commands);
        if self.undo.is_reply_open() && !self.chat.is_answering() {
            self.undo.end_reply(cx.commands);
        }
        if !self.chat.has_held_message() || cx.rebuild.is_pending() {
            self.undo.drop_prepared();
        } else if self.undo.prepare() {
            self.undo.begin_reply(cx.commands);
            self.chat.send_held_message();
        }
    }

    fn connect_if_wanted(&mut self, cx: &mut EditorContext) {
        if std::mem::take(&mut self.wants_to_connect) && !self.chat.is_running() {
            self.start_chat(cx);
        }
    }

    /// Whether the conversation shows its end after this frame.
    pub(crate) fn take_follows_end(&mut self, shell: &Shell) -> bool {
        let was_toggled = self.rows.take_was_toggled();
        std::mem::take(&mut self.scrolls_to_end)
            || (!was_toggled && shell.is_scrolled_to_end(CHAT_ROWS))
    }

    fn press_button(&mut self, cx: &mut EditorContext, _: &UiRequestedAction) {
        let stops_reply =
            self.chat.is_answering() || (self.chat.is_busy() && !cx.rebuild.is_pending());
        if self.is_downloading() {
            self.stop_download(cx);
        } else if self.is_waiting_for_sign_in() {
            self.chat.stop();
        } else if self.chat.is_opening() {
            self.chat.interrupt();
            self.chat.stop();
            let text = cx.text("editor.chat.connecting_stopped");
            self.add_note(EntryKind::Status, text);
        } else if stops_reply || cx.rebuild.is_pending() {
            self.cancel_rebuild(cx);
            if stops_reply {
                self.chat.interrupt();
                cx.commands.stop_running_command();
            }
        } else {
            self.connect_or_download(cx);
        }
    }

    fn type_input(&mut self, cx: &mut EditorContext, asked: &UiRequestedAction) {
        let UiControlValue::TextEdit(edit) = asked.value else {
            return;
        };
        match edit {
            UiTextEdit::Above => self.recall_message(cx, true, &asked.text),
            UiTextEdit::Below => self.recall_message(cx, false, &asked.text),
            UiTextEdit::Submitted => {
                self.recalled_message = None;
                if !self.send_input(cx, &asked.text) {
                    cx.shell.edit_text(INPUT_FIELD, Some(asked.text.clone()));
                }
            }
            UiTextEdit::PastedNoText => self.paste_files(cx),
            UiTextEdit::Typed | UiTextEdit::Left => {}
        }
    }

    fn toggle_row(&mut self, _: &mut EditorContext, asked: &UiRequestedAction) {
        if let Some(row) = asked.item().and_then(|row| self.rows.get(row)) {
            self.rows.toggle(row);
        }
    }
    fn pick_answer(&mut self, cx: &mut EditorContext, asked: &UiRequestedAction) {
        let row = asked.item().and_then(|row| self.rows.get(row));
        if let Some(Row::Choice { entry, choice }) = row {
            self.answer(cx, entry, choice);
        }
    }

    fn ask_for_undo(&mut self, cx: &mut EditorContext, _: &UiRequestedAction) {
        let files = self.undo.list_files(cx);
        if files.is_empty() {
            self.undo_reply(cx, &files);
        } else {
            cx.open_dialog(UndoReply { files });
        }
    }
}

impl Panel for AiChat {
    const SCREEN: &'static str = "engine://editor/ui/panels/ai_chat.ui.json";
    const PARENT: &'static str = "tools";
    type View = EditorChat;
    const ACTIONS: &'static [(&'static str, PanelAction<Self>)] = &[
        ("editor.chat_agent", |chat, cx, _| chat.ask_for_agent(cx)),
        ("editor.chat_attach", |_, cx, _| pick_files(cx)),
        ("editor.chat_button", Self::press_button),
        ("editor.chat_choice", Self::pick_answer),
        ("editor.chat_detach", Self::detach),
        ("editor.chat_input", Self::type_input),
        ("editor.chat_log", |_, cx, _| {
            cx.shell.select_page("page_output_log");
        }),
        ("editor.chat_mode", |chat, cx, _| chat.ask_for_mode(cx)),
        ("editor.chat_new", |chat, cx, _| {
            chat.ask_for_new_chat(cx, None);
        }),
        ("editor.chat_toggle", Self::toggle_row),
        ("editor.chat_undo", Self::ask_for_undo),
    ];

    fn update(&mut self, cx: &mut EditorContext) {
        let is_shown = cx.shell.find_node(PAGE).is_some();
        self.chat.poll();
        self.update_attention(cx, is_shown);
        self.say_that_ai_plays(cx);
        self.update_input_field(cx);
        self.save_new_session_id();
        self.send_news_of_start(cx);
        self.send_reload_notice(cx);
        if let Some(news) = cx.rebuild.take_news() {
            self.send_as_engine(cx, &news);
        }
        self.update_replies(cx);
        self.connect_if_wanted(cx);
        self.update_download(cx);
        if !self.chat.is_running() {
            self.held_engine = None;
        } else if self.held_engine.is_none() {
            self.held_engine = cx.commands.claim().take();
        }
        cx.desk.ai_works = self.is_busy(cx);

        self.update_toolbar(cx);
        if is_shown {
            self.show_attached(cx);
            if let Some(rows) = self.rows.update(cx, &self.chat) {
                cx.shell.view::<EditorChat>().rows = rows;
            }
            if std::mem::take(&mut self.focuses_input) {
                cx.shell.edit_text(INPUT_FIELD, None);
            }
        }
    }
}
