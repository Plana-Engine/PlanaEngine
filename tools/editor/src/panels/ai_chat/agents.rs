//! Which agent the chat talks to, and how it comes to run.

use log::{error, info};
use plana_agent::ai_chat::ChatConfig;
use plana_agent::ai_chat::agents::{AgentProgram, AiAgent, builtin_agents, load_agents};
use plana_agent::ai_chat::entries::{Choice, EntryKind};
use plana_agent::ai_chat::session::McpServer;
use plana_agent::server::{AgentServer, AgentServerConfig};
use plana_core::error::ErrorCode;
use plana_platform::disk::path_text;
use plana_platform::process::executable_folder;

use super::folder::{SavedChat, read_picked_agent, write_picked_agent};
use super::instructions::{INSTALLED_ENGINE, INSTRUCTIONS, OUTSIDE_GAME};
use super::{AiChat, CHAT_SESSION};
use crate::context::EditorContext;

impl AiChat {
    pub(super) fn agent(&self) -> Option<&AiAgent> {
        self.agents.get(self.selected_agent)
    }
    fn find_agent(&self, id: &str) -> Option<usize> {
        self.agents.iter().position(|agent| agent.id == id)
    }

    /// With those that a person added to the file since. The selected one stays.
    pub(super) fn read_agents(&mut self) {
        let Some(place) = &self.place else {
            return;
        };
        let selected = self.agent().map(|agent| agent.id.clone());
        self.agents = load_agents(&place.folder.agents_file()).unwrap_or_else(|error| {
            self.chat.add_note(EntryKind::Error, error.message);
            builtin_agents()
        });
        let selected = selected.and_then(|id| self.find_agent(&id));
        self.selected_agent = selected.unwrap_or(0);
    }

    /// What was chosen last, and with `continues` also the conversation.
    pub(super) fn read_saved_chat(&mut self, continues: bool) {
        let Some(place) = &self.place else {
            return;
        };
        let saved = place.folder.read_chat();
        let picked = read_picked_agent(&place.picked_agent_file);
        let agent = if continues {
            saved.agent.clone().or(picked)
        } else {
            picked.or_else(|| saved.agent.clone())
        };
        let Some(selected) = agent.as_deref().and_then(|id| self.find_agent(id)) else {
            return;
        };
        self.selected_agent = selected;
        if agent == saved.agent {
            self.session_id = saved.session.filter(|_| continues);
            self.picked_mode_id = saved.mode;
        }
    }
    fn write_saved_chat(&self) {
        let Some((place, agent)) = self.place.as_ref().zip(self.agent()) else {
            return;
        };
        place.folder.write_chat(&SavedChat {
            agent: Some(agent.id.clone()),
            session: self.session_id.clone(),
            mode: self.picked_mode_id.clone(),
        });
    }
    pub(super) fn save_new_session_id(&mut self) {
        // A chat that ended may have been another agent's.
        if self.chat.is_running() && self.chat.session_id() != self.session_id.as_deref() {
            self.session_id = self.chat.session_id().map(str::to_owned);
            self.write_saved_chat();
        }
    }

    /// The next conversation is a new one.
    pub(super) fn select_agent(&mut self, id: Option<&str>) {
        let agent = id.and_then(|id| self.find_agent(id));
        let agent = agent.unwrap_or(self.selected_agent);
        if agent != self.selected_agent {
            // Every agent has modes of its own.
            self.picked_mode_id = None;
        }
        self.selected_agent = agent;
        self.session_id = None;
        self.write_saved_chat();
        if let Some((place, agent)) = self.place.as_ref().zip(self.agent()) {
            write_picked_agent(&place.picked_agent_file, &agent.id);
        }
    }
    /// Kept for new chats and the next start.
    pub(super) fn pick_mode(&mut self, id: String) {
        self.chat.set_mode(&id);
        self.picked_mode_id = Some(id);
        self.write_saved_chat();
    }

    pub(super) fn find_program(&self, agent: &AiAgent) -> Option<AgentProgram> {
        agent.find_on_path().or_else(|| {
            let registry_id = agent.registry_id.as_ref()?;
            self.place.as_ref()?.installer.find_installed(registry_id)
        })
    }

    /// Starts the selected agent, or asks which one the person wants when its program is not on this computer.
    pub(super) fn start_chat(&mut self, cx: &mut EditorContext) {
        let Some(agent) = self.agent().cloned() else {
            return;
        };
        if self.is_downloading() {
            return;
        }
        let Some(program) = self.find_program(&agent) else {
            if agent.registry_id.is_some() {
                self.ask_which_agent(cx);
            } else {
                let hint = agent.setup_hint.unwrap_or_default();
                let values = [("name", agent.display_name.into()), ("hint", hint.into())];
                let text = cx.text_with("editor.chat.agent_not_found", values);
                self.chat.add_note(EntryKind::Error, text);
            }
            return;
        };
        let Some(engine) = self.open_server(cx) else {
            return;
        };

        let mut instructions = INSTRUCTIONS.to_owned();
        let repository = self.repository();
        if repository.is_none() {
            instructions += INSTALLED_ENGINE;
        } else if repository.is_some_and(|folder| !executable_folder().starts_with(folder)) {
            let program = std::env::current_exe().unwrap_or_default();
            instructions += &OUTSIDE_GAME.replace("{program}", &path_text(&program));
        }
        let working_folder = repository.map_or_else(executable_folder, Into::into);
        info!(
            "The AI chat starts with {} in '{}', at {}",
            agent.display_name,
            path_text(&working_folder),
            engine.url
        );
        let started = self.chat.start(ChatConfig {
            agent,
            program,
            working_folder,
            mcp_servers: vec![engine],
            resume_session_id: self.session_id.clone(),
            picked_mode_id: self.picked_mode_id.clone(),
            instructions,
        });
        if let Err(error) = started {
            error!("AI chat: {error}");
            return;
        }
        // Each one goes out once the undo has kept the state before it.
        self.chat.hold_waiting_messages(true);
        let mut place = self.place.iter();
        let is_beside_another = place.any(|place| !place.folder.is_of_first_editor());
        if is_beside_another && self.session_id.is_none() {
            let text = cx.text("editor.chat.own_conversation");
            self.chat.add_note(EntryKind::Status, text);
        }
    }

    fn open_server(&mut self, cx: &mut EditorContext) -> Option<McpServer> {
        if self.server.is_none() {
            // An agent outside the chat that came in here would be taken for the chat's.
            let config = AgentServerConfig {
                for_session: Some(CHAT_SESSION.to_owned()),
                ..AgentServerConfig::default()
            };
            match AgentServer::start(cx.commands, config) {
                Ok(server) => self.server = Some(server),
                Err(error) => {
                    let reason = [("reason", error.message.into())];
                    let text = cx.text_with("editor.chat.server_failed", reason);
                    self.chat.add_note(EntryKind::Error, text);
                }
            }
        }
        let server = self.server.as_ref()?;
        Some(McpServer::of_engine(server.port(), server.token()))
    }

    pub(super) fn ask_which_agent(&mut self, cx: &EditorContext) {
        if self.agent_question.is_some() {
            return;
        }
        let choices = self.agents.iter().map(|agent| Choice {
            id: agent.id.clone(),
            name: agent.display_name.clone(),
        });
        let question = cx.text("editor.chat.which_agent");
        self.agent_question = Some(self.chat.add_question(question, choices.collect()));
    }

    /// The person asked for the selected agent, so a missing one is downloaded.
    pub(super) fn connect_or_download(&mut self, cx: &mut EditorContext) {
        let Some(agent) = self.agent().cloned() else {
            return;
        };
        if self.chat.is_running() || self.is_downloading() {
            return;
        }
        if let Some(question) = self.agent_question.take() {
            self.chat.close_question(question, &agent.display_name);
        }
        if agent.registry_id.is_none() || self.find_program(&agent).is_some() {
            self.start_chat(cx);
            return;
        }
        let name = [("name", agent.display_name.into())];
        let text = cx.text_with("editor.chat.downloading_agent", name);
        self.download_note = Some(self.chat.add_note(EntryKind::Status, text));
    }

    pub(super) fn is_downloading(&self) -> bool {
        self.download_note.is_some()
    }
    pub(super) fn stop_download(&mut self, cx: &EditorContext) {
        if let Some((note, place)) = self.download_note.take().zip(self.place.as_ref()) {
            place.installer.cancel();
            let text = cx.text("editor.chat.download_stopped");
            self.chat.change_note(note, text);
        }
    }

    pub(super) fn update_download(&mut self, cx: &mut EditorContext) {
        let Some(place) = &mut self.place else {
            return;
        };
        if place.installer.is_running() {
            if let Some(note) = self.download_note {
                let text = describe_download(cx, &place.installer.progress());
                self.chat.change_note(note, text);
            }
            return;
        }
        let ended = place.installer.take_result();
        let agent = self.agents.get(self.selected_agent);
        let Some((note, agent)) = self.download_note.zip(agent) else {
            return;
        };
        // One that was stopped ends a little later than its note, and the next one starts after it.
        let was_stopped = |error: &plana_core::error::Error| error.code == ErrorCode::Cancelled;
        let ended = ended.filter(|ended| !ended.as_ref().is_err_and(was_stopped));
        let Some(ended) = ended else {
            let id = agent.registry_id.as_deref().unwrap_or_default();
            place.installer.start(id, &agent.display_name);
            return;
        };
        self.download_note = None;
        let name = [("name", agent.display_name.as_str().into())];
        match ended {
            Ok(()) => {
                let text = cx.text_with("editor.chat.downloaded_agent", name);
                self.chat.change_note(note, text);
                self.start_chat(cx);
            }
            Err(error) => {
                let text = cx.text_with("editor.chat.download_failed", name);
                self.chat.change_note(note, text);
                let reason = [("reason", error.message.into())];
                let text = cx.text_with("editor.chat.download_retry", reason);
                self.chat.add_note(EntryKind::Error, text);
            }
        }
    }

    pub(super) fn answer(&mut self, cx: &mut EditorContext, entry: usize, choice: usize) {
        let entries = self.chat.entries();
        let choice = entries
            .get(entry)
            .and_then(|asked| asked.choices.get(choice));
        let Some(choice) = choice.map(|choice| choice.id.clone()) else {
            return;
        };
        if self.chat.answer(entry, &choice) && self.agent_question == Some(entry) {
            self.agent_question = None;
            self.select_agent(Some(&choice));
            self.connect_or_download(cx);
        }
    }
}

fn describe_download(
    cx: &EditorContext,
    progress: &plana_agent::ai_chat::installer::InstallProgress,
) -> String {
    const MEGABYTE: u64 = 1_000_000;
    let name = ("name", progress.name.as_str().into());
    match progress.total_bytes {
        None => cx.text_with("editor.chat.downloading_agent", [name]),
        Some(total) if total == progress.downloaded_bytes => {
            cx.text_with("editor.chat.unpacking_agent", [name])
        }
        Some(total) => {
            let done = progress.downloaded_bytes / MEGABYTE;
            let total = (total / MEGABYTE).max(1);
            cx.text_with(
                "editor.chat.downloading_amount",
                [name, ("done", done.into()), ("total", total.into())],
            )
        }
    }
}
