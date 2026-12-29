//! The AI Chat as a person uses it, with a program that stands in for the agent and answers "Echo: " with all that
//! reached it.

use std::fs;
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};

use plana_agent::EditSource;
use plana_agent::ai_chat::installer::AgentSource;
use plana_agent::ai_chat::restart::RestartNote;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::input::{InputFrame, KeyCode};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Vec2;
use plana_editor::EditorOptions;
use plana_editor::panels::{ChatFolder, ChatOptions, EditorChat, EditorChatItem};
use plana_pictures::file::read_png;
use plana_platform::download::sha256_hex;
use plana_platform::platform::ClipboardImage;
use plana_world::components::Name;

use crate::yard::{LAMP, POST, Yard, place};

pub const FAKE_AGENT: &str = env!("CARGO_BIN_EXE_plana_editor_fake_acp_agent");
const MISSING_AGENT: &str = "plana_no_such_agent_command";

fn agent(id: &str, name: &str, command: &[&str]) -> Json {
    json_object! {
        "id": id,
        "display_name": name,
        "commands": Json::Array(vec![command.to_vec().into()]),
        "setup_hint": "Install the test agent.",
    }
}
/// It is offered by the registry too.
fn downloaded_agent() -> Json {
    let mut agent = agent("claude", "Test Agent", &[MISSING_AGENT]);
    agent.set("registry_id", "ready");
    agent
}
pub fn write_agents(yard: &Path, agents: Vec<Json>) {
    let agents = json_object! { "agents": Json::Array(agents) };
    let folder = yard.join("ai_chat");
    fs::create_dir_all(&folder).unwrap();
    fs::write(folder.join("agents.json"), agents.to_canonical_text()).unwrap();
}

/// No download works.
struct NoInternet;

impl AgentSource for NoInternet {
    fn fetch_text(&self, url: &str, _: &AtomicBool) -> Result<String> {
        Err(Error::not_found(format!("no {url}")))
    }
    fn fetch_size_bytes(&self, url: &str) -> Result<u64> {
        Err(Error::not_found(format!("no {url}")))
    }
    fn download(&self, url: &str, _: &Path, _: &AtomicBool, _: &mut dyn FnMut(u64)) -> Result<()> {
        Err(Error::not_found(format!("no {url}")))
    }
    fn run(&self, _: std::process::Command, _: &AtomicBool, _: &mut dyn FnMut()) -> Result<()> {
        Err(Error::not_found("no npm"))
    }
}

pub fn chat_options(yard: &Path) -> ChatOptions {
    ChatOptions {
        folder: yard.join("ai_chat"),
        agents_folder: yard.join("ai_agents"),
        agent_source: Arc::new(NoInternet),
        repository: None,
        connects_at_start: false,
        keeps_edits: false,
    }
}

pub struct ChatYard(pub Yard);

impl ChatYard {
    /// With two agents that work.
    pub fn new() -> Self {
        Self::with(two_agents(), |_, _| {})
    }
    pub fn with(agents: Vec<Json>, change: impl FnOnce(&Path, &mut ChatOptions)) -> Self {
        Self(Yard::with_options(|folder, options| {
            write_agents(folder, agents);
            let mut chat = chat_options(folder);
            change(folder, &mut chat);
            options.chat = Some(chat);
        }))
    }
    /// The agent starts with the Editor, and the folder of the chat is as `prepare` leaves it.
    fn connecting(prepare: impl FnOnce(&Path, &mut EditorOptions)) -> Self {
        let mut chat = Self(Yard::with_options(|folder, options| {
            write_agents(folder, two_agents());
            let mut chat = chat_options(folder);
            chat.connects_at_start = true;
            options.chat = Some(chat);
            prepare(&folder.join("ai_chat"), options);
        }));
        chat.wait_until(Self::is_connected);
        chat
    }

    pub fn view(&self) -> EditorChat {
        let editor = self.0.editor.borrow();
        let chat = editor.shell().views().resource::<EditorChat>();
        chat.expect("the AI Chat page has a view").clone()
    }
    #[track_caller]
    pub fn wait_until(&mut self, is_done: impl Fn(&Self) -> bool) {
        let end = Instant::now() + Duration::from_mins(2);
        while !is_done(self) {
            assert!(Instant::now() < end, "{:#?}", self.view());
            self.0.step(1);
            std::thread::sleep(Duration::from_millis(5));
        }
        self.0.step(2);
    }
    /// The files that go with the next message.
    fn attached(&self) -> Vec<String> {
        let files = self.view().files.into_iter();
        files.map(|file| file.name).collect()
    }
    pub fn is_connected(&self) -> bool {
        self.view().status.text() == "editor.chat.connected"
    }
    fn has_choices(&self) -> bool {
        self.0.shows("choice")
    }
    pub fn rows_with(&self, text: &str) -> Vec<EditorChatItem> {
        let rows = self.view().rows.into_iter();
        rows.filter(|row| row.text.contains(text) || row.title.contains(text))
            .collect()
    }
    /// What the agent got, by its own words.
    pub fn received(&self) -> Vec<String> {
        let mut answers = self.rows_with("Echo: ");
        answers.retain(|row| row.template.ends_with("ai_message.ui.json"));
        answers.into_iter().map(|row| row.text).collect()
    }
    pub fn has_reached(&self, text: &str) -> bool {
        self.received().iter().any(|answer| answer.contains(text))
    }

    /// The agent has the message and answers.
    pub fn is_answering(&self, message: &str) -> bool {
        let rows = self.rows_with(message);
        rows.iter().any(is_from_person) && self.view().status.text() == "editor.chat.thinking"
    }

    pub fn say(&mut self, text: &str) {
        self.0.click("chat_input");
        self.0.type_text(text);
        self.0.submit();
    }
    #[track_caller]
    pub fn say_and_wait(&mut self, text: &str) {
        self.say(text);
        self.wait_until(|chat| chat.has_reached(text) && chat.is_connected());
    }
    pub fn has_dialog(&self) -> bool {
        self.0.shows("dialog_confirm")
    }
    fn pick_in_dialog(&mut self, name: &str) {
        self.0.type_text(name);
        self.0.submit();
    }
    fn saved_chat(&self) -> Json {
        let file = self.0.folder.path().join("ai_chat/session.json");
        Json::parse(&fs::read(file).unwrap()).unwrap()
    }
    fn saved_session(&self) -> String {
        self.saved_chat().str_or("session_id", "").to_owned()
    }
}

fn is_from_person(row: &EditorChatItem) -> bool {
    row.template.ends_with("person_message.ui.json")
}
pub fn two_agents() -> Vec<Json> {
    vec![
        agent("claude", "First Agent", &[FAKE_AGENT, "--system-prompt"]),
        agent("codex", "Second Agent", &[FAKE_AGENT, "--system-prompt"]),
    ]
}
fn save_chat(folder: &Path, session: &str) {
    let chat = json_object! { "agent": "claude", "session_id": session };
    fs::write(folder.join("session.json"), chat.to_canonical_text()).unwrap();
}

#[test]
fn the_chat_connects_as_soon_as_the_editor_opens() {
    let chat = ChatYard::connecting(|_, _| {});
    let view = chat.view();
    assert!(view.show_agent && view.show_mode);
    assert_eq!(
        (view.agent.as_str(), view.mode.as_str()),
        ("First Agent", "Ask")
    );
    assert_eq!(chat.saved_session(), "fake-session-1");
}

#[test]
fn without_a_connection_the_button_starts_the_agent() {
    let mut chat = ChatYard::new();
    assert_eq!(chat.view().status.text(), "editor.chat.not_connected");
    assert!(!chat.view().button_disabled);
    chat.0.click("chat_button");
    chat.wait_until(ChatYard::is_connected);
    assert!(chat.view().button_disabled);
}

#[test]
fn a_reply_shows_only_its_last_words_and_the_page_shows_how_full_the_context_is() {
    let mut chat = ChatYard::new();
    assert!(!chat.view().show_context);
    chat.say("do it in steps");
    chat.wait_until(|chat| chat.view().show_context && chat.is_connected());
    assert_eq!(chat.view().context_percent, 45);

    let rows = chat.view().rows;
    let asked = rows.iter().position(is_from_person).unwrap();
    let reply: Vec<_> = rows[asked + 1..].iter().collect();
    assert_eq!(reply.len(), 1, "{reply:#?}");
    assert_eq!(reply[0].text, "The box is gone, so nothing was moved.");
}

#[test]
fn opening_a_row_keeps_the_conversation_where_it_was() {
    let mut chat = ChatYard::new();
    chat.say("ask before running");
    chat.wait_until(|chat| chat.view().status.text() == "editor.chat.waiting");
    assert!(!chat.view().show_working);

    // What a person is asked to allow is open; it is the only row with something to open.
    let opened = chat.view().rows;
    chat.0.click("header");
    assert_ne!(chat.view().rows, opened);
    let place = chat.0.node("header").min_pixels;
    chat.0.click("header");
    assert_eq!(chat.view().rows, opened);
    assert_eq!(chat.0.node("header").min_pixels, place);
}

#[test]
fn a_normal_start_begins_a_new_conversation() {
    let chat = ChatYard::connecting(|folder, _| {
        save_chat(folder, "earlier-session");
        fs::create_dir(folder.join("undo")).unwrap();
        fs::write(folder.join("undo/checkpoints.json"), "{}").unwrap();
    });
    assert_eq!(chat.saved_session(), "fake-session-1");
    assert!(!chat.0.folder.path().join("ai_chat/undo").exists());
}

#[test]
fn a_restart_continues_the_conversation_and_does_not_take_the_keyboard() {
    let mut chat = ChatYard::connecting(|folder, _| {
        save_chat(folder, "earlier-session");
        let note = RestartNote {
            person_messages: vec!["sent before the restart".into()],
            ..RestartNote::default()
        };
        note.write(&folder.join("restart.json")).unwrap();
        fs::create_dir(folder.join("undo")).unwrap();
        fs::write(folder.join("undo/draft.txt"), "typed before it").unwrap();
        fs::write(
            folder.join("undo/draft_files.txt"),
            "/art/rock.png\n/art/plan.md",
        )
        .unwrap();
        fs::write(
            folder.join("undo/pending_notice.txt"),
            "[Plana Editor] kept",
        )
        .unwrap();
    });
    chat.wait_until(|chat| chat.has_reached("sent before the restart"));
    assert_eq!(chat.saved_session(), "earlier-session");
    assert!(chat.has_reached("The rebuild succeeded"));
    assert!(chat.has_reached("[Plana Editor] kept"));

    chat.0.type_text("typed elsewhere");
    chat.0.submit();
    chat.say("after it");
    chat.wait_until(|chat| chat.has_reached("after it"));
    assert!(chat.has_reached("typed before it"));
    assert!(chat.has_reached("attached: /art/rock.png\n[Plana Editor] attached: /art/plan.md"));
    assert!(!chat.has_reached("typed elsewhere"));
}

#[test]
fn the_chat_says_which_file_that_it_kept_over_a_restart_is_broken() {
    for broken in ["undo/checkpoints.json", "restart.json"] {
        let chat = ChatYard::connecting(|folder, _| {
            save_chat(folder, "earlier-session");
            fs::create_dir(folder.join("undo")).unwrap();
            RestartNote::default()
                .write(&folder.join("restart.json"))
                .unwrap();
            fs::write(folder.join(broken), "{ half written").unwrap();
        });
        assert_eq!(chat.saved_session(), "earlier-session");
        let file = Path::new(broken).file_name().unwrap().to_str().unwrap();
        let log = chat.0.commands.history().read(0, log::Level::Warn, 256);
        assert!(
            log.entries.iter().any(|entry| entry.text.contains(file)),
            "nothing is said of {broken}"
        );
    }
}

#[test]
fn after_a_crash_the_conversation_and_the_unsaved_edits_go_on() {
    let edits = |folder: &Path| folder.join("ai_chat/unsaved_edits_engine.json");
    let keep_edits = |folder: &Path, options: &mut EditorOptions| {
        options.chat = Some(ChatOptions {
            keeps_edits: true,
            ..chat_options(folder)
        });
    };
    let mut yard = Yard::with_options(keep_edits);
    yard.run("entity_spawn", json_object! { "name": "Kept" });
    yard.commands
        .keep_unsaved_edits(Instant::now() + Duration::from_mins(1));
    let kept = fs::read(edits(yard.folder.path())).expect("the edits are kept");

    let mut chat = ChatYard(yard.reopen_with(|folder, options| {
        fs::write(edits(folder), kept).unwrap();
        write_agents(folder, two_agents());
        save_chat(&folder.join("ai_chat"), "earlier-session");
        keep_edits(folder, options);
        options.run_before.crashed_process = Some(4711);
    }));
    chat.wait_until(|chat| chat.has_reached("The Editor crashed"));
    assert_eq!(chat.saved_session(), "earlier-session");
    let names = chat.0.world().query::<&Name>();
    assert!(names.into_iter().any(|name| name.name == "Kept"));
}

#[test]
fn a_missing_agent_gives_the_hint_and_the_message_stays() {
    let agents = vec![agent("claude", "Test Agent", &[MISSING_AGENT])];
    let mut chat = ChatYard::with(agents, |_, _| {});
    chat.say("hello");
    assert_eq!(chat.rows_with("Install the test agent.").len(), 1);
    assert_eq!(chat.view().status.text(), "editor.chat.not_connected");
    let editor = chat.0.editor.borrow();
    assert_eq!(editor.shell().field_text("chat_input"), "hello");
}

/// Offers the fake agent as a download.
#[derive(Default)]
struct FakeInternet {
    has_program: AtomicBool,
    hangs: AtomicBool,
}

const REGISTRY: &str = "https://cdn.agentclientprotocol.com/registry/v1/latest/registry.json";

impl AgentSource for FakeInternet {
    fn fetch_text(&self, url: &str, _: &AtomicBool) -> Result<String> {
        assert_eq!(url, REGISTRY);
        let program = json_object! {
            "archive": "https://a.test/ready.exe",
            "cmd": "./ready.exe",
            "sha256": sha256_hex(&fs::read(FAKE_AGENT).unwrap()),
        };
        let mut platforms = Json::object();
        for platform in [
            "windows-x86_64",
            "windows-aarch64",
            "linux-x86_64",
            "linux-aarch64",
        ] {
            platforms.set(platform, program.clone());
        }
        let ready = json_object! {
            "id": "ready",
            "version": "1.0",
            "distribution": json_object! { "binary": platforms },
        };
        let registry = json_object! { "version": "1.0.0", "agents": Json::Array(vec![ready]) };
        Ok(registry.to_compact_text())
    }
    fn fetch_size_bytes(&self, _: &str) -> Result<u64> {
        Ok(fs::metadata(FAKE_AGENT).unwrap().len())
    }
    fn download(
        &self,
        url: &str,
        target: &Path,
        stop: &AtomicBool,
        on_bytes: &mut dyn FnMut(u64),
    ) -> Result<()> {
        if !self.has_program.load(Ordering::Relaxed) {
            return Err(Error::not_found(format!("no {url}")));
        }
        on_bytes(fs::copy(FAKE_AGENT, target).unwrap());
        while self.hangs.load(Ordering::Relaxed) && !stop.load(Ordering::Relaxed) {
            std::thread::sleep(Duration::from_millis(1));
        }
        if stop.load(Ordering::Relaxed) {
            return Err(Error::new(ErrorCode::Cancelled, "stopped"));
        }
        Ok(())
    }
    fn run(&self, _: std::process::Command, _: &AtomicBool, _: &mut dyn FnMut()) -> Result<()> {
        unreachable!("the agent is no npm package")
    }
}

#[test]
fn the_agent_that_was_picked_is_downloaded_and_starts() {
    let internet = Arc::new(FakeInternet::default());
    let mut chat = ChatYard::with(vec![downloaded_agent()], |_, options| {
        options.agent_source = internet.clone();
        options.connects_at_start = true;
    });
    let has_failed = |chat: &ChatYard| !chat.rows_with("was not downloaded").is_empty();
    chat.wait_until(ChatYard::has_choices);
    chat.0.click("choice");
    chat.wait_until(has_failed);
    assert_eq!(chat.view().status.text(), "editor.chat.not_connected");

    internet.has_program.store(true, Ordering::Relaxed);
    internet.hangs.store(true, Ordering::Relaxed);
    chat.0.click("chat_button");
    chat.wait_until(|chat| !chat.rows_with("Unpacking Test Agent").is_empty());
    chat.0.click("chat_button");
    chat.0.step(2);
    assert_eq!(chat.rows_with("The download was stopped").len(), 1);

    // At once, while the thread of the stopped one still ends.
    internet.hangs.store(false, Ordering::Relaxed);
    chat.0.click("chat_button");
    chat.wait_until(ChatYard::is_connected);
    assert_eq!(chat.rows_with("Downloaded Test Agent").len(), 1);
}

#[test]
fn a_new_person_is_asked_which_agent_to_use_and_how_to_sign_in() {
    let mut choosing = ChatYard::with(vec![downloaded_agent()], |_, options| {
        options.connects_at_start = true;
    });
    choosing.wait_until(ChatYard::has_choices);
    assert_eq!(choosing.rows_with("Test Agent").len(), 1);

    let signing_in = agent("claude", "Test Agent", &[FAKE_AGENT, "--require-login"]);
    let mut signing_in = ChatYard::with(vec![signing_in], |_, _| {});
    signing_in.0.click("chat_button");
    signing_in.wait_until(ChatYard::has_choices);
    assert_eq!(signing_in.view().status.text(), "editor.chat.signing_in");
    assert_eq!(signing_in.rows_with("Fake login").len(), 1);
    signing_in.0.click("chat_button");
    assert_eq!(signing_in.view().status.text(), "editor.chat.not_connected");
}

#[test]
fn an_agent_is_picked_from_a_list_and_gets_nothing_of_the_others_conversation() {
    let mut chat = ChatYard::with(
        vec![
            agent("claude", "First Agent", &[FAKE_AGENT, "--system-prompt"]),
            // Opens no conversation of its own, so what is saved stays what the switch left.
            agent("codex", "Second Agent", &[FAKE_AGENT, "--require-login"]),
        ],
        |_, options| options.connects_at_start = true,
    );
    chat.say_and_wait("hello");
    assert_eq!(chat.saved_session(), "fake-session-1");
    chat.0.click("chat_agent");
    assert!(chat.has_dialog());
    chat.pick_in_dialog("Second");
    // The conversation would end, so the Editor asks.
    assert!(chat.has_dialog());
    assert_eq!(chat.view().agent, "First Agent");
    chat.0.click("dialog_confirm");
    chat.0.step(2);
    assert_eq!(chat.view().agent, "Second Agent");
    assert_eq!(chat.rows_with("hello"), []);
    chat.wait_until(ChatYard::has_choices);
    assert_eq!(chat.saved_chat().str_or("agent", ""), "codex");
    assert_eq!(chat.saved_session(), "");
}

#[test]
fn an_agent_that_is_picked_from_the_list_is_downloaded_without_another_question() {
    let internet = FakeInternet::default();
    internet.has_program.store(true, Ordering::Relaxed);
    let mut missing = downloaded_agent();
    missing.set("id", "codex");
    let first = agent("claude", "First Agent", &[FAKE_AGENT]);
    let mut chat = ChatYard::with(vec![first, missing], |_, options| {
        options.agent_source = Arc::new(internet);
        options.connects_at_start = true;
    });
    chat.say("do it in steps");
    chat.wait_until(|chat| chat.view().show_context && chat.is_connected());
    chat.0.click("chat_agent");
    chat.pick_in_dialog("Test Agent");
    chat.0.click("dialog_confirm");
    chat.0.step(1);
    assert!(!chat.view().show_context && !chat.view().show_mode);
    assert!(!chat.has_choices());
    chat.wait_until(ChatYard::is_connected);
    assert_eq!(chat.rows_with("Downloaded Test Agent").len(), 1);
}

#[test]
fn an_engine_starts_with_the_agent_that_was_picked_in_another_one() {
    let shared = tempfile::tempdir().unwrap();
    let engine = |session: Option<&str>| {
        ChatYard::with(two_agents(), |folder, options| {
            options.agents_folder = shared.path().to_owned();
            options.connects_at_start = true;
            if let Some(session) = session {
                save_chat(&folder.join("ai_chat"), session);
            }
        })
    };
    let mut first = engine(None);
    first.wait_until(ChatYard::is_connected);
    first.0.click("chat_agent");
    first.pick_in_dialog("Second");
    first.wait_until(ChatYard::is_connected);

    // A file that cannot be read is as good as none.
    let picked = shared.path().join("picked_agent.json");
    let written = fs::read(&picked).unwrap();
    fs::write(&picked, "{").unwrap();
    let mut without = engine(None);
    without.wait_until(ChatYard::is_connected);
    assert_eq!(without.view().agent, "First Agent");
    fs::write(&picked, written).unwrap();

    // It talked to the first agent the last time.
    let mut other = engine(Some("old-session"));
    other.wait_until(ChatYard::is_connected);
    assert_eq!(other.view().agent, "Second Agent");
}

#[test]
fn a_picked_mode_is_kept_for_the_next_chat() {
    let mut chat = ChatYard::connecting(|_, _| {});
    chat.0.click("chat_mode");
    chat.pick_in_dialog("Accept");
    chat.wait_until(|chat| chat.view().mode == "Accept edits");
    assert_eq!(chat.saved_chat().str_or("mode", ""), "acceptEdits");
    chat.0.click("chat_new");
    chat.wait_until(|chat| chat.is_connected() && chat.view().mode == "Accept edits");
}

#[test]
fn a_new_chat_asks_first_forgets_the_conversation_and_keeps_the_draft() {
    let mut chat = ChatYard::new();
    chat.say_and_wait("hello");
    chat.0.click("chat_new");
    assert!(chat.has_dialog());
    chat.0.press(KeyCode::Escape, &[]);
    assert!(!chat.has_dialog());
    chat.0.step(5);
    assert!(chat.has_reached("hello"));

    // The key of New AI Chat does nothing while another dialog is open.
    chat.0.press(KeyCode::KeyP, &[KeyCode::LeftControl]);
    assert!(chat.has_dialog());
    chat.0.press(KeyCode::KeyN, &[KeyCode::LeftControl]);
    chat.0.press(KeyCode::Escape, &[]);
    assert!(!chat.has_dialog());

    chat.0.click("chat_input");
    chat.0.type_text("my draft");
    chat.0.press(KeyCode::KeyN, &[KeyCode::LeftControl]);
    assert!(chat.has_dialog());
    chat.0.click("dialog_confirm");
    assert!(!chat.has_dialog());
    chat.0.submit();
    chat.wait_until(|chat| chat.has_reached("my draft"));
    assert_eq!(chat.rows_with("hello"), []);
}

#[test]
fn a_message_has_several_lines_and_up_brings_it_back() {
    let mut chat = ChatYard::new();
    let one_line = chat.0.node("chat_input").size_pixels.y;
    chat.0.click("chat_input");
    chat.0.type_text("first");
    let press = |chat: &mut ChatYard, key, shift| {
        let window = chat.0.commands.runtime_mut().platform();
        window.inject_text_edit_key(key, shift);
        chat.0.step(2);
    };
    press(&mut chat, KeyCode::Enter, true);
    chat.0.type_text("second");
    assert!(chat.0.node("chat_input").size_pixels.y > one_line + 8.0);
    chat.0.submit();
    chat.wait_until(|chat| chat.has_reached("first\nsecond"));
    chat.say_and_wait("another");

    chat.0.click("chat_input");
    chat.0.type_text("draft");
    press(&mut chat, KeyCode::Up, false);
    press(&mut chat, KeyCode::Down, false);
    let typed = |chat: &ChatYard| {
        let editor = chat.0.editor.borrow();
        editor.shell().field_text("chat_input").to_owned()
    };
    assert_eq!(typed(&chat), "draft");
    press(&mut chat, KeyCode::Up, false);
    assert_eq!(typed(&chat), "another");
    chat.0.submit();
    // The file of the stand-in may be read while it writes.
    let has_third = |chat: &ChatYard| {
        let received = chat.received();
        received.get(2).is_some_and(|text| text.contains("another"))
    };
    chat.wait_until(has_third);
}

#[test]
fn files_that_are_dropped_on_the_chat_go_with_the_next_message() {
    let mut chat = ChatYard::new();
    chat.0.click("chat_input");
    chat.0.type_text("look at this");
    let pointer = InputFrame {
        pointer_position: Some(chat.0.middle_of("chat_input")),
        ..InputFrame::default()
    };
    let window = chat.0.commands.runtime_mut().platform();
    window.inject_input(pointer);
    for file in ["/art/tree.png", "/art/rock.png", "/art/rock.png"] {
        window.inject_opened_file(file);
    }
    chat.0.step(2);
    assert!(!chat.has_dialog());
    assert_eq!(chat.attached(), ["tree.png", "rock.png"]);

    // The first one is taken out again.
    chat.0.click("file");
    assert_eq!(chat.attached(), ["rock.png"]);
    chat.0.click("chat_input");
    chat.0.submit();
    chat.wait_until(|chat| {
        chat.has_reached("look at this\n[Plana Editor] attached: /art/rock.png")
    });
    assert_eq!(chat.attached(), [""; 0]);
    let sent = chat.rows_with("look at this\nAttached: rock.png");
    assert_eq!(sent.len(), 1);
}

#[test]
fn a_pasted_picture_goes_with_the_next_message_until_a_new_chat() {
    let mut chat = ChatYard::new();
    let file = chat.0.folder.path().join("ai_chat/pasted/pasted_1.png");
    let window = chat.0.commands.runtime_mut().platform();
    window.inject_clipboard_image(ClipboardImage::Pixels {
        width: 2,
        height: 1,
        rgba8: vec![255; 8],
    });
    chat.0.click("chat_input");
    let window = chat.0.commands.runtime_mut().platform();
    window.inject_text_edit_key(KeyCode::Insert, true);
    chat.0.step(2);
    assert_eq!(chat.attached(), ["pasted_1.png"]);
    // Without a word.
    chat.0.submit();
    chat.wait_until(|chat| chat.has_reached("ai_chat/pasted/pasted_1.png") && chat.is_connected());
    assert_eq!(read_png(&file).unwrap().width, 2);

    chat.0.click("chat_new");
    chat.0.click("dialog_confirm");
    chat.0.step(2);
    assert!(!file.exists());
}

#[test]
fn stop_ends_the_reply_and_not_the_messages_after_it() {
    let mut chat = ChatYard::new();
    let new_chat = chat.0.node("chat_new").min_pixels;
    chat.say("wait here");
    chat.wait_until(|chat| chat.is_answering("wait here"));
    assert_eq!(chat.0.node("chat_new").min_pixels, new_chat);
    assert!(chat.0.editor.borrow().desk().ai_works);
    chat.say("second message");
    chat.0.step(5);
    let waiting = chat.rows_with("second message");
    assert_eq!(waiting.len(), 1);
    assert!(waiting[0].template.ends_with("person_waiting.ui.json"));
    assert!(chat.view().show_working);
    chat.0.click("chat_button");
    chat.wait_until(|chat| chat.has_reached("second message"));
    chat.say_and_wait("third message");
    assert!(!chat.0.editor.borrow().desk().ai_works);
}

#[test]
fn every_answer_that_the_ai_offers_has_its_button() {
    const ROW_PIXELS: f32 = 24.0;
    let mut chat = ChatYard::new();
    chat.say("ask me");
    chat.wait_until(ChatYard::has_choices);
    assert_eq!(chat.view().status.text(), "editor.chat.waiting");
    let last = chat.0.middle_of("choice") + Vec2::new(0.0, 2.0 * ROW_PIXELS);
    chat.0.click_at(last, &[]);
    chat.wait_until(|chat| !chat.rows_with("chose ").is_empty());
    assert_eq!(chat.rows_with("chose reject-once").len(), 1);
    assert!(!chat.has_choices());
}

#[test]
fn the_ai_is_told_what_is_open_what_is_selected_and_what_the_person_did() {
    let mut chat = ChatYard::new();
    chat.0.select(&[POST]);
    chat.say_and_wait("first");
    let told = chat.received().pop().unwrap();
    assert!(
        told.contains("; scene=game://scenes/yard.scene.json; "),
        "{told}"
    );
    assert!(
        told.contains(&format!("selected=Post (uuid {POST})")),
        "{told}"
    );
    assert!(told.contains("simulation=paused"), "{told}");

    let moved = json_object! {
        "uuid": POST,
        "components": json_object! { "Transform": place(3.0, 0.0, 0.0) },
    };
    let agent = EditSource::agent("ai_chat");
    chat.0
        .commands
        .invoke("entity_patch", &moved, &agent)
        .unwrap();
    chat.0.press(KeyCode::KeyZ, &[KeyCode::LeftControl]);
    log::error!("a door is stuck");
    chat.0.step(2);
    assert!(chat.view().show_log && chat.view().log_errors > 0);
    chat.say_and_wait("again");
    let told = chat.received().pop().unwrap();
    assert!(
        told.contains("edit_undo: the person ran it on your edit: "),
        "{told}"
    );
    let log_note = "[Plana Editor] log: ";
    let after = told.split_once(log_note).expect("the error is told").1;
    let told_after = &after[after.find("after_sequence=").unwrap()..];
    let told_after = told_after.lines().next().unwrap().to_owned();

    let runtime = chat.0.commands.runtime_mut();
    runtime.load_scene(LAMP).unwrap();
    chat.0.step(2);
    chat.say_and_wait("in the prefab");
    let told = chat.received().pop().unwrap();
    assert!(
        told.contains(&format!("open prefab={LAMP} (root uuid ")),
        "{told}"
    );
    assert!(!told.contains("scene="), "{told}");
    // Tests that run beside this one write errors of their own.
    assert!(!told.contains(&told_after), "{told}");

    const CAMPFIRE: &str = "engine://particles/campfire.particle.json";
    chat.0.run("scene_load", json_object! { "path": CAMPFIRE });
    chat.0.step(2);
    chat.0.click_at(chat.0.outliner_row(0), &[]);
    chat.say_and_wait("in the effect");
    let told = chat.received().pop().unwrap();
    assert!(
        told.contains(&format!("open particle effect={CAMPFIRE} (")),
        "{told}"
    );
    assert!(told.contains("); selected emitter=flames_main; "), "{told}");
}

#[test]
fn a_file_that_fails_to_load_soon_after_a_reply_wakes_the_ai() {
    let mut chat = ChatYard::new();
    chat.say_and_wait("hello");
    let lamp = chat.0.file(LAMP);
    fs::write(lamp, "{ half written").unwrap();
    // The stand-in takes the "fail" in it for a prompt of its own, so the answer says nothing of it.
    chat.wait_until(|chat| !chat.rows_with("changed file(s) failed to load").is_empty());
    let told = chat.rows_with("changed file(s) failed to load").remove(0);
    assert!(told.text.contains("lamp.prefab.json"), "{told:?}");
}

#[test]
fn a_draft_and_what_the_ai_is_not_told_yet_are_kept_for_the_next_run() {
    let mut chat = ChatYard::new();
    chat.0.click("chat_input");
    chat.0.type_text("half a question");
    let mut editor = chat.0.editor.borrow_mut();
    editor.act(&mut chat.0.commands, |cx, panels| {
        panels.ai_chat.keep_for_next_run(cx.shell);
    });
    let kept = chat.0.folder.path().join("ai_chat/undo");
    let draft = fs::read_to_string(kept.join("draft.txt")).unwrap();
    assert_eq!(draft, "half a question");
    assert!(!kept.join("pending_notice.txt").exists());
}

#[test]
fn two_editors_do_not_share_a_folder() {
    let folder = tempfile::tempdir().unwrap();
    let preferred: PathBuf = folder.path().join("ai_chat");
    let first = ChatFolder::claim(&preferred);
    let second = ChatFolder::claim(&preferred);
    assert_eq!(first.path(), preferred);
    assert_eq!(second.path(), folder.path().join("ai_chat_2"));
    assert!(ChatFolder::mark(second.path()).is_err());
    drop(first);
    assert_eq!(ChatFolder::claim(&preferred).path(), preferred);
}

#[test]
fn the_save_key_does_not_close_the_editor_when_nothing_is_unsaved() {
    let mut chat = ChatYard::new();
    chat.say("wait here");
    chat.wait_until(|chat| chat.is_answering("wait here"));
    assert!(chat.0.unsaved().is_empty());
    chat.0.close_window();
    assert_eq!(chat.0.dialog().title, "Close the Editor?");
    chat.0.press(KeyCode::KeyS, &[KeyCode::LeftControl]);
    assert!(!chat.0.is_closed());
}
