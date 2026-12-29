//! Building the engine from the Editor, and going on with the new code. What is built is a small program of its own,
//! which writes down how it was started; the game's library is that of the showcase.

use std::fs;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::AtomicBool;
use std::time::{Duration, Instant};

use plana_agent::EditSource;
use plana_core::json::Json;
use plana_core::json_object;
use plana_editor::panels::{CHAT_SESSION, ChatOptions};
use plana_editor::{EditorOptions, ProgramStart, RebuildOptions};
use plana_platform::disk::path_text;
use plana_platform::process::run_to_end;
use plana_runtime::game_library::{GameLibrary, library_file_name};

use crate::ai_chat::{ChatYard, chat_options, two_agents, write_agents};
use crate::ai_chat_undo::commit_all;
use crate::yard::{POST, YARD, Yard, place};

const PACKAGES: [&str; 2] = ["tiny_program", "tiny_game"];
const GAME: &str = "showcase";

fn write(checkout: &Path, path: &str, text: &str) {
    let file = checkout.join(path);
    fs::create_dir_all(file.parent().unwrap()).unwrap();
    fs::write(file, text).unwrap();
}
fn write_game(checkout: &Path, rule: &str) {
    let code = format!("pub fn rule() -> u32 {{ {rule} }}\n");
    write(checkout, "tiny_game/src/lib.rs", &code);
}
/// `comment` makes another program of it.
fn write_program(checkout: &Path, comment: &str) {
    let code = r#"
fn main() {
    println!("COMMENT");
    let program = std::env::current_exe().unwrap();
    let unfinished = program.with_file_name("next_editor.part");
    let arguments: Vec<_> = std::env::args().skip(1).collect();
    std::fs::write(&unfinished, arguments.join(" ")).unwrap();
    std::fs::rename(unfinished, program.with_file_name("next_editor.txt")).unwrap();
}
"#;
    let code = code.replace("COMMENT", comment);
    write(checkout, "tiny_program/src/main.rs", &code);
}
/// The program is not built before the returned file is deleted.
fn hold_build(checkout: &Path) -> PathBuf {
    let wait = r#"
fn main() {
    while std::path::Path::new("../hold_build").exists() {
        std::thread::sleep(std::time::Duration::from_millis(5));
    }
}
"#;
    write(checkout, "tiny_program/build.rs", wait);
    write(checkout, "hold_build", "");
    checkout.join("hold_build")
}
/// It is built, as that of a running Editor is.
fn make_checkout(checkout: &Path) {
    let workspace = "[workspace]\nresolver = \"3\"\nmembers = [\"tiny_program\", \"tiny_game\"]\n";
    write(checkout, "Cargo.toml", workspace);
    for package in PACKAGES {
        let manifest = format!("[package]\nname = \"{package}\"\nedition = \"2024\"\n");
        write(checkout, &format!("{package}/Cargo.toml"), &manifest);
    }
    write_program(checkout, "first");
    write_game(checkout, "1");
    let mut cargo = Command::new("cargo");
    cargo.arg("build").current_dir(checkout);
    run_to_end(cargo, &AtomicBool::new(false), || ()).unwrap();
}

/// The libraries that cargo built with this test, in a folder where the test may change them.
fn copy_game_library(folder: &Path) -> PathBuf {
    // The game last, as cargo links it.
    let names = ["plana_dylib", GAME].map(library_file_name);
    let test = std::env::current_exe().unwrap();
    let mut parents = test.ancestors();
    let built = parents.find(|parent| names.iter().all(|name| parent.join(name).is_file()));
    let built = built.expect("cargo builds the libraries with this test");
    fs::create_dir_all(folder).unwrap();
    for name in &names {
        fs::copy(built.join(name), folder.join(name)).unwrap();
    }
    folder.join(&names[1])
}

fn options(folder: &Path, options: &mut EditorOptions) {
    let program = format!("tiny_program{}", std::env::consts::EXE_SUFFIX);
    let start = ProgramStart {
        program: folder.join("checkout/target/debug").join(program),
        arguments: vec!["--editor".to_owned(), "--scene=old".to_owned()],
        agent_port: Some(4321),
        samples_folder: None,
        known_games: None,
    };
    write_agents(folder, two_agents());
    options.chat = Some(ChatOptions {
        repository: Some(folder.join("checkout")),
        connects_at_start: true,
        keeps_edits: true,
        ..chat_options(folder)
    });
    options.start = Some(start);
    options.rebuild = Some(RebuildOptions {
        outside_game: None,
        packages: PACKAGES.map(str::to_owned).to_vec(),
        game_library: None,
    });
}

impl ChatYard {
    fn in_checkout(change: impl FnOnce(&Path, &mut EditorOptions)) -> Self {
        let mut chat = Self(Yard::with_options(|folder, editor| {
            make_checkout(&folder.join("checkout"));
            options(folder, editor);
            change(folder, editor);
        }));
        chat.wait_until(Self::is_connected);
        chat
    }
    fn checkout(&self) -> PathBuf {
        self.0.folder.path().join("checkout")
    }
    fn ask_as_ai(&mut self, params: Json) {
        let source = EditSource::agent(CHAT_SESSION);
        let commands = &mut self.0.commands;
        commands
            .invoke("engine_rebuild_restart", &params, &source)
            .unwrap();
    }
    fn game(&self) -> Option<&str> {
        self.0.commands.runtime().game_name()
    }
    fn move_post(&mut self, x: f64) {
        let components = json_object! { "Transform": place(x, 0.0, 0.0) };
        let params = json_object! { "uuid": POST, "components": components };
        self.0.run("entity_patch", params);
        self.0.step(1);
    }
    /// How the Editor started the next one before it quit.
    fn wait_for_next_editor(&mut self) -> String {
        let end = Instant::now() + Duration::from_mins(1);
        let file = self.checkout().join("target/debug").join("next_editor.txt");
        while !self.0.commands.is_quit_requested() || !file.exists() {
            assert!(Instant::now() < end, "{:#?}", self.view());
            if !self.0.commands.is_quit_requested() {
                self.0.step(1);
            }
            std::thread::sleep(Duration::from_millis(5));
        }
        let arguments = fs::read_to_string(&file).unwrap();
        fs::remove_file(file).unwrap();
        arguments
    }
}

#[test]
fn new_game_code_takes_over_the_running_scene_and_the_ai_hears_of_it() {
    let mut chat = ChatYard::in_checkout(|folder, options| {
        let library = copy_game_library(&folder.join("library"));
        let (library, _) = GameLibrary::open(&library).unwrap();
        options.rebuild.as_mut().unwrap().game_library = Some(library);
    });
    let checkout = chat.checkout();
    chat.move_post(3.0);
    chat.0.select(&[POST]);

    write_game(&checkout, "no_such_name");
    chat.ask_as_ai(Json::object());
    chat.wait_until(|chat| chat.has_reached("The rebuild FAILED"));
    assert!(chat.has_reached("no_such_name"));
    assert!(!chat.has_reached("\u{1b}"), "colors are for a console");
    assert_eq!(chat.game(), None);

    write_game(&checkout, "2");
    chat.ask_as_ai(Json::object());
    const TAKEN: &str = "took over the new game code without a restart; everything carried over";
    chat.wait_until(|chat| chat.has_reached(TAKEN));
    assert_eq!(chat.game(), Some(GAME));
    assert_eq!(chat.0.x_of(POST), 3.0);
    assert_eq!(chat.0.selected(), [POST]);
    assert!(!chat.0.commands.is_quit_requested());

    let library = chat.0.folder.path().join("library");
    fs::remove_file(library.join(library_file_name(GAME))).unwrap();
    chat.ask_as_ai(Json::object());
    chat.wait_until(|chat| chat.has_reached("could NOT take over the new game code"));
    assert_eq!(chat.game(), Some(GAME));
    assert_eq!(chat.0.x_of(POST), 3.0);
}

#[test]
fn a_new_engine_takes_the_editors_place_and_goes_on_where_the_game_was() {
    let mut chat = ChatYard::in_checkout(|_, _| {});
    let process = std::process::id();
    let chat_folder = path_text(&chat.0.folder.path().join("ai_chat"));
    let passed_on = format!("--editor --agent-port 4321 --ai-chat-dir {chat_folder}");
    chat.move_post(3.0);
    write_program(&chat.checkout(), "second");
    let hold = hold_build(&chat.checkout());
    chat.ask_as_ai(Json::object());
    chat.0.step(1);
    chat.say("sent meanwhile");
    fs::remove_file(hold).unwrap();
    let next = chat.wait_for_next_editor();
    assert_eq!(next, format!("{passed_on} --after-restart {process}"));
    let log = chat.0.folder.path().join("ai_chat/rebuild.log");
    assert!(fs::read_to_string(log).unwrap().contains("tiny_program"));
    assert!(!chat.has_reached("sent meanwhile"));

    let mut chat = ChatYard(chat.0.reopen_with(options));
    chat.wait_until(|chat| chat.has_reached("where the game was; everything carried over"));
    chat.wait_until(|chat| chat.has_reached("sent meanwhile"));
    assert_eq!(chat.0.x_of(POST), 3.0);
    assert!(!chat.0.commands.runtime().scene_edits().is_empty());
    assert!(!chat.has_dialog(), "the edits are live, not offered");
    let kept = chat.0.folder.path().join("ai_chat/fast_restart.json");
    assert!(!kept.exists());

    write_program(&chat.checkout(), "third");
    chat.ask_as_ai(json_object! { "fresh": true });
    let next = chat.wait_for_next_editor();
    let fresh = format!("{passed_on} --scene {YARD} --after-restart {process}");
    assert_eq!(next, fresh);
    assert!(!kept.exists());
}

#[test]
fn a_game_that_cannot_go_on_offers_its_unsaved_edits() {
    let mut chat = ChatYard::in_checkout(|_, _| {});
    chat.move_post(3.0);
    write_program(&chat.checkout(), "second");
    chat.ask_as_ai(Json::object());
    chat.wait_for_next_editor();
    let kept = chat.0.folder.path().join("ai_chat/fast_restart.json");
    let text = fs::read_to_string(&kept).unwrap();
    let broken = text.replace("\"schema_version\"", "\"OtherVersion\"");
    assert_ne!(broken, text);
    fs::write(kept, broken).unwrap();

    let mut chat = ChatYard(chat.0.reopen_with(options));
    let news = "the game could not go on where it was";
    chat.wait_until(|chat| !chat.rows_with(news).is_empty());
    assert_eq!(chat.0.x_of(POST), 0.0);
    assert!(chat.has_dialog());
    chat.0.click("dialog_confirm");
    assert_eq!(chat.0.x_of(POST), 3.0);
    assert!(!chat.0.commands.runtime().scene_edits().is_empty());
}

#[test]
fn stop_ends_the_build_that_the_reply_asked_for() {
    let mut chat = ChatYard::in_checkout(|_, _| {});
    chat.say("wait for me");
    chat.wait_until(|chat| chat.is_answering("wait for me"));
    chat.ask_as_ai(Json::object());
    chat.0.step(5);
    chat.0.click("chat_button");
    chat.wait_until(ChatYard::is_connected);
    let stopped = "Build stopped; the game goes on with the code it has";
    assert_eq!(chat.rows_with(stopped).len(), 1);
    chat.say("next");
    chat.wait_until(|chat| chat.has_reached("rebuild: the person stopped it"));
    assert!(!chat.0.commands.is_quit_requested());
}

#[test]
fn an_editor_that_cannot_be_built_says_so() {
    let mut chat = ChatYard::new();
    chat.ask_as_ai(Json::object());
    chat.0.step(2);
    let answer = "Rebuild and restart needs a program inside the engine repository's target folder";
    assert_eq!(chat.rows_with(answer).len(), 1);
}

#[test]
fn code_that_undo_puts_back_is_built_again() {
    let mut chat = ChatYard::in_checkout(|folder, _| {
        let checkout = folder.join("checkout");
        write(&checkout, ".gitignore", "/target/\n");
        commit_all(&checkout);
    });
    let code = chat.checkout().join("tiny_game/src/lib.rs");
    let before = fs::read_to_string(&code).unwrap();
    chat.say("wait for me");
    chat.wait_until(|chat| chat.is_answering("wait for me"));
    write_game(&chat.checkout(), "2");
    chat.0.click("chat_button");
    chat.wait_until(|chat| !chat.view().undo_disabled);
    chat.0.click("chat_undo");
    chat.0.click("dialog_confirm");
    assert_eq!(fs::read_to_string(&code).unwrap(), before);

    // Its game is part of the program, so the Editor starts again, and the AI hears of the undo then.
    chat.wait_for_next_editor();
    let mut chat = ChatYard(chat.0.reopen_with(options));
    chat.wait_until(|chat| chat.has_reached("undo: the person undid your previous reply ("));
}
