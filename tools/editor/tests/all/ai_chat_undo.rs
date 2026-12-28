//! The Undo button of the AI Chat: the world edits and the files of one reply.

use std::fs;
use std::path::Path;
use std::process::Command;
use std::sync::atomic::AtomicBool;
use std::time::Duration;

use plana_agent::EditSource;
use plana_core::json_object;
use plana_editor::panels::{CHAT_SESSION, ReplyUndo, UndoneReply};
use plana_platform::process::{find_executable_on_path, run_to_end};

use crate::ai_chat::{ChatYard, FAKE_AGENT};
use crate::yard::{FIRST_LAMP, POST, SECOND_LAMP, Yard, place};

fn git(folder: &Path, arguments: &[&str]) {
    let mut command = Command::new(find_executable_on_path("git").expect("git"));
    let settings = [
        "user.name=plana-test",
        "user.email=plana-test@example.invalid",
        "commit.gpgsign=false",
        "core.autocrlf=false",
    ];
    for setting in settings {
        command.args(["-c", setting]);
    }
    command.args(arguments).current_dir(folder);
    run_to_end(command, &AtomicBool::new(false), || ()).unwrap();
}
/// With code.txt, which the person has changed since the last commit.
fn make_repository(folder: &Path) {
    fs::create_dir(folder).unwrap();
    fs::write(folder.join("code.txt"), "committed").unwrap();
    commit_all(folder);
    fs::write(folder.join("code.txt"), "mine").unwrap();
}
/// Makes a repository of the folder.
pub fn commit_all(folder: &Path) {
    git(folder, &["init", "-q"]);
    git(folder, &["config", "core.autocrlf", "false"]);
    git(folder, &["add", "-A"]);
    git(folder, &["commit", "-q", "-m", "base"]);
}

fn move_to(yard: &mut Yard, source: &EditSource, uuid: &str, x: f64) {
    let params = json_object! {
        "uuid": uuid,
        "components": json_object! { "Transform": place(x, 0.0, 0.0) },
    };
    yard.commands
        .invoke("entity_patch", &params, source)
        .unwrap();
}
fn wait_for_git(undo: &mut ReplyUndo, yard: &mut Yard) {
    while undo.is_working() {
        undo.update(&mut yard.commands);
        std::thread::sleep(Duration::from_millis(2));
    }
}
fn take_back(undo: &mut ReplyUndo, yard: &mut Yard) -> UndoneReply {
    let mut editor = yard.editor.borrow_mut();
    editor.act(&mut yard.commands, |cx, _| undo.undo(cx))
}

#[test]
fn a_reply_that_a_crash_cut_off_can_be_undone_in_the_next_run() {
    let mut yard = Yard::new();
    let repository = yard.folder.path().join("repository");
    let kept = yard.folder.path().join("undo");
    make_repository(&repository);

    let mut undo = ReplyUndo::new(Some(repository.clone()), kept.clone());
    // Git runs beside the Editor.
    assert!(!undo.prepare());
    wait_for_git(&mut undo, &mut yard);
    assert!(undo.prepare());
    undo.begin_reply(&mut yard.commands);
    fs::write(repository.join("code.txt"), "the AI's").unwrap();
    drop(undo);

    let mut undo = ReplyUndo::new(Some(repository.clone()), kept);
    undo.continue_saved();
    wait_for_git(&mut undo, &mut yard);
    assert!(undo.can_undo(&yard.commands));
    let files = {
        let mut editor = yard.editor.borrow_mut();
        editor.act(&mut yard.commands, |cx, _| undo.list_files(cx))
    };
    assert_eq!(files, ["code.txt"]);
    assert_eq!(take_back(&mut undo, &mut yard).problems, [""; 0]);
    let code = fs::read_to_string(repository.join("code.txt")).unwrap();
    assert_eq!(code, "mine");
    assert!(!undo.can_undo(&yard.commands));
}

#[test]
fn undoing_a_reply_keeps_what_the_person_edited_during_and_after_it() {
    let mut yard = Yard::new();
    let (chat, person) = (EditSource::agent(CHAT_SESSION), EditSource::Person);
    let mut undo = ReplyUndo::new(None, yard.folder.path().join("undo"));

    assert!(undo.prepare());
    undo.begin_reply(&mut yard.commands);
    move_to(&mut yard, &chat, POST, 7.0);
    move_to(&mut yard, &person, SECOND_LAMP, 40.0);
    move_to(&mut yard, &chat, FIRST_LAMP, 20.0);
    undo.end_reply(&mut yard.commands);
    move_to(&mut yard, &person, SECOND_LAMP, 41.0);

    assert!(undo.can_undo(&yard.commands));
    assert_eq!(take_back(&mut undo, &mut yard).problems, [""; 0]);
    let places = [POST, FIRST_LAMP, SECOND_LAMP].map(|uuid| yard.x_of(uuid));
    assert_eq!(places, [0.0, 2.0, 41.0]);
    assert!(!undo.can_undo(&yard.commands));

    // What the person moved on after the AI is not thrown away with the reply.
    assert!(undo.prepare());
    undo.begin_reply(&mut yard.commands);
    move_to(&mut yard, &chat, POST, 7.0);
    undo.end_reply(&mut yard.commands);
    move_to(&mut yard, &person, POST, 8.0);
    assert!(!undo.can_undo(&yard.commands));
    yard.undo();
    assert!(undo.can_undo(&yard.commands));
}

#[test]
fn the_undo_button_names_the_files_and_tells_the_ai() {
    let agent = json_object! {
        "id": "claude",
        "display_name": "Test Agent",
        "commands": plana_core::json::Json::Array(vec![vec![FAKE_AGENT, "--system-prompt"].into()]),
    };
    let mut chat = ChatYard::with(vec![agent], |folder, options| {
        let repository = folder.join("repository");
        make_repository(&repository);
        options.repository = Some(repository);
    });
    let code = chat.0.folder.path().join("repository/code.txt");
    chat.say("wait for me");
    chat.wait_until(|chat| chat.is_answering("wait for me"));
    assert!(chat.view().undo_disabled);
    fs::write(&code, "the AI's").unwrap();
    move_to(&mut chat.0, &EditSource::agent(CHAT_SESSION), POST, 7.0);
    chat.0.click("chat_button");
    chat.wait_until(|chat| !chat.view().undo_disabled);
    let tip = chat.view().undo_tip;
    assert!(tip.contains("1 entities, 1 files"), "{tip}");

    chat.0.click("chat_undo");
    assert!(chat.has_dialog());
    assert_eq!(fs::read_to_string(&code).unwrap(), "the AI's");
    chat.0.click("dialog_confirm");
    assert_eq!(fs::read_to_string(&code).unwrap(), "mine");
    assert_eq!(chat.0.x_of(POST), 0.0);
    chat.0.step(1);
    assert!(chat.view().undo_disabled);
    chat.say_and_wait("what now");
    assert!(chat.has_reached("undo: the person undid your previous reply ("));
}
