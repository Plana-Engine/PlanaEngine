//! File > New Game, Open Game Folder and Package Game. The program of the Editor does the work
//! (`plana --new-game`, `--package`), as it does for the launcher.

use std::path::{Path, PathBuf};
use std::process::Command;

use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::string_id::StringId;
use plana_platform::disk::{path_text, read_json_file};
use plana_platform::known_games::{default_list_file, read_known_games};
use plana_platform::process::{ChildProcess, FinishedProcess};

use crate::context::EditorContext;
use crate::dialogs::{Dialog, DialogState, EditorDialog, Next};
use crate::other_games::GameScene;

const PROJECT_FILE: &str = "plana_project.json";
const NEW_GAME: &str = "my_game";

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FolderTask {
    MakeGame,
    OpenGame,
    PackageGame,
}

/// What `--game` of this program says.
pub(crate) fn find_opened_game(cx: &EditorContext) -> Option<String> {
    cx.program_start?.opened_game().map(str::to_owned)
}

/// Asks for a folder, with the system's dialog over its own.
pub struct GameFolderDialog {
    task: FolderTask,
    /// The game that is packaged.
    game: String,
    running: Option<ChildProcess>,
}

impl GameFolderDialog {
    pub fn new(task: FolderTask) -> Self {
        Self {
            task,
            game: String::new(),
            running: None,
        }
    }

    /// The new folder in the one that the person picked.
    fn new_folder_in(&self, cx: &EditorContext, picked: &Path) -> PathBuf {
        let name = match self.task {
            FolderTask::MakeGame => NEW_GAME,
            FolderTask::PackageGame => cx.runtime().game_name().unwrap_or(NEW_GAME),
            FolderTask::OpenGame => return picked.to_owned(),
        };
        let mut folder = picked.join(name);
        let mut number = 2;
        while folder.exists() {
            folder = picked.join(format!("{name}_{number}"));
            number += 1;
        }
        folder
    }

    fn start_program(&mut self, cx: &EditorContext, folder: &Path) -> Result<()> {
        let Some(start) = cx.program_start else {
            return Ok(());
        };
        let mut command = Command::new(&start.program);
        match self.task {
            FolderTask::MakeGame => _ = command.arg("--new-game").arg(folder),
            FolderTask::PackageGame => {
                command.args(["--game", &self.game]);
                command.arg("--package").arg(folder);
            }
            FolderTask::OpenGame => return Ok(()),
        }
        let mut process = ChildProcess::start(command)?;
        process.close_input();
        self.running = Some(process);
        Ok(())
    }
}

/// Where the last game lies, or else in the person's own folder.
fn usual_place() -> PathBuf {
    let known = default_list_file().map(|file| read_known_games(&file));
    let last = known.and_then(|games| Some(games.first()?.parent()?.to_owned()));
    let home = || Some(std::env::home_dir()?.join("PlanaGames"));
    last.or_else(home).unwrap_or_default()
}

/// The first scene of the game in this folder.
fn read_first_scene(game: &Path) -> Option<GameScene> {
    let project = read_json_file(&game.join(PROJECT_FILE)).ok()?;
    let scene = project.get("default_scene").and_then(Json::as_str)?;
    Some(GameScene {
        game: path_text(game),
        path: scene.to_owned(),
    })
}

impl Dialog for GameFolderDialog {
    fn start(&mut self, cx: &mut EditorContext, state: &mut DialogState) {
        self.game = find_opened_game(cx).unwrap_or_default();
        let place = usual_place();
        if self.task == FolderTask::MakeGame {
            state.text = path_text(&self.new_folder_in(cx, &place));
        }
        let window = cx.runtime_mut().platform();
        // One that was picked for a dialog that is gone.
        _ = window.take_picked_folder();
        window.show_open_folder_dialog();
    }

    fn show(&self, cx: &EditorContext, state: &DialogState, view: &mut EditorDialog) {
        let (title, line, confirm, working) = match self.task {
            FolderTask::MakeGame => (
                "editor.dialog.new_game",
                "editor.dialog.new_game_folder",
                "editor.dialog.make",
                "editor.dialog.making_game",
            ),
            FolderTask::OpenGame => (
                "editor.dialog.open_game",
                "editor.dialog.open_game_folder",
                "editor.dialog.ok",
                "editor.dialog.open_game_note",
            ),
            FolderTask::PackageGame => (
                "editor.dialog.package_game",
                "editor.dialog.package_game_folder",
                "editor.dialog.package",
                "editor.dialog.packaging",
            ),
        };
        let is_running = self.running.is_some();
        view.title = cx.text(title);
        view.hint = StringId::new("editor.dialog.game_folder_hint");
        view.add_line(cx.text(line));
        view.show_field = !is_running;
        view.show_confirm = true;
        view.confirm = cx.text(confirm);
        view.confirm_disabled = is_running || !Path::new(state.text.trim()).is_absolute();
        if is_running {
            view.add_styled_line(cx.text(working), "editor_question");
        } else if self.task != FolderTask::PackageGame {
            let note = cx.text("editor.dialog.open_game_note");
            view.add_styled_line(note, "editor_muted");
        }
    }

    fn confirm(&mut self, cx: &mut EditorContext, state: &mut DialogState) -> Next {
        state.error = None;
        let folder = PathBuf::from(state.text.trim());
        if self.task != FolderTask::OpenGame {
            return match self.start_program(cx, &folder) {
                Ok(()) => Next::Stay,
                Err(error) => state.fail(error.message),
            };
        }
        let Some(scene) = read_first_scene(&folder) else {
            return state.fail(cx.text("editor.dialog.no_game_there"));
        };
        cx.reopen_in(scene);
        Next::Close
    }

    fn update(&mut self, cx: &mut EditorContext, state: &mut DialogState) -> Next {
        if let Some(picked) = cx.runtime_mut().platform().take_picked_folder()
            && self.running.is_none()
        {
            state.text = path_text(&self.new_folder_in(cx, Path::new(&picked)));
        }
        let Some(process) = &mut self.running else {
            return Next::Stay;
        };
        let Some(exit_code) = process.exit_code() else {
            return Next::Stay;
        };
        let done = FinishedProcess {
            exit_code,
            output_lines: process.take_output_lines(),
            error_lines: process.take_error_lines(),
        };
        self.running = None;
        if exit_code != 0 {
            return state.fail(done.engine_error());
        }
        let folder = PathBuf::from(state.text.trim());
        if self.task == FolderTask::PackageGame {
            let path = [("path", path_text(&folder).into())];
            cx.say_with("editor.status.packaged", path);
        } else if let Some(scene) = read_first_scene(&folder) {
            cx.reopen_in(scene);
        }
        Next::Close
    }
}
