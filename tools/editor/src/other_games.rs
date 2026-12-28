//! Opens a scene of another game: in a new Editor with that game, which takes the place of this one.

use std::path::Path;
use std::process::Command;
use std::time::Duration;

use log::info;
use plana_agent::unsaved::WorkLostBy;
use plana_core::bail;
use plana_core::error::Result;
use plana_core::files::Files as _;
use plana_core::json::Json;
use plana_platform::disk::{path_text, read_file};
use plana_platform::file_system::{Access, FileSystem};
use plana_platform::process::{launch, stop_process, wait_for_process_exit};
use plana_runtime::game_library::library_file_name;

use crate::context::EditorContext;
use crate::dialogs::{Dialog, DialogState, EditorDialog, Next};
use crate::names::SCENE_SUFFIX;
use crate::next_run::take_over_mark;
use crate::panels::Panels;

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct GameScene {
    /// Its name in the samples folder, or the folder of one that lies elsewhere.
    pub game: String,
    pub path: String,
}

impl GameScene {
    fn is_outside(&self) -> bool {
        Path::new(&self.game).is_absolute()
    }
}

/// The scenes of every game in the folder but the open one.
pub fn list_scenes_of_other_games(games: &Path, open: Option<&str>) -> Vec<GameScene> {
    let folders = std::fs::read_dir(games).into_iter().flatten().flatten();
    let names = folders.map(|folder| folder.file_name().to_string_lossy().into_owned());
    let mut names: Vec<_> = names.filter(|name| Some(name.as_str()) != open).collect();
    names.sort();
    let mut scenes = Vec::new();
    for game in names {
        let mut files = FileSystem::default();
        let content = games.join(&game).join("content");
        files.mount_folder("game", &content, 0, Access::ReadOnly);
        let paths = files.list_files("game://scenes", SCENE_SUFFIX, true);
        scenes.extend(paths.into_iter().map(|path| GameScene {
            game: game.clone(),
            path,
        }));
    }
    scenes
}

/// Asks whether to reopen the scene in its game, and waits for the new Editor.
pub(crate) struct Reopen {
    scene: GameScene,
    /// The new Editor, until it takes over.
    started: Option<u32>,
}

impl Reopen {
    pub(crate) fn new(scene: GameScene) -> Self {
        Self {
            scene,
            started: None,
        }
    }

    /// `None` when nothing stands in the way.
    fn find_obstacle(&self, cx: &EditorContext) -> Option<String> {
        // The new Editor builds it, and says what is wrong with it.
        if self.scene.is_outside() {
            return None;
        }
        let game = &self.scene.game;
        let start = cx.program_start;
        let games = start.and_then(|start| start.samples_folder.as_ref());
        let (Some(start), true) = (start, games.is_some_and(|games| games.join(game).is_dir()))
        else {
            let module = [("module", game.as_str().into())];
            return Some(cx.text_with("editor.handoff.no_project", module));
        };
        let library = start.program.with_file_name(library_file_name(game));
        let path = [("path", path_text(&library).into())];
        (!library.is_file()).then(|| cx.text_with("editor.handoff.not_built", path))
    }

    fn start(&self, cx: &EditorContext) -> Result<Option<u32>> {
        let Some(start) = cx.program_start else {
            return Ok(None);
        };
        let GameScene { game, path } = &self.scene;
        let next = start.in_other_game(game, path, std::process::id());
        let mut command = Command::new(&next.program);
        command.args(&next.arguments);
        info!("'{path}' is of the game '{game}': another Editor opens it and takes over");
        launch(command).map(Some)
    }

    fn reopen(mut self, cx: &mut EditorContext, panels: &mut Panels) {
        let started = self.start(cx);
        let error = started.as_ref().err().map(|error| error.message.clone());
        self.started = started.ok().flatten();
        panels.dialog.open(cx, Box::new(self), error);
    }
}

impl Dialog for Reopen {
    fn show(&self, cx: &EditorContext, _state: &DialogState, view: &mut EditorDialog) {
        let GameScene { game, path } = &self.scene;
        view.title = cx.text("editor.dialog.handoff_title");
        view.confirm = cx.text("editor.dialog.ok");
        view.add_line(format!("'{path}'"));
        if !self.scene.is_outside() {
            let module = [("module", game.as_str().into())];
            view.add_line(cx.text_with("editor.dialog.handoff_module", module));
        }
        let obstacle = self.find_obstacle(cx);
        view.show_confirm = obstacle.is_none() && self.started.is_none();
        if let Some(reason) = obstacle {
            let reason = [("reason", reason.into())];
            let failed = cx.text_with("editor.dialog.handoff_failed", reason);
            view.add_styled_line(failed, "editor_error");
            return;
        }
        let text = if self.started.is_some() {
            "editor.handoff.reopening"
        } else {
            "editor.dialog.handoff_program"
        };
        view.add_line(cx.text_with(text, [("program", game.as_str().into())]));
    }

    fn confirm(&mut self, cx: &mut EditorContext, _state: &mut DialogState) -> Next {
        cx.reopen_in(self.scene.clone());
        Next::Close
    }

    fn cancel(&mut self, _cx: &mut EditorContext) {
        if let Some(started) = self.started.take() {
            stop_process(started);
            _ = std::fs::remove_file(take_over_mark(std::process::id(), started));
        }
    }

    fn update(&mut self, cx: &mut EditorContext, state: &mut DialogState) -> Next {
        let Some(started) = self.started else {
            return Next::Stay;
        };
        let mark = take_over_mark(std::process::id(), started);
        if std::fs::remove_file(mark).is_ok() {
            // What to do with unsaved work was asked before the new one started.
            cx.runtime_mut().platform().request_quit();
            return Next::Close;
        }
        if wait_for_process_exit(started, Duration::ZERO) {
            self.started = None;
            return state.fail(cx.text("editor.handoff.program_ended"));
        }
        Next::Stay
    }
}

impl EditorContext<'_> {
    /// A new Editor with that game takes the place of this one, once the person said what to do with unsaved work.
    pub(crate) fn reopen_in(&mut self, scene: GameScene) {
        self.ask_about_unsaved(WorkLostBy::Quitting, move |cx, panels| {
            Reopen::new(scene).reopen(cx, panels);
        });
    }
    /// The game that the scene needs, when it is not the open one.
    pub(crate) fn find_other_game_of(&self, path: &str) -> Option<GameScene> {
        let scene = self.runtime().files().read_json(path).ok()?;
        let game = scene.get("required_game_module").and_then(Json::as_str)?;
        let is_other = !game.is_empty() && self.runtime().game_name() != Some(game);
        is_other.then(|| GameScene {
            game: game.to_owned(),
            path: path.to_owned(),
        })
    }
    /// Fails also when the game is not built, as nothing can open the scene then.
    pub(crate) fn read_scene_of_other_game(&self, scene: &GameScene) -> Result<Vec<u8>> {
        let start = self.program_start.and_then(|start| {
            let library = start.program.with_file_name(library_file_name(&scene.game));
            start.samples_folder.as_ref().filter(|_| library.is_file())
        });
        let Some(games) = start else {
            bail!("the game '{}' is not built", scene.game);
        };
        let content = games.join(&scene.game).join("content");
        read_file(&content.join(scene.path.trim_start_matches("game://")))
    }
    pub(crate) fn scenes_of_other_games(&self) -> Vec<GameScene> {
        let games = self
            .program_start
            .and_then(|start| start.samples_folder.as_ref());
        games.map_or_else(Vec::new, |games| {
            list_scenes_of_other_games(games, self.runtime().game_name())
        })
    }
}
