//! The chat with a stand-in for an AI agent.

use std::path::Path;
use std::time::{Duration, Instant};

use plana_agent::ai_chat::agents::{AgentProgram, AiAgent, builtin_agents, load_agents};
use plana_agent::ai_chat::attachments::PersonMessage;
use plana_agent::ai_chat::entries::{ChatEntry, EntryKind};
use plana_agent::ai_chat::session::{
    ContextUse, McpServer, NoticeOrder, is_agent_command, read_person_message,
};
use plana_agent::ai_chat::{ChatConfig, ChatSession};
use plana_core::error::ErrorCode;
use plana_core::json::Json;
use plana_core::json_object;
use plana_pictures::file::save_png;
use plana_platform::disk::path_text;
use plana_render::Picture;

const FAKE_AGENT: &str = env!("CARGO_BIN_EXE_plana_fake_acp_agent");

fn owned(texts: &[&str]) -> Vec<String> {
    texts.iter().map(|&text| text.to_owned()).collect()
}

fn fake_agent() -> AiAgent {
    AiAgent {
        id: "fake".to_owned(),
        display_name: "Fake Agent".to_owned(),
        commands: vec![
            owned(&["plana_no_such_agent_command"]),
            owned(&[FAKE_AGENT]),
        ],
        registry_id: None,
        preferred_mode_ids: owned(&["auto", "acceptEdits"]),
        sign_in_method_ids: owned(&["fake-login", "fake-program"]),
        setup_hint: Some("Install the fake agent.".to_owned()),
    }
}

fn config(options: &[&str]) -> ChatConfig {
    ChatConfig {
        agent: fake_agent(),
        program: AgentProgram {
            path: FAKE_AGENT.into(),
            arguments: owned(options),
        },
        working_folder: std::env::current_dir().unwrap(),
        mcp_servers: vec![McpServer::of_engine(45123, "secret")],
        ..ChatConfig::default()
    }
}

fn continuing(options: &[&str]) -> ChatConfig {
    ChatConfig {
        resume_session_id: Some("fake-session-1".to_owned()),
        ..config(options)
    }
}

fn started(config: ChatConfig) -> ChatSession {
    let mut chat = ChatSession::default();
    chat.start(config).unwrap();
    chat
}

#[track_caller]
fn wait_until(chat: &mut ChatSession, condition: impl Fn(&ChatSession) -> bool) {
    let deadline = Instant::now() + Duration::from_secs(30);
    loop {
        chat.poll();
        if condition(chat) {
            return;
        }
        assert!(Instant::now() < deadline, "{:#?}", chat.entries());
        std::thread::sleep(Duration::from_millis(5));
    }
}
#[track_caller]
fn wait_until_idle(chat: &mut ChatSession) {
    wait_until(chat, |chat| !chat.is_busy());
}
#[track_caller]
fn wait_until_asked(chat: &mut ChatSession) -> usize {
    let open = |chat: &ChatSession| {
        let mut entries = chat.entries().iter();
        entries.rposition(|entry| !entry.choices.is_empty() && entry.answer.is_none())
    };
    wait_until(chat, |chat| open(chat).is_some());
    open(chat).unwrap()
}

fn of_kind(chat: &ChatSession, kind: EntryKind) -> Vec<&ChatEntry> {
    let entries = chat.entries().iter();
    entries.filter(|entry| entry.kind == kind).collect()
}
fn texts(chat: &ChatSession, kind: EntryKind) -> Vec<&str> {
    let entries = of_kind(chat, kind).into_iter();
    entries.map(|entry| entry.text.as_str()).collect()
}
fn last(chat: &ChatSession) -> &ChatEntry {
    chat.entries().last().unwrap()
}
fn waiting(chat: &ChatSession) -> Vec<&str> {
    let messages = chat.waiting_messages();
    messages.map(|message| message.text.as_str()).collect()
}

fn tell(chat: &mut ChatSession, update: Json) {
    let params = json_object! {"sessionId": "s", "update": update};
    let message = json_object! {"method": "session/update", "params": params};
    chat.apply_line(&message.to_compact_text());
}
fn say(chat: &mut ChatSession, text: &str) {
    let content = json_object! {"type": "text", "text": text};
    tell(
        chat,
        json_object! {"sessionUpdate": "agent_message_chunk", "content": content},
    );
}

#[test]
fn a_file_adds_agents_to_the_built_in_ones() {
    let folder = tempfile::tempdir().unwrap();
    let file = folder.path().join("agents.json");
    let ids = |agents: &[AiAgent]| -> Vec<String> {
        agents.iter().map(|agent| agent.id.clone()).collect()
    };
    let builtin = load_agents(&file).unwrap();
    assert_eq!(builtin, builtin_agents());
    assert_eq!(ids(&builtin), ["claude", "codex", "antigravity"]);
    assert!(builtin.iter().all(|agent| agent.registry_id.is_some()));

    let text = r#"{"Agents": [
        {"Id": "codex", "DisplayName": "Codex (local build)", "Commands": [["node", "codex.js", "--acp"]]},
        {"Id": "my_agent", "Commands": [["my-agent"]], "RegistryId": "my-acp", "PreferredModeIds": ["auto"]}
    ]}"#;
    std::fs::write(&file, text).unwrap();
    let agents = load_agents(&file).unwrap();
    assert_eq!(ids(&agents), ["claude", "codex", "antigravity", "my_agent"]);
    assert_eq!(agents[1].display_name, "Codex (local build)");
    assert_eq!(agents[1].commands, [["node", "codex.js", "--acp"]]);
    assert_eq!(agents[3].display_name, "my_agent");
    assert_eq!(agents[3].registry_id.as_deref(), Some("my-acp"));
    assert_eq!(agents[3].preferred_mode_ids, ["auto"]);

    for (text, reason) in [
        (r#"{"Agents": [{"Id": "no_command"}]}"#, "Commands"),
        (r#"{"Agents": 5}"#, r#"needs an "Agents" array"#),
    ] {
        std::fs::write(&file, text).unwrap();
        let error = load_agents(&file).unwrap_err();
        assert_eq!(error.code, ErrorCode::InvalidData);
        assert!(error.message.contains("agents.json"), "{error}");
        assert!(error.message.contains(reason), "{error}");
    }
    load_agents(folder.path()).unwrap_err();
}

#[test]
fn an_agent_starts_with_its_first_command_that_is_on_this_computer() {
    let mut agent = fake_agent();
    let found = agent.find_on_path().unwrap();
    assert_eq!(found.path, Path::new(FAKE_AGENT));
    agent.commands.pop();
    assert_eq!(agent.find_on_path(), None);
}

#[test]
fn a_replayed_message_hides_what_the_editor_added() {
    for (message, shown) in [
        (
            "[Plana Editor] game=a; scene=b\n\n블럭을 쌓아 줘",
            "블럭을 쌓아 줘",
        ),
        (
            "[Plana Editor instructions] Be brief.\n\n[Plana Editor] game=a\n\nhello",
            "hello",
        ),
        (
            "[Plana Editor instructions] Be brief.\nNo tables.\n[Plana Editor instructions end]\n\n[Plana Editor] \
             game=a\n\nhello",
            "hello",
        ),
        (
            "[Plana Editor] game=a\n\n[Plana Editor notice] built\nin 3 s",
            "",
        ),
        ("plain text", "plain text"),
        ("[Plana Editor] only a header", ""),
    ] {
        assert_eq!(read_person_message(message), shown.into());
    }
}

#[test]
fn messages_of_the_agent_become_entries() {
    let mut chat = ChatSession::default();
    say(&mut chat, "안녕");
    say(&mut chat, "하세요");
    assert_eq!(texts(&chat, EntryKind::Assistant), ["안녕하세요"]);

    tell(
        &mut chat,
        json_object! {
            "sessionUpdate": "tool_call", "toolCallId": "t9", "title": "mcp__plana__entity_patch",
            "status": "pending", "rawInput": json_object! {"uuid": "u"},
        },
    );
    for output in ["no such entity", "told twice"] {
        tell(
            &mut chat,
            json_object! {
                "sessionUpdate": "tool_call_update", "toolCallId": "t9", "status": "failed", "rawOutput": output,
            },
        );
    }
    let calls = of_kind(&chat, EntryKind::ToolCall);
    assert_eq!(calls.len(), 1);
    assert_eq!(calls[0].text, "engine: entity_patch");
    assert_eq!(calls[0].detail, r#"{"uuid":"u"}"#);
    let results = of_kind(&chat, EntryKind::ToolResult { failed: true });
    assert_eq!(results.len(), 1);
    assert_eq!(results[0].text, "engine: entity_patch");
    assert_eq!(results[0].detail, "no such entity");

    say(&mut chat, "끝");
    chat.add_note(EntryKind::Status, "a note while the AI is still writing");
    say(&mut chat, "까지");
    assert_eq!(texts(&chat, EntryKind::Assistant), ["안녕하세요", "끝까지"]);

    let count = chat.entries().len();
    chat.apply_line("not json at all");
    assert_eq!(chat.entries().len(), count);
}

#[test]
fn the_revision_changes_only_with_the_entries() {
    let mut chat = ChatSession::default();
    let mut before = chat.revision();
    let mut changed =
        |chat: &ChatSession| std::mem::replace(&mut before, chat.revision()) != chat.revision();
    chat.clear();
    chat.apply_line("not json");
    assert!(!changed(&chat));
    let note = chat.add_note(EntryKind::Status, "Connected");
    assert!(changed(&chat));
    chat.change_note(note, "Connected");
    assert!(!changed(&chat));
    chat.change_note(note, "Connected again");
    assert!(changed(&chat));
    say(&mut chat, "hello");
    assert!(changed(&chat));
    say(&mut chat, "");
    assert!(!changed(&chat));
    say(&mut chat, " world");
    assert!(changed(&chat));

    let option = json_object! {"optionId": "allow", "name": "Allow", "kind": "allow_once"};
    let tool_call = json_object! {"toolCallId": "t1", "title": "edit"};
    let params = json_object! {"toolCall": tool_call, "options": vec![option]};
    let request = json_object! {"id": 7, "method": "session/request_permission", "params": params};
    chat.apply_line(&request.to_compact_text());
    assert!(changed(&chat));
    let question = chat.entries().len() - 1;
    assert!(!chat.answer(question, "no_such_option"));
    assert!(!changed(&chat));
    assert!(chat.answer(question, "allow"));
    assert!(changed(&chat));
    assert!(!chat.answer(question, "allow"));

    chat.clear();
    assert!(changed(&chat));
    chat.clear();
    assert!(!changed(&chat));
}

#[test]
fn every_conversation_opens_in_the_mode_that_the_person_picked() {
    for (config, picked) in [(config(&[]), "default"), (continuing(&[]), "acceptEdits")] {
        let mut chat = started(ChatConfig {
            picked_mode_id: Some(picked.to_owned()),
            ..config
        });
        chat.send("hello", "");
        wait_until_idle(&mut chat);
        assert_eq!(chat.current_mode_id(), Some(picked));
    }
}

#[test]
fn a_person_talks_to_the_agent() {
    let config = ChatConfig {
        instructions: "Be brief.".to_owned(),
        ..config(&[])
    };
    let working_folder = config.working_folder.clone();
    let mut chat = started(config);
    chat.send(
        "블럭을 쌓아 줘",
        "[Plana Editor] scene=engine://scenes/a.scene.json",
    );
    assert!(chat.is_busy());
    wait_until_idle(&mut chat);
    assert_eq!(chat.agent_title(), "Fake Agent 1.0");
    assert_eq!(chat.session_id(), Some("fake-session-1"));
    assert_eq!(chat.modes().len(), 2);
    // The first preferred mode, "auto", is not offered.
    assert_eq!(chat.current_mode_id(), Some("acceptEdits"));
    assert_eq!(texts(&chat, EntryKind::User), ["블럭을 쌓아 줘"]);
    assert_eq!(
        texts(&chat, EntryKind::Assistant),
        [
            "Echo: [Plana Editor instructions] Be brief.\n[Plana Editor instructions end]\n\n[Plana Editor] \
             scene=engine://scenes/a.scene.json\n\n블럭을 쌓아 줘"
        ]
    );
    let results = of_kind(&chat, EntryKind::ToolResult { failed: false });
    assert_eq!(results[0].text, "engine: world_query");
    assert_eq!(results[0].detail, r#"{"EntityCount": 3}"#);

    chat.send("show setup", "");
    wait_until_idle(&mut chat);
    let setup = texts(&chat, EntryKind::Assistant)[1].as_bytes();
    let setup = Json::parse(setup).unwrap();
    let folder = plana_platform::disk::path_text(&working_folder);
    assert_eq!(setup["cwd"].as_str(), Some(folder.as_str()));
    let token = json_object! {"name": "Authorization", "value": "Bearer secret"};
    let server = json_object! {
        "type": "http", "name": "plana", "url": "http://127.0.0.1:45123/mcp", "headers": vec![token],
    };
    assert_eq!(setup["mcpServers"], Json::from(vec![server]));

    chat.set_mode("default");
    wait_until(&mut chat, |chat| chat.current_mode_id() == Some("default"));

    chat.send("wait for me", "");
    wait_until(&mut chat, ChatSession::is_answering);
    chat.interrupt();
    wait_until_idle(&mut chat);
    assert_eq!(last(&chat).text, "Stopped");

    chat.send("fail now", "");
    wait_until_idle(&mut chat);
    assert_eq!(last(&chat).kind, EntryKind::Error);
    assert_eq!(last(&chat).text, "Fake failure: no reason");

    chat.send("please exit", "");
    wait_until(&mut chat, |chat| !chat.is_running());
    let statuses = texts(&chat, EntryKind::Status);
    assert!(
        statuses
            .last()
            .unwrap()
            .contains("Fake Agent exited (code 3)")
    );
    assert!(last(&chat).detail.contains("fake agent: ready"));
    chat.send("anyone there?", "");
    assert_eq!(last(&chat).text, "Not sent: the AI is not running");
}

#[test]
fn an_agent_that_takes_a_system_prompt_gets_the_instructions_there() {
    let mut chat = started(ChatConfig {
        instructions: "Be brief.".to_owned(),
        ..config(&["--system-prompt"])
    });
    chat.send("hello", "");
    chat.send("show setup", "");
    wait_until_idle(&mut chat);
    let replies = texts(&chat, EntryKind::Assistant);
    assert_eq!(replies[0], "Echo: hello");
    let setup = Json::parse(replies[1].as_bytes()).unwrap();
    let prompt = &setup["systemPrompt"];
    assert_eq!(prompt["mode"].as_str(), Some("append"));
    let text = &prompt["content"][0]["text"];
    assert_eq!(text.as_str(), Some("Be brief."));
}

#[test]
fn a_finished_turn_folds_its_steps() {
    let steps_of = |chat: &ChatSession, turn: u32| {
        let entries = chat.entries().iter();
        entries
            .filter(|entry| entry.folded_into_turn == Some(turn))
            .count()
    };
    let mut chat = started(config(&[]));
    assert_eq!(chat.context_use(), None);
    chat.send("do it in steps", "");
    wait_until_idle(&mut chat);
    // Two calls, two results and what was said before each.
    assert_eq!(steps_of(&chat, 1), 6);
    let replies = of_kind(&chat, EntryKind::Assistant);
    assert_eq!(replies.len(), 3);
    assert_eq!(replies[1].folded_into_turn, Some(1));
    assert_eq!(replies[2].folded_into_turn, None);
    assert_eq!(of_kind(&chat, EntryKind::User)[0].folded_into_turn, None);
    let used = ContextUse {
        used_tokens: 90000,
        window_tokens: 200_000,
    };
    assert_eq!(chat.context_use(), Some(used));

    chat.send("ask before running", "");
    let question = wait_until_asked(&mut chat);
    assert!(chat.answer(question, "allow-once"));
    wait_until_idle(&mut chat);
    assert_eq!(steps_of(&chat, 2), 0);

    chat.send("hello", "");
    wait_until_idle(&mut chat);
    assert_eq!(steps_of(&chat, 2), 2);
    assert_eq!(steps_of(&chat, 1), 6);
}

#[test]
fn held_messages_wait_until_they_are_released() {
    let mut chat = started(config(&[]));
    chat.send("first", "");
    wait_until(&mut chat, ChatSession::is_answering);
    chat.hold_waiting_messages(true);
    chat.send("second", "");
    chat.send_engine_notice("built", "", NoticeOrder::AfterWaitingMessages);
    wait_until(&mut chat, |chat| !chat.is_answering());
    assert!(chat.is_busy());
    assert_eq!(waiting(&chat), ["second", "built"]);
    let from_person: Vec<_> = chat
        .waiting_messages()
        .map(|message| message.from_person)
        .collect();
    assert_eq!(from_person, [true, false]);
    assert_eq!(chat.answer_count(), 1);

    assert!(chat.has_held_message());
    chat.send_held_message();
    wait_until(&mut chat, |chat| !chat.is_answering());
    assert_eq!(waiting(&chat), ["built"]);

    chat.hold_waiting_messages(false);
    wait_until_idle(&mut chat);
    let replies = texts(&chat, EntryKind::Assistant);
    assert_eq!(replies.len(), 3);
    assert!(replies[1].ends_with("second"));
    assert_eq!(chat.answer_count(), 3);
}

#[test]
fn a_build_result_reaches_the_ai_before_the_messages_that_waited_for_it() {
    let mut chat = started(config(&[]));
    chat.hold_waiting_messages(true);
    chat.send("is it done?", "");
    chat.send_engine_notice("build result", "", NoticeOrder::BeforeWaitingMessages);
    chat.hold_waiting_messages(false);
    wait_until_idle(&mut chat);
    let replies = texts(&chat, EntryKind::Assistant);
    assert_eq!(replies.len(), 2);
    assert!(replies[0].ends_with("build result"));
    assert!(replies[1].ends_with("is it done?"));
}

#[test]
fn a_person_allows_what_the_agent_asks_for() {
    let mut chat = started(config(&[]));
    chat.send("ask before running", "");
    let question = wait_until_asked(&mut chat);
    let entry = &chat.entries()[question];
    assert_eq!(entry.kind, EntryKind::PermissionRequest);
    assert_eq!(entry.text, "Run echo hi");
    assert_eq!(entry.detail, "echo hi");
    let choices: Vec<_> = entry.choices.iter().map(|choice| &choice.name).collect();
    assert_eq!(choices, ["Allow", "Always allow", "Reject"]);
    assert!(!chat.answer(question, "no-such-option"));
    assert!(chat.is_waiting_for_permission());
    assert!(chat.answer(question, "allow-always"));
    assert!(!chat.is_waiting_for_permission());
    wait_until_idle(&mut chat);
    let answer = chat.entries()[question].answer.as_deref();
    assert_eq!(answer, Some("Always allow"));
    assert_eq!(last(&chat).text, "chose allow-always");

    chat.send("ask again", "");
    let question = wait_until_asked(&mut chat);
    chat.interrupt();
    assert!(!chat.is_waiting_for_permission());
    wait_until_idle(&mut chat);
    let answer = chat.entries()[question].answer.as_deref();
    assert_eq!(answer, Some("Cancelled"));
    assert_eq!(last(&chat).text, "Stopped");
}

#[test]
fn a_saved_conversation_goes_on_when_the_agent_can() {
    let mut chat = started(continuing(&[]));
    wait_until(&mut chat, ChatSession::is_ready);
    assert_eq!(last(&chat).text, "Continuing the conversation");
    assert_eq!(texts(&chat, EntryKind::User), ["earlier question"]);
    assert_eq!(texts(&chat, EntryKind::Assistant), ["earlier answer"]);
    let calls = of_kind(&chat, EntryKind::ToolCall);
    assert_eq!(calls[0].folded_into_turn, Some(1));
    assert_eq!(chat.session_id(), Some("fake-session-1"));

    let mut fresh = started(continuing(&["--no-load"]));
    fresh.send("hello", "");
    wait_until_idle(&mut fresh);
    assert_eq!(texts(&fresh, EntryKind::Error), [""; 0]);
    assert_eq!(texts(&fresh, EntryKind::Assistant), ["Echo: hello"]);
    let mut statuses = texts(&fresh, EntryKind::Status).into_iter();
    assert!(statuses.any(|text| text.contains("cannot continue a saved conversation")));
}

#[test]
fn a_saved_conversation_that_did_not_open_can_be_tried_again() {
    let mut chat = started(continuing(&["--fail-load"]));
    chat.send("hello", "");
    wait_until(&mut chat, |chat| !chat.is_running());
    let errors = texts(&chat, EntryKind::Error);
    assert!(errors[0].contains("Could not continue the conversation: No network"));
    assert_eq!(errors[1], "The message was not sent");

    chat.start(continuing(&[])).unwrap();
    wait_until_idle(&mut chat);
    assert_eq!(chat.session_id(), Some("fake-session-1"));
    assert_eq!(texts(&chat, EntryKind::User), ["earlier question", "hello"]);
}

#[test]
fn a_conversation_that_the_chat_shows_is_not_repeated() {
    let mut chat = started(config(&[]));
    chat.send("please exit", "");
    chat.send("still waiting", "");
    wait_until(&mut chat, |chat| !chat.is_running());
    assert!(texts(&chat, EntryKind::Error).contains(&"The message was not sent"));
    assert_eq!(chat.take_unsent_messages(), ["still waiting".into()]);
    assert_eq!(chat.take_unsent_messages(), []);

    chat.start(continuing(&[])).unwrap();
    chat.send("hello again", "");
    wait_until_idle(&mut chat);
    assert_eq!(
        texts(&chat, EntryKind::User),
        ["please exit", "hello again"]
    );
    assert_eq!(texts(&chat, EntryKind::Assistant), ["Echo: hello again"]);
}

#[test]
fn what_waited_for_an_agent_that_did_not_start_reaches_it_later() {
    let mut chat = ChatSession::default();
    let mut missing = config(&[]);
    missing.program.path = "plana_no_such_agent_command".into();
    chat.start(missing).unwrap_err();
    assert_eq!(last(&chat).kind, EntryKind::Error);
    chat.send_engine_notice("build result", "", NoticeOrder::AfterWaitingMessages);
    chat.queue_person_messages(["sent during the build"], "");
    assert_eq!(texts(&chat, EntryKind::User), [""; 0]);
    assert_eq!(waiting(&chat), ["build result", "sent during the build"]);

    chat.start(config(&[])).unwrap();
    wait_until_idle(&mut chat);
    let replies = texts(&chat, EntryKind::Assistant);
    assert_eq!(
        replies,
        [
            "Echo: [Plana Editor notice] build result",
            "Echo: sent during the build"
        ]
    );
    assert!(texts(&chat, EntryKind::Status).contains(&"Engine: build result"));
    assert_eq!(texts(&chat, EntryKind::User), ["sent during the build"]);
}

#[test]
fn a_message_sent_during_a_reply_joins_the_conversation_after_it() {
    let mut chat = started(config(&[]));
    assert!(chat.is_opening());
    chat.send("wait for me", "");
    wait_until(&mut chat, ChatSession::is_answering);
    assert!(!chat.is_opening());
    let revision = chat.revision();
    chat.send("then this", "");
    assert_ne!(chat.revision(), revision);
    assert_eq!(texts(&chat, EntryKind::User), ["wait for me"]);

    let step = |content: &str, status: &str| json_object! {"content": content, "status": status};
    let steps = vec![step("Look", "completed"), step("Build", "in_progress")];
    tell(
        &mut chat,
        json_object! {"sessionUpdate": "plan", "entries": steps},
    );
    assert_eq!(chat.current_step(), Some("Build"));

    chat.interrupt();
    wait_until_idle(&mut chat);
    assert_eq!(chat.current_step(), None);
    let place = |text: &str| chat.entries().iter().position(|entry| entry.text == text);
    assert!(place("Stopped").unwrap() < place("then this").unwrap());
    assert_eq!(texts(&chat, EntryKind::Assistant), ["Echo: then this"]);
}

#[test]
fn a_person_takes_back_a_message_that_did_not_go_out() {
    let mut chat = started(config(&[]));
    chat.send("hello", "");
    chat.interrupt();
    assert!(!chat.is_busy());
    assert_eq!(chat.take_unsent_messages(), ["hello".into()]);
    assert_eq!(last(&chat).text, "Stopped: the message was not sent");
}

fn save_picture(file: &Path, width: u32) {
    let picture = Picture {
        width,
        height: 1,
        rgba8: vec![255; width as usize * 4],
    };
    save_png(file, &picture, None).unwrap();
}

#[test]
fn files_reach_the_agent_by_their_paths_and_pictures_as_what_they_show() {
    let folder = tempfile::tempdir().unwrap();
    let file = |name: &str| folder.path().join(name);
    std::fs::write(file("기획서 1.md"), "# Plan").unwrap();
    // What a file holds counts, not its name.
    std::fs::write(file("broken.png"), "no picture").unwrap();
    save_picture(&file("small.png"), 2);
    save_picture(&file("too_wide.png"), 2001);
    let names = [
        "기획서 1.md",
        "broken.png",
        "small.png",
        "too_wide.png",
        "gone.png",
    ];
    let message = PersonMessage {
        text: "look".to_owned(),
        files: names.map(file).to_vec(),
    };
    let line = |name: &str| format!("\n[Plana Editor] attached: {}\n", path_text(&file(name)));
    let letters = std::fs::metadata(file("small.png"))
        .unwrap()
        .len()
        .div_ceil(3)
        * 4;
    let picture = format!("[image/png of {letters} letters]");

    for (options, picture) in [(&[][..], picture.as_str()), (&["--no-pictures"], "")] {
        let mut chat = started(config(options));
        chat.send(message.clone(), "[Plana Editor] game=a");
        wait_until_idle(&mut chat);
        let mut told = "Echo: [Plana Editor] game=a\n\nlook".to_owned();
        for name in names {
            told += &line(name);
            if name == "small.png" {
                told += picture;
            }
        }
        assert_eq!(texts(&chat, EntryKind::Assistant), [told.as_str()]);
        let mut entries = chat.entries().iter();
        let sent = entries.find(|entry| entry.kind == EntryKind::User).unwrap();
        assert_eq!((&sent.text, &sent.files), (&message.text, &message.files));
    }
}

#[test]
fn files_stay_with_a_message_that_was_not_sent_and_with_one_that_is_repeated() {
    let message = PersonMessage {
        text: String::new(),
        files: vec!["/art/rock.glb".into()],
    };
    let mut chat = started(config(&[]));
    chat.send(message.clone(), "");
    chat.interrupt();
    assert_eq!(chat.take_unsent_messages(), [message]);

    let mut chat = started(continuing(&[]));
    wait_until(&mut chat, ChatSession::is_ready);
    let mut entries = chat.entries().iter();
    let repeated = entries.find(|entry| entry.kind == EntryKind::User).unwrap();
    assert_eq!(repeated.text, "earlier question");
    assert_eq!(repeated.files, [Path::new("/art/plan.md")]);
}

#[test]
fn commands_of_the_agent_go_out_as_typed() {
    for command in ["/compact", "/compact keep the plan"] {
        assert!(is_agent_command(command), "{command}");
    }
    for text in ["/ or not", "/home/me/rock.png", "compact", ""] {
        assert!(!is_agent_command(text), "{text}");
    }
    let mut chat = started(ChatConfig {
        instructions: "Be brief.\nNo tables.".to_owned(),
        ..config(&[])
    });
    chat.send("/compact", "[Plana Editor] game=a");
    chat.send("hello", "[Plana Editor] game=a");
    wait_until_idle(&mut chat);
    let replies = texts(&chat, EntryKind::Assistant);
    assert_eq!(replies[0], "Echo: /compact");
    assert!(replies[1].contains("No tables."));
}

#[test]
fn a_permission_question_shows_all_that_the_tool_would_do() {
    let mut chat = ChatSession::default();
    let ask = |chat: &mut ChatSession, tool_call: Json| {
        let params = json_object! {"toolCall": tool_call};
        let request =
            json_object! {"id": 1, "method": "session/request_permission", "params": params};
        chat.apply_line(&request.to_compact_text());
        last(chat).clone()
    };
    let command = format!("echo {}", "x".repeat(2000));
    let input = json_object! {"command": &command, "timeout": 5};
    let asked = ask(
        &mut chat,
        json_object! {"toolCallId": "a", "rawInput": input},
    );
    assert_eq!(asked.detail, format!("{command}\ntimeout: 5"));
    let input = json_object! {"command": "{ make; }", "cwd": "/srv"};
    let asked = ask(
        &mut chat,
        json_object! {"toolCallId": "d", "rawInput": input},
    );
    assert_eq!(asked.detail, "{ make; }\ncwd: /srv");
    let input = json_object! {"Uuid": "u", "Depth": 2};
    let asked = ask(
        &mut chat,
        json_object! {"toolCallId": "c", "rawInput": input},
    );
    assert_eq!(asked.detail, r#"{"Depth":2,"Uuid":"u"}"#);

    // The question names only the call; what it changes was told before.
    let change = json_object! {
        "type": "diff", "path": "a.txt", "oldText": "same\nold\nend", "newText": "same\nnew\nmore\nend",
    };
    tell(
        &mut chat,
        json_object! {
            "sessionUpdate": "tool_call", "toolCallId": "b", "title": "Edit a.txt", "status": "pending",
            "rawInput": json_object! {"file_path": "a.txt"}, "content": vec![change],
        },
    );
    let asked = ask(&mut chat, json_object! {"toolCallId": "b"});
    assert_eq!(asked.text, "Edit a.txt");
    assert_eq!(asked.detail, "a.txt\n- old\n+ new\n+ more");
}

#[test]
fn a_person_signs_in_and_what_waited_goes_out() {
    let mut chat = started(config(&["--require-login"]));
    chat.send("hello", "");
    let question = wait_until_asked(&mut chat);
    let entry = &chat.entries()[question];
    assert_eq!(entry.kind, EntryKind::Question);
    assert_eq!(
        entry.text,
        "Sign in to Fake Agent. It opens in your browser."
    );
    // Not the API key, which nobody can type here.
    assert_eq!(entry.choices.len(), 1);
    assert_eq!(entry.choices[0].name, "Fake login");
    assert!(chat.answer(question, "fake-login"));
    assert!(chat.is_signing_in());
    wait_until_idle(&mut chat);
    assert!(!chat.is_signing_in());
    assert_eq!(texts(&chat, EntryKind::Assistant), ["Echo: hello"]);
    assert_eq!(texts(&chat, EntryKind::Error), [""; 0]);
}

#[test]
fn a_saved_conversation_goes_on_after_the_sign_in_it_needed() {
    let mut chat = started(continuing(&["--require-login"]));
    let question = wait_until_asked(&mut chat);
    assert!(!chat.is_ready());
    assert_eq!(chat.session_id(), Some("fake-session-1"));
    assert!(chat.answer(question, "fake-login"));
    wait_until(&mut chat, ChatSession::is_ready);
    assert_eq!(last(&chat).text, "Continuing the conversation");
    assert_eq!(chat.session_id(), Some("fake-session-1"));
}

#[test]
fn the_agents_own_program_signs_in() {
    let folder = tempfile::tempdir().unwrap();
    let account = folder.path().join("account");
    let mut chat = started(config(&["--account-file", account.to_str().unwrap()]));
    let question = wait_until_asked(&mut chat);
    // The agent opened a conversation, but keeps none without an account.
    assert_eq!(chat.session_id(), None);
    chat.send("hello", "");
    assert!(chat.answer(question, "fake-program"));
    wait_until_idle(&mut chat);
    assert_eq!(texts(&chat, EntryKind::Assistant), ["Echo: hello"]);
    assert_eq!(of_kind(&chat, EntryKind::Question).len(), 1);
    assert_eq!(texts(&chat, EntryKind::Error), [""; 0]);

    // The account ends in the middle of a conversation, which goes on after the next sign-in.
    chat.send("sign out", "");
    let question = wait_until_asked(&mut chat);
    chat.send("are you there?", "");
    assert!(chat.answer(question, "fake-program"));
    wait_until_idle(&mut chat);
    assert!(texts(&chat, EntryKind::Status).contains(&"Continuing the conversation"));
    assert_eq!(
        texts(&chat, EntryKind::User),
        ["hello", "sign out", "are you there?"]
    );
    assert_eq!(
        texts(&chat, EntryKind::Assistant).last(),
        Some(&"Echo: are you there?")
    );
}

#[test]
fn a_failed_sign_in_asks_again() {
    let folder = tempfile::tempdir().unwrap();
    let account = folder.path().join("missing/account");
    let mut chat = started(config(&["--account-file", account.to_str().unwrap()]));
    let question = wait_until_asked(&mut chat);
    assert!(chat.answer(question, "fake-program"));
    let second = wait_until_asked(&mut chat);
    assert_ne!(second, question);
    assert_eq!(texts(&chat, EntryKind::Error).len(), 1);
    assert!(chat.is_running());
}

#[test]
fn the_chat_says_when_the_agent_cannot_reach_the_game() {
    let mut chat = started(config(&["--no-http-mcp"]));
    chat.send("show setup", "");
    wait_until_idle(&mut chat);
    assert_eq!(
        texts(&chat, EntryKind::Error),
        ["Fake Agent cannot reach this game: it takes no MCP server over HTTP"]
    );
    let setup = Json::parse(texts(&chat, EntryKind::Assistant)[0].as_bytes()).unwrap();
    assert_eq!(setup["mcpServers"], Json::array());
}
