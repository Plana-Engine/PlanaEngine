//! A conversation with an AI agent that speaks the Agent Client Protocol: JSON-RPC, one message a line.

use std::collections::{BTreeMap, HashMap, VecDeque};
use std::path::PathBuf;
use std::process::Command;
use std::time::{Duration, Instant};

use log::warn;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_platform::disk::path_text;
use plana_platform::process::ChildProcess;

use super::agents::{AgentProgram, AiAgent, strings_of};
use super::attachments::{PersonMessage, describe_files, split_files};
use super::entries::{ChatEntry, Choice, EntryKind, Transcript};
use super::tool_text::{content_text, describe_error, permission_option_name};
use crate::server::MCP_PATH;

const PROTOCOL_VERSION: i32 = 1;
const SIGN_IN_REQUIRED: i32 = -32000;
const METHOD_NOT_FOUND: i32 = -32601;
const MAX_LOG_LINES: usize = 12;
const SLOW_OPENING_TIME: Duration = Duration::from_secs(60);

const CONTEXT_LINE_START: &str = "[Plana Editor";
const INSTRUCTIONS_START: &str = "[Plana Editor instructions]";
const INSTRUCTIONS_END: &str = "[Plana Editor instructions end]";
/// The rest of the message is the engine's.
const NOTICE_START: &str = "[Plana Editor notice]";

/// An MCP server that the agent reaches over HTTP.
#[derive(Clone, Debug, PartialEq)]
pub struct McpServer {
    pub name: String,
    pub url: String,
    pub bearer_token: String,
}

impl McpServer {
    /// The `AgentServer` of an engine that listens on `port`.
    pub fn of_engine(port: u16, token: &str) -> Self {
        Self {
            name: "plana".to_owned(),
            url: format!("http://127.0.0.1:{port}{MCP_PATH}"),
            bearer_token: token.to_owned(),
        }
    }
}

#[derive(Clone, Debug, Default)]
pub struct ChatConfig {
    pub agent: AiAgent,
    pub program: AgentProgram,
    pub working_folder: PathBuf,
    pub mcp_servers: Vec<McpServer>,
    /// The conversation to go on with.
    pub resume_session_id: Option<String>,
    /// Picked by the person, so it comes before the agent's preferred ones and also holds for a resumed conversation.
    pub picked_mode_id: Option<String>,
    /// Told to the agent once at the start of a conversation; may be empty.
    pub instructions: String,
}

/// How full the agent's context window is.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct ContextUse {
    pub used_tokens: u64,
    pub window_tokens: u64,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum NoticeOrder {
    AfterWaitingMessages,
    BeforeWaitingMessages,
}

/// In line behind the answer that runs.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct WaitingMessage {
    pub text: String,
    pub files: Vec<PathBuf>,
    /// Otherwise the engine's notice.
    pub from_person: bool,
}

/// Joins the conversation when it goes out, so it never splits the answer before it.
struct Turn {
    /// What the agent gets.
    prompt: String,
    message: WaitingMessage,
}

/// A command of the agent itself, such as /compact: it goes out exactly as typed, without a context header.
pub fn is_agent_command(text: &str) -> bool {
    let first = text.split([' ', '\n']).next().unwrap_or_default();
    let name = first.strip_prefix('/');
    name.is_some_and(|name| !name.is_empty() && !name.contains('/'))
}

/// What a person sent, of a message as the agent got it: nothing of a notice.
pub fn read_person_message(message: &str) -> PersonMessage {
    let mut sent = split_files(message);
    sent.text = strip_context_lines(&sent.text).to_owned();
    sent
}

fn strip_context_lines(text: &str) -> &str {
    let mut text = text;
    if text.starts_with(INSTRUCTIONS_START)
        && let Some(end) = text.find(INSTRUCTIONS_END)
    {
        text = &text[end..];
    }
    while text.starts_with(CONTEXT_LINE_START) {
        if text.starts_with(NOTICE_START) {
            return "";
        }
        let rest = text.split_once('\n').map_or("", |(_, rest)| rest);
        text = rest.trim_start_matches(['\n', '\r']);
    }
    text
}

fn with_context(text: &str, context_header: &str) -> String {
    if context_header.is_empty() {
        text.to_owned()
    } else {
        format!("{context_header}\n\n{text}")
    }
}

#[derive(Default)]
pub struct ChatSession {
    config: ChatConfig,
    transcript: Transcript,
    agent: Option<RunningAgent>,
    session_id: Option<String>,
    agent_title: String,
    modes: Vec<Choice>,
    current_mode_id: Option<String>,
    context_use: Option<ContextUse>,
    current_step: Option<String>,
    waiting: VecDeque<Turn>,
    holds_waiting: bool,
    unsent: Vec<PersonMessage>,
    answer_count: u64,
    /// The agent's number for each open permission question, by entry.
    permission_requests: BTreeMap<usize, Json>,
    sign_in_question: Option<usize>,
}

/// The agent's process, and what holds until it ends.
struct RunningAgent {
    process: ChildProcess,
    launched_at: Instant,
    told_slow_opening: bool,
    /// Its last words that are no messages.
    log: VecDeque<String>,
    requests: HashMap<i64, Request>,
    next_request: i64,
    can: Capabilities,
    sign_in_methods: Vec<SignInMethod>,
    sign_in_program: Option<ChildProcess>,
    is_signed_out: bool,
    /// The conversation is open.
    is_ready: bool,
    /// The chat shows the conversation already, so a replay of it is not shown.
    shows_conversation: bool,
    /// Nothing was said in the open conversation yet, so the agent keeps nothing of it to continue.
    conversation_is_empty: bool,
    owes_instructions: bool,
    is_answering: bool,
    is_interrupted: bool,
}

enum Request {
    Initialize,
    Authenticate,
    NewSession,
    ContinueSession,
    Prompt,
    SetMode(String),
}

#[derive(Default)]
struct Capabilities {
    load_session: bool,
    resume_session: bool,
    system_prompt: bool,
    mcp_over_http: bool,
    take_pictures: bool,
}

#[derive(Clone)]
struct SignInMethod {
    choice: Choice,
    /// Added to the agent's own command to sign in; without them the agent does it itself when asked to.
    program_arguments: Option<Vec<String>>,
}

struct AgentError {
    code: i32,
    message: String,
}

impl RunningAgent {
    fn launch(config: &ChatConfig, shows_conversation: bool) -> Result<Self> {
        let mut agent = Self {
            process: ChildProcess::start(config.program.command(&config.working_folder))?,
            launched_at: Instant::now(),
            told_slow_opening: false,
            log: VecDeque::new(),
            requests: HashMap::new(),
            next_request: 1,
            can: Capabilities::default(),
            sign_in_methods: Vec::new(),
            sign_in_program: None,
            is_signed_out: false,
            is_ready: false,
            shows_conversation,
            conversation_is_empty: false,
            owes_instructions: false,
            is_answering: false,
            is_interrupted: false,
        };
        let capabilities = json_object! {
            "fs": json_object! {"readTextFile": false, "writeTextFile": false},
            "terminal": false,
            "auth": json_object! {"terminal": true},
        };
        let client = json_object! {
            "name": "plana-editor",
            "title": "Plana Engine Editor",
            "version": "1",
        };
        let params = json_object! {
            "protocolVersion": PROTOCOL_VERSION,
            "clientCapabilities": capabilities,
            "clientInfo": client,
        };
        agent.request("initialize", params, Request::Initialize);
        Ok(agent)
    }

    fn write(&mut self, mut message: Json) {
        message.set("jsonrpc", "2.0");
        if let Err(error) = self.process.write_line(&message.to_compact_text()) {
            warn!("The AI agent did not take a message: {error}");
        }
    }
    fn request(&mut self, method: &str, params: Json, request: Request) {
        let id = self.next_request;
        self.next_request += 1;
        self.requests.insert(id, request);
        self.write(json_object! {"id": id, "method": method, "params": params});
    }
    fn respond(&mut self, id: Json, result: Json) {
        self.write(json_object! {"id": id, "result": result});
    }

    fn is_authenticating(&self) -> bool {
        let mut requests = self.requests.values();
        requests.any(|request| matches!(request, Request::Authenticate))
    }
    fn is_signing_in(&self) -> bool {
        self.sign_in_program.is_some() || self.is_authenticating()
    }
    fn is_opening(&self) -> bool {
        !self.is_ready && !self.is_signed_out && !self.is_signing_in()
    }
    fn takes_messages(&self) -> bool {
        self.is_ready && !self.is_signed_out
    }

    fn keep_log_line(&mut self, line: String) {
        if !line.is_empty() {
            self.log.push_back(line);
            if self.log.len() > MAX_LOG_LINES {
                self.log.pop_front();
            }
        }
    }
}

impl ChatSession {
    /// Starts the agent's program. Without an effect while it runs.
    pub fn start(&mut self, config: ChatConfig) -> Result<()> {
        if self.agent.is_some() {
            return Ok(());
        }
        let continues = config.resume_session_id.is_some();
        let shows_conversation = continues
            && !self.transcript.entries().is_empty()
            && self.session_id == config.resume_session_id;
        self.session_id.clone_from(&config.resume_session_id);
        self.config = config;
        self.launch(shows_conversation)?;
        self.holds_waiting = false;
        let mut text = format!("Starting {}", self.name());
        if continues {
            text += " to continue the conversation";
        }
        self.transcript.push(EntryKind::Status, text);
        Ok(())
    }

    /// Ends the program and forgets what waits.
    pub fn stop(&mut self) {
        self.shut_down();
        self.waiting.clear();
        self.transcript.touch();
    }

    /// What a person sends while the chat is not running goes nowhere, and the chat says so; an engine notice waits for
    /// the next start.
    pub fn send(&mut self, message: impl Into<PersonMessage>, context_header: &str) {
        if self.agent.is_some() {
            self.queue_person_messages([message], context_header);
        } else {
            self.push_error("Not sent: the AI is not running");
        }
    }

    /// Also takes what a person had sent before a restart and the AI did not get yet.
    pub fn queue_person_messages<T: Into<PersonMessage>>(
        &mut self,
        messages: impl IntoIterator<Item = T>,
        context_header: &str,
    ) {
        self.waiting.extend(messages.into_iter().map(|message| {
            let PersonMessage { text, files } = message.into();
            let prompt = if is_agent_command(&text) {
                text.clone()
            } else {
                with_context(&text, context_header)
            };
            let from_person = true;
            Turn {
                prompt,
                message: WaitingMessage {
                    text,
                    files,
                    from_person,
                },
            }
        }));
        self.transcript.touch();
        self.send_next_turn();
    }

    pub fn send_engine_notice(&mut self, notice: &str, context_header: &str, order: NoticeOrder) {
        let turn = Turn {
            prompt: with_context(&format!("{NOTICE_START} {notice}"), context_header),
            message: WaitingMessage {
                text: notice.to_owned(),
                files: Vec::new(),
                from_person: false,
            },
        };
        match order {
            NoticeOrder::AfterWaitingMessages => self.waiting.push_back(turn),
            NoticeOrder::BeforeWaitingMessages => self.waiting.push_front(turn),
        }
        self.transcript.touch();
        self.send_next_turn();
    }

    /// Returns the new entry's index.
    pub fn add_note(&mut self, kind: EntryKind, text: impl Into<String>) -> usize {
        self.transcript.push(kind, text)
    }
    pub fn change_note(&mut self, entry: usize, text: impl Into<String>) {
        self.transcript.change_text(entry, text.into());
    }
    /// Asks with buttons. The one who asks acts on the answer; `answer` only marks the entry.
    pub fn add_question(&mut self, text: impl Into<String>, choices: Vec<Choice>) -> usize {
        self.transcript.ask(text.into(), choices)
    }
    /// The question was settled another way.
    pub fn close_question(&mut self, entry: usize, answer: &str) {
        self.transcript.close(entry, answer);
    }

    /// Ends the answer that runs; the messages after it stay in line. Without one it takes back what waits.
    pub fn interrupt(&mut self) {
        let Some(agent) = &mut self.agent else {
            return;
        };
        if !agent.is_answering {
            if !self.waiting.is_empty() {
                self.give_back_waiting();
                self.push_error("Stopped: the message was not sent");
            }
            return;
        }
        if agent.is_interrupted {
            return;
        }
        agent.is_interrupted = true;
        self.cancel_permission_requests(true);
        let params = json_object! {"sessionId": self.session_id.clone().unwrap_or_default()};
        if let Some(agent) = &mut self.agent {
            agent.write(json_object! {"method": "session/cancel", "params": params});
        }
        self.transcript.push(EntryKind::Status, "Stopping...");
    }

    /// Answers a permission request or a question. False when it was answered before or has no such choice.
    pub fn answer(&mut self, entry: usize, choice_id: &str) -> bool {
        if !self.transcript.choose(entry, choice_id) {
            return false;
        }
        if self.sign_in_question == Some(entry) {
            self.sign_in_question = None;
            self.sign_in(choice_id);
        } else if let Some(id) = self.permission_requests.remove(&entry)
            && let Some(agent) = &mut self.agent
        {
            let outcome = json_object! {"outcome": "selected", "optionId": choice_id};
            agent.respond(id, json_object! {"outcome": outcome});
        }
        true
    }

    pub fn set_mode(&mut self, mode_id: &str) {
        let is_offered = self.modes.iter().any(|mode| mode.id == mode_id);
        if is_offered
            && self.current_mode_id.as_deref() != Some(mode_id)
            && self.agent.as_ref().is_some_and(|agent| agent.is_ready)
        {
            let params = json_object! {"modeId": mode_id};
            let request = Request::SetMode(mode_id.to_owned());
            self.request_in_session("session/set_mode", params, request);
        }
    }

    /// Takes in what the agent wrote since the last call.
    pub fn poll(&mut self) {
        self.poll_sign_in_program();
        self.tell_slow_opening();
        let Some(agent) = &mut self.agent else {
            return;
        };
        // Asked first: once there is a code, everything has arrived.
        let exit_code = agent.process.exit_code();
        for line in agent.process.take_error_lines() {
            agent.keep_log_line(line);
        }
        for line in agent.process.take_output_lines() {
            self.apply_line(&line);
        }
        if let Some(code) = exit_code
            && let Some(agent) = &mut self.agent
        {
            let log = Vec::from(std::mem::take(&mut agent.log)).join("\n");
            let text = format!(
                "{} exited (code {code}). Send a message to start it again.",
                self.name()
            );
            self.transcript.push(EntryKind::Status, text);
            self.report_unsent_messages();
            self.shut_down();
            if !log.is_empty() {
                let title = "Agent output before it exited";
                self.transcript.push_detailed(EntryKind::Error, title, log);
            }
        }
    }

    /// Takes in one line that the agent wrote.
    pub fn apply_line(&mut self, line: &str) {
        let parsed = Json::parse(line.as_bytes()).ok();
        let Some(message) = parsed.filter(Json::is_object) else {
            if let Some(agent) = &mut self.agent {
                agent.keep_log_line(line.to_owned());
            }
            return;
        };
        let (id, params) = (&message["id"], &message["params"]);
        match message["method"].as_str() {
            None => self.apply_response(&message),
            Some("session/request_permission") if !id.is_null() => {
                self.ask_permission(id.clone(), params);
            }
            Some(method) if !id.is_null() => {
                let text = format!("{method} is not supported");
                let error = json_object! {"code": METHOD_NOT_FOUND, "message": text};
                if let Some(agent) = &mut self.agent {
                    agent.write(json_object! {"id": id.clone(), "error": error});
                }
            }
            Some("session/update") => {
                let agent = self.agent.as_ref();
                let is_shown_already =
                    agent.is_some_and(|agent| agent.shows_conversation && !agent.is_ready);
                if !is_shown_already {
                    self.apply_update(&params["update"]);
                }
            }
            Some("auth/status_update") => self.apply_sign_in_state(params.str_or("state", "")),
            Some(_) => {}
        }
    }

    pub fn is_running(&self) -> bool {
        self.agent.is_some()
    }
    /// A conversation is open and takes messages.
    pub fn is_ready(&self) -> bool {
        self.agent
            .as_ref()
            .is_some_and(RunningAgent::takes_messages)
    }
    /// The agent runs and has not opened the conversation yet.
    pub fn is_opening(&self) -> bool {
        self.agent.as_ref().is_some_and(RunningAgent::is_opening)
    }
    /// The agent waits for the person to finish signing in outside the chat, in the browser.
    pub fn is_signing_in(&self) -> bool {
        self.agent.as_ref().is_some_and(RunningAgent::is_signing_in)
    }
    pub fn is_answering(&self) -> bool {
        self.agent.as_ref().is_some_and(|agent| agent.is_answering)
    }
    /// It answers, or messages wait for it.
    pub fn is_busy(&self) -> bool {
        self.is_answering() || (self.is_running() && !self.waiting.is_empty())
    }
    pub fn is_waiting_for_permission(&self) -> bool {
        !self.permission_requests.is_empty()
    }
    /// What the agent's own plan says it does now.
    pub fn current_step(&self) -> Option<&str> {
        self.current_step.as_deref()
    }
    /// Answers begun so far: a waiting message can begin the next one in the moment the last one ends.
    pub fn answer_count(&self) -> u64 {
        self.answer_count
    }

    pub fn hold_waiting_messages(&mut self, hold: bool) {
        self.holds_waiting = hold;
        self.send_next_turn();
    }
    /// A message could be sent now, were it not held.
    pub fn has_held_message(&self) -> bool {
        self.is_ready() && self.holds_waiting && !self.is_answering() && !self.waiting.is_empty()
    }
    /// Sends one message and holds the others.
    pub fn send_held_message(&mut self) {
        if self.has_held_message() {
            self.hold_waiting_messages(false);
            self.holds_waiting = true;
        }
    }
    pub fn waiting_messages(&self) -> impl Iterator<Item = &WaitingMessage> {
        self.waiting.iter().map(|turn| &turn.message)
    }
    /// What a person sent and the agent never got, since it stopped or the person took it back.
    pub fn take_unsent_messages(&mut self) -> Vec<PersonMessage> {
        std::mem::take(&mut self.unsent)
    }

    pub fn entries(&self) -> &[ChatEntry] {
        self.transcript.entries()
    }
    /// Another number whenever the entries or the waiting messages changed.
    pub fn revision(&self) -> u64 {
        self.transcript.revision()
    }
    /// The conversation that a later start can continue.
    pub fn session_id(&self) -> Option<&str> {
        self.session_id.as_deref()
    }
    pub fn agent_title(&self) -> &str {
        &self.agent_title
    }
    pub fn modes(&self) -> &[Choice] {
        &self.modes
    }
    /// `None` until the agent reports it.
    pub fn current_mode_id(&self) -> Option<&str> {
        self.current_mode_id.as_deref()
    }
    /// `None` until the agent reports it.
    pub fn context_use(&self) -> Option<ContextUse> {
        self.context_use
    }
    /// Forgets the conversation, so that the next start begins a new one.
    pub fn clear(&mut self) {
        self.transcript.clear();
        self.session_id = None;
        self.permission_requests.clear();
        self.sign_in_question = None;
        self.forget_agent();
    }
    /// What the program told of itself.
    fn forget_agent(&mut self) {
        self.agent_title.clear();
        self.modes.clear();
        self.current_mode_id = None;
        self.context_use = None;
    }

    fn name(&self) -> &str {
        &self.config.agent.display_name
    }
    fn push_error(&mut self, text: impl Into<String>) {
        self.transcript.push(EntryKind::Error, text);
    }

    /// Starts the program, which then opens the conversation of `session_id` or a new one; messages that wait are kept.
    fn launch(&mut self, shows_conversation: bool) -> Result<()> {
        self.forget_agent();
        self.transcript.end_streaming();
        match RunningAgent::launch(&self.config, shows_conversation) {
            Ok(agent) => {
                self.agent = Some(agent);
                Ok(())
            }
            Err(error) => {
                self.push_error(&error.message);
                Err(error)
            }
        }
    }

    fn shut_down(&mut self) {
        self.cancel_permission_requests(false);
        self.transcript.end_streaming();
        self.transcript.fold_turn();
        self.close_sign_in_question("Cancelled");
        self.current_step = None;
        self.agent = None;
    }

    fn fail_opening(&mut self, message: String) {
        self.push_error(message);
        if let Some(hint) = &self.config.agent.setup_hint {
            self.transcript.push(EntryKind::Status, hint);
        }
        self.report_unsent_messages();
        self.shut_down();
    }

    fn report_unsent_messages(&mut self) {
        if self.waiting.is_empty() {
            return;
        }
        self.push_error("The message was not sent");
        if self.agent.as_ref().is_some_and(|agent| agent.is_ready) {
            self.give_back_waiting();
        } else {
            let text = "It is sent once the AI runs";
            self.transcript.push(EntryKind::Status, text);
        }
    }
    fn give_back_waiting(&mut self) {
        let messages = self.waiting.drain(..).map(|turn| turn.message);
        let from_person = messages.filter(|message| message.from_person);
        self.unsent.extend(from_person.map(|message| PersonMessage {
            text: message.text,
            files: message.files,
        }));
        self.transcript.touch();
    }

    fn request_in_session(&mut self, method: &str, mut params: Json, request: Request) {
        params.set("sessionId", self.session_id.clone().unwrap_or_default());
        if let Some(agent) = &mut self.agent {
            agent.request(method, params, request);
        }
    }

    fn open_session(&mut self) {
        let Some(agent) = &self.agent else {
            return;
        };
        if self.session_id.is_none() {
            return self.open_new_session();
        }
        let method = if agent.can.load_session {
            "session/load"
        } else if agent.can.resume_session {
            "session/resume"
        } else {
            let text = format!(
                "{} cannot continue a saved conversation; starting a new one",
                self.name()
            );
            self.transcript.push(EntryKind::Status, text);
            return self.open_new_session();
        };
        let params = self.session_params();
        self.request_in_session(method, params, Request::ContinueSession);
    }

    fn open_new_session(&mut self) {
        self.session_id = None;
        self.context_use = None;
        let params = self.session_params();
        let has_instructions = !self.config.instructions.is_empty();
        if let Some(agent) = &mut self.agent {
            agent.is_ready = false;
            agent.owes_instructions = has_instructions && !agent.can.system_prompt;
            agent.request("session/new", params, Request::NewSession);
        }
    }

    fn session_params(&self) -> Json {
        let config = &self.config;
        let can = self.agent.as_ref().map(|agent| &agent.can);
        let mut servers = Json::array();
        if can.is_some_and(|can| can.mcp_over_http) {
            for server in &config.mcp_servers {
                let token = json_object! {
                    "name": "Authorization",
                    "value": format!("Bearer {}", server.bearer_token),
                };
                servers.push(json_object! {
                    "type": "http",
                    "name": &server.name,
                    "url": &server.url,
                    "headers": vec![token],
                });
            }
        }
        let mut params = json_object! {
            "cwd": path_text(&config.working_folder),
            "mcpServers": servers,
        };
        if can.is_some_and(|can| can.system_prompt) && !config.instructions.is_empty() {
            let text = json_object! {"type": "text", "text": &config.instructions};
            let prompt = json_object! {"mode": "append", "content": vec![text]};
            params.set("systemPrompt", prompt);
        }
        params
    }

    fn become_ready(&mut self, is_new: bool) {
        self.transcript.end_streaming();
        self.transcript.fold_turn();
        if let Some(agent) = &mut self.agent {
            agent.is_ready = true;
            agent.conversation_is_empty = is_new;
        }
        self.choose_mode(is_new);
        self.send_next_turn();
    }

    /// What the person picked, or else, in a new conversation, what suits the engine best.
    fn choose_mode(&mut self, is_new: bool) {
        let agent = &self.config.agent;
        let preferred = if is_new {
            agent.preferred_mode_ids.as_slice()
        } else {
            &[]
        };
        let mut wanted = self.config.picked_mode_id.iter().chain(preferred);
        let is_offered = |id: &&String| self.modes.iter().any(|mode| mode.id == **id);
        if let Some(mode) = wanted.find(is_offered).cloned() {
            self.set_mode(&mode);
        } else if !preferred.is_empty() && !self.modes.is_empty() {
            let offered: Vec<_> = self.modes.iter().map(|mode| mode.id.as_str()).collect();
            warn!(
                "{} has none of the modes {preferred:?} that the engine wants, only {offered:?}, and stays in its own",
                agent.display_name
            );
        }
    }

    fn send_next_turn(&mut self) {
        let Some(agent) = &mut self.agent else {
            return;
        };
        if !agent.takes_messages() || agent.is_answering || self.holds_waiting {
            return;
        }
        let Some(Turn {
            mut prompt,
            message,
        }) = self.waiting.pop_front()
        else {
            return;
        };
        if agent.owes_instructions && !is_agent_command(&prompt) {
            agent.owes_instructions = false;
            let instructions = &self.config.instructions;
            prompt = format!("{INSTRUCTIONS_START} {instructions}\n{INSTRUCTIONS_END}\n\n{prompt}");
        }
        agent.is_answering = true;
        agent.conversation_is_empty = false;
        let mut parts = vec![json_object! {"type": "text", "text": prompt}];
        parts.extend(describe_files(&message.files, agent.can.take_pictures));
        self.answer_count += 1;
        self.transcript.fold_turn();
        if message.from_person {
            self.transcript.push_user(PersonMessage {
                text: message.text,
                files: message.files,
            });
        } else {
            let (first_line, detail) = match message.text.split_once('\n') {
                Some((first_line, _)) => (first_line, message.text.clone()),
                None => (message.text.as_str(), String::new()),
            };
            let text = format!("Engine: {first_line}");
            self.transcript
                .push_detailed(EntryKind::Status, text, detail);
        }
        let params = json_object! {"prompt": parts};
        self.request_in_session("session/prompt", params, Request::Prompt);
    }

    fn apply_response(&mut self, message: &Json) {
        let id = message["id"].as_i64();
        let request = self
            .agent
            .as_mut()
            .and_then(|agent| agent.requests.remove(&id?));
        let Some(request) = request else {
            return;
        };
        let result = &message["result"];
        let failure = message.get("error").map(|error| AgentError {
            code: error["code"].as_i32().unwrap_or(0),
            message: describe_error(error),
        });
        let name = self.name();
        match (request, failure) {
            (Request::Initialize, None) => self.apply_initialized(result),
            (Request::Initialize, Some(error)) => {
                self.fail_opening(format!("{name} did not start: {}", error.message));
            }
            (Request::Authenticate, None) => {
                if let Some(agent) = &mut self.agent {
                    agent.is_signed_out = false;
                }
                self.open_session();
            }
            (Request::Authenticate, Some(error)) => self.ask_again_to_sign_in(&error.message),
            (Request::NewSession | Request::ContinueSession, Some(error))
                if error.code == SIGN_IN_REQUIRED =>
            {
                self.ask_to_sign_in();
            }
            (Request::NewSession, None) => {
                self.session_id = result["sessionId"].as_str().map(str::to_owned);
                self.apply_modes(&result["modes"]);
                self.become_ready(true);
            }
            (Request::NewSession, Some(error)) => {
                let text = format!("{name} could not open a conversation: {}", error.message);
                self.fail_opening(text);
            }
            (Request::ContinueSession, None) => {
                self.apply_modes(&result["modes"]);
                let text = "Continuing the conversation";
                self.transcript.push(EntryKind::Status, text);
                self.become_ready(false);
            }
            (Request::ContinueSession, Some(error)) => {
                if !self
                    .agent
                    .as_ref()
                    .is_some_and(|agent| agent.shows_conversation)
                {
                    self.session_id = None;
                }
                self.fail_opening(format!(
                    "Could not continue the conversation: {}. Send a message to try again, or start a new chat",
                    error.message
                ));
            }
            (Request::Prompt, failure) => {
                self.end_answer(failure, result.str_or("stopReason", ""));
            }
            (Request::SetMode(id), None) => self.current_mode_id = Some(id),
            (Request::SetMode(_), Some(error)) => {
                self.push_error(format!("Could not switch mode: {}", error.message));
            }
        }
    }

    fn apply_initialized(&mut self, result: &Json) {
        let info = &result["agentInfo"];
        let title = [
            info.str_or("title", ""),
            info.str_or("name", ""),
            self.name(),
        ];
        let title = title.into_iter().find(|title| !title.is_empty());
        self.agent_title = format!(
            "{} {}",
            title.unwrap_or_default(),
            info.str_or("version", "")
        );
        self.agent_title.truncate(self.agent_title.trim_end().len());

        let offered = &result["agentCapabilities"];
        let session = &offered["sessionCapabilities"];
        let is_true = |value: &Json| value.as_bool() == Some(true);
        let can = Capabilities {
            load_session: is_true(&offered["loadSession"]),
            resume_session: !session["resume"].is_null(),
            system_prompt: session["systemPrompt"].is_object(),
            mcp_over_http: is_true(&offered["mcpCapabilities"]["http"]),
            take_pictures: is_true(&offered["promptCapabilities"]["image"]),
        };
        let cannot_reach_game = !can.mcp_over_http && !self.config.mcp_servers.is_empty();
        let sign_in_methods = self.read_sign_in_methods(&result["authMethods"]);
        if let Some(agent) = &mut self.agent {
            agent.can = can;
            agent.sign_in_methods = sign_in_methods;
        }
        let text = format!("Connected to {}", self.agent_title);
        self.transcript.push(EntryKind::Status, text);
        if cannot_reach_game {
            self.push_error(format!(
                "{} cannot reach this game: it takes no MCP server over HTTP",
                self.name()
            ));
        }
        self.open_session();
    }

    fn apply_modes(&mut self, state: &Json) {
        if state.is_object() {
            self.modes = read_choices(&state["availableModes"], "id", |mode| {
                mode.str_or("name", "")
            });
            self.current_mode_id = read_mode_id(state);
        }
    }

    fn end_answer(&mut self, failure: Option<AgentError>, stop_reason: &str) {
        let Some(agent) = &mut self.agent else {
            return;
        };
        agent.is_answering = false;
        let was_interrupted = std::mem::take(&mut agent.is_interrupted);
        self.current_step = None;
        self.cancel_permission_requests(false);
        self.transcript.end_streaming();
        self.transcript.fold_turn();
        match (failure, stop_reason) {
            (Some(error), _) if error.message.is_empty() => self.push_error("The turn failed"),
            (Some(error), _) => self.push_error(error.message),
            (None, "cancelled") => _ = self.transcript.push(EntryKind::Status, "Stopped"),
            (None, _) if was_interrupted => {
                self.transcript.push(EntryKind::Status, "Stopped");
            }
            (None, "" | "end_turn") => {}
            (None, reason) => self.push_error(format!("The turn ended early: {reason}")),
        }
        self.send_next_turn();
    }

    fn apply_update(&mut self, update: &Json) {
        match update.str_or("sessionUpdate", "") {
            "agent_message_chunk" => self.transcript.add_agent_text(update),
            // Its line with the path tells of a picture already.
            "user_message_chunk" if update["content"].str_or("type", "") == "image" => {}
            "user_message_chunk" => {
                let text = content_text(&update["content"]);
                let begins_turn = !self.is_answering();
                let sent = read_person_message(&text);
                self.transcript.add_user_message(sent, begins_turn);
            }
            "tool_call" => self.transcript.add_tool_call(update),
            "tool_call_update" => self.transcript.update_tool_call(update),
            "current_mode_update" => self.current_mode_id = read_mode_id(update),
            "plan" if self.is_answering() => {
                let mut steps = update["entries"].elements().iter();
                let step = steps.find(|step| step.str_or("status", "") == "in_progress");
                let text = step.and_then(|step| step["content"].as_str());
                self.current_step = text.filter(|text| !text.is_empty()).map(str::to_owned);
            }
            "usage_update" => {
                let tokens = |key: &str| update[key].as_u64().unwrap_or(0);
                let window_tokens = tokens("size");
                self.context_use = (window_tokens > 0).then(|| ContextUse {
                    used_tokens: tokens("used"),
                    window_tokens,
                });
            }
            _ => {}
        }
    }

    fn ask_permission(&mut self, request_id: Json, params: &Json) {
        let choices = read_choices(&params["options"], "optionId", permission_option_name);
        let tool_call = &params["toolCall"];
        let entry = self.transcript.ask_permission(tool_call, choices);
        self.permission_requests.insert(entry, request_id);
    }
    fn cancel_permission_requests(&mut self, tell_agent: bool) {
        for (entry, id) in std::mem::take(&mut self.permission_requests) {
            self.transcript.close(entry, "Cancelled");
            if tell_agent && let Some(agent) = &mut self.agent {
                let outcome = json_object! {"outcome": "cancelled"};
                agent.respond(id, json_object! {"outcome": outcome});
            }
        }
    }

    fn read_sign_in_methods(&self, offered: &Json) -> Vec<SignInMethod> {
        let wanted = &self.config.agent.sign_in_method_ids;
        let methods = offered.elements().iter().filter_map(|method| {
            let id = method.str_or("id", "").to_owned();
            let program_arguments = match method.str_or("type", "") {
                "" | "agent" => None,
                "terminal" => Some(strings_of(&method["args"])),
                _ => return None,
            };
            let name = method.str_or("name", "").to_owned();
            (wanted.is_empty() || wanted.contains(&id)).then_some(SignInMethod {
                choice: Choice { id, name },
                program_arguments,
            })
        });
        methods.collect()
    }

    fn ask_to_sign_in(&mut self) {
        let Some(agent) = &mut self.agent else {
            return;
        };
        agent.is_signed_out = true;
        if self.sign_in_question.is_some() || agent.is_signing_in() {
            return;
        }
        let methods = agent.sign_in_methods.iter();
        let choices: Vec<_> = methods.map(|method| method.choice.clone()).collect();
        let name = self.name();
        if choices.is_empty() {
            self.fail_opening(format!(
                "{name} needs a sign-in that this chat cannot start"
            ));
        } else {
            let text = format!("Sign in to {name}. It opens in your browser.");
            self.sign_in_question = Some(self.transcript.ask(text, choices));
        }
    }
    fn ask_again_to_sign_in(&mut self, problem: &str) {
        self.push_error(format!("Signing in to {} failed: {problem}", self.name()));
        self.ask_to_sign_in();
    }
    fn close_sign_in_question(&mut self, answer: &str) {
        if let Some(question) = self.sign_in_question.take() {
            self.transcript.close(question, answer);
        }
    }

    fn sign_in(&mut self, method_id: &str) {
        let Some(agent) = &mut self.agent else {
            return;
        };
        let mut methods = agent.sign_in_methods.iter();
        let Some(method) = methods.find(|method| method.choice.id == method_id) else {
            return;
        };
        let Some(arguments) = &method.program_arguments else {
            let params = json_object! {"methodId": method_id};
            agent.request("authenticate", params, Request::Authenticate);
            return;
        };
        let program = &self.config.program;
        let mut command: Command = program.command(&self.config.working_folder);
        command.args(arguments);
        match ChildProcess::start(command) {
            Ok(program) => agent.sign_in_program = Some(program),
            Err(error) => self.ask_again_to_sign_in(&error.message),
        }
    }

    fn poll_sign_in_program(&mut self) {
        let Some(agent) = &mut self.agent else {
            return;
        };
        let Some(program) = &mut agent.sign_in_program else {
            return;
        };
        let Some(exit_code) = program.exit_code() else {
            return;
        };
        let problem = program.take_error_lines().pop();
        agent.sign_in_program = None;
        if exit_code != 0 {
            let problem = problem.unwrap_or_else(|| format!("exit code {exit_code}"));
            return self.ask_again_to_sign_in(&problem);
        }
        // The running agent read the account when it started.
        if agent.conversation_is_empty {
            self.session_id = None;
        }
        let shows_conversation = agent.shows_conversation || agent.is_ready;
        self.agent = None;
        if self.launch(shows_conversation).is_err() {
            self.shut_down();
        }
    }

    /// An agent that opens a conversation without an account says so here.
    fn apply_sign_in_state(&mut self, state: &str) {
        let Some(agent) = &mut self.agent else {
            return;
        };
        match state {
            "unauthenticated" => {
                if agent.conversation_is_empty {
                    agent.is_ready = false;
                    self.session_id = None;
                }
                self.ask_to_sign_in();
            }
            "authenticated" if agent.is_signed_out => {
                agent.is_signed_out = false;
                self.close_sign_in_question("Signed in");
                if self.session_id.is_none() {
                    self.open_new_session();
                } else {
                    self.send_next_turn();
                }
            }
            _ => {}
        }
    }

    fn tell_slow_opening(&mut self) {
        let name = &self.config.agent.display_name;
        if let Some(agent) = &mut self.agent
            && agent.is_opening()
            && !agent.told_slow_opening
            && agent.launched_at.elapsed() > SLOW_OPENING_TIME
        {
            agent.told_slow_opening = true;
            let text = format!(
                "{name} has not answered for a minute. Stop ends the attempt; Connect tries again."
            );
            self.transcript.push(EntryKind::Status, text);
        }
    }
}

fn read_mode_id(state: &Json) -> Option<String> {
    state["currentModeId"].as_str().map(str::to_owned)
}

fn read_choices<'a>(
    list: &'a Json,
    id_key: &str,
    name: impl Fn(&'a Json) -> &'a str,
) -> Vec<Choice> {
    let choices = list.elements().iter().map(|choice| Choice {
        id: choice.str_or(id_key, "").to_owned(),
        name: name(choice).to_owned(),
    });
    choices.collect()
}
