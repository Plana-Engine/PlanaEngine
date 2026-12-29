//! Prefabs and particle effects open by themselves, each in one Editor window at a time across every Editor on this
//! computer.

use std::collections::BTreeMap;
use std::ffi::{OsStr, OsString};
use std::path::{Path, PathBuf};
use std::process::Command;

use log::warn;
use plana_agent::unsaved::{UnsavedWork, WorkLostBy};
use plana_core::asset_path::SCENE_SUFFIX;
use plana_core::error::{ErrorCode, Result};
use plana_core::hash::hash_bytes64;
use plana_core::names::file_name;
use plana_platform::disk::{ExclusiveFileLock, write_file_atomic};
use plana_platform::process::launch;
use plana_runtime::runtime::Runtime;

use crate::content_kind::describe_file_name;
use crate::context::EditorContext;
use crate::names::UNSAVED_MARK;

/// Longer than a new Editor takes to load its file and to leave its note.
const LONGEST_START_SEC: f64 = 15.0;
const LOOK_INTERVAL_SEC: f64 = 0.25;

/// What tells the Editors on this computer about one content file.
struct WindowNotes {
    /// Held by the window that has the file open.
    lock: PathBuf,
    /// Left by that window once it has loaded the file.
    loaded: PathBuf,
    /// Asks that window to come to the front.
    raise: PathBuf,
}

impl WindowNotes {
    fn of(runtime: &Runtime, path: &str) -> Self {
        let file = runtime.files().find_loose_file(path).unwrap_or_default();
        let name = hash_bytes64(file.as_os_str().as_encoded_bytes());
        let folder = std::env::temp_dir().join("plana_open_files");
        let note = |kind| folder.join(format!("{name:016x}.{kind}"));
        Self {
            lock: note("lock"),
            loaded: note("loaded"),
            raise: note("raise"),
        }
    }
    fn is_open_somewhere(&self) -> bool {
        let lock = ExclusiveFileLock::try_acquire(&self.lock);
        lock.is_err_and(|error| error.code == ErrorCode::Refused)
    }
}

fn leave(note: &Path) {
    if let Err(error) = write_file_atomic(note, &[]) {
        warn!("Another Editor window is not told: {}", error.message);
    }
}
fn take(note: &Path) -> bool {
    std::fs::remove_file(note).is_ok()
}

/// With them another run of the program finds the content of the open game, or that of `other_game`.
pub fn content_arguments(runtime: &Runtime, other_game: Option<&str>) -> Vec<OsString> {
    let files = &runtime.config().files;
    let own_folder = files.game_folder.as_deref().and_then(Path::to_str);
    let own_game = own_folder.or_else(|| runtime.game_name());
    let options = [
        ("--game", other_game.or(own_game).map(OsStr::new)),
        (
            "--content-root",
            files.content_root.as_deref().map(Path::as_os_str),
        ),
        (
            "--game-content-root",
            files
                .game_content_root
                .as_deref()
                .filter(|_| other_game.is_none())
                .map(Path::as_os_str),
        ),
    ];
    let given = options
        .into_iter()
        .filter_map(|(option, value)| Some([option.into(), value?.to_owned()]));
    given.flatten().collect()
}

/// A second Editor with only this file open: the content folders of this one, but its own window and agent port.
pub fn file_window_arguments(runtime: &Runtime, path: &str) -> Vec<OsString> {
    let mut arguments: Vec<OsString> = ["--editor", "--scene", path].map(OsString::from).into();
    arguments.extend(content_arguments(runtime, None));
    arguments.extend(["--width", "1440", "--height", "900"].map(OsString::from));
    arguments
}

#[derive(Default)]
pub struct FileWindows {
    /// The program of a new window. `None` starts the one that runs.
    program: Option<PathBuf>,
    /// What the title of this window names. `None` before the first look.
    titled: Option<(Option<String>, bool)>,
    /// While the open prefab or effect is this window's.
    open_mark: Option<(WindowNotes, ExclusiveFileLock)>,
    /// When the windows were started that have not loaded their file yet.
    started_at_sec: BTreeMap<String, f64>,
    next_look_sec: f64,
}

impl FileWindows {
    pub(crate) fn new(program: Option<PathBuf>) -> Self {
        Self {
            program,
            ..Self::default()
        }
    }

    fn start(&self, runtime: &Runtime, path: &str) -> Result<()> {
        let program = match &self.program {
            Some(program) => program.clone(),
            None => std::env::current_exe().unwrap_or_default(),
        };
        let mut command = Command::new(program);
        command.args(file_window_arguments(runtime, path));
        launch(command).map(|_| ())
    }
}

pub(crate) fn is_open_in_a_window(runtime: &Runtime, path: &str) -> bool {
    WindowNotes::of(runtime, path).is_open_somewhere()
}

impl EditorContext<'_> {
    /// Opens a scene here, and a prefab or an effect in a window of its own.
    pub(crate) fn open_file(&mut self, path: &str) {
        if path.ends_with(SCENE_SUFFIX) {
            self.pick_scene(path);
        } else {
            self.open_file_window(path);
        }
    }

    pub(crate) fn open_file_window(&mut self, path: &str) {
        let notes = WindowNotes::of(self.runtime(), path);
        let is_starting = self.file_windows.started_at_sec.contains_key(path);
        if is_starting && !notes.loaded.exists() {
            self.say_with("editor.content.opening_already", [("path", path.into())]);
            return;
        }
        let name = [("name", describe_file_name(path).into())];
        if notes.is_open_somewhere() {
            leave(&notes.raise);
            self.say_with("editor.content.shown_already", name);
            return;
        }
        take(&notes.loaded);
        match self.file_windows.start(self.commands.runtime(), path) {
            Ok(()) => {
                let now_sec = self.desk.now_sec;
                let started = &mut self.file_windows.started_at_sec;
                started.insert(path.to_owned(), now_sec);
                self.say_with("editor.content.opening", name);
            }
            Err(error) => self.show_error(error.message),
        }
    }

    /// In every frame: names this window after its file, and looks at what the other windows left.
    pub(crate) fn update_file_windows(&mut self) {
        self.show_file_in_title();
        let now_sec = self.desk.now_sec;
        if now_sec < self.file_windows.next_look_sec {
            return;
        }
        self.file_windows.next_look_sec = now_sec + LOOK_INTERVAL_SEC;
        if let Some((notes, _)) = &self.file_windows.open_mark
            && take(&notes.raise)
        {
            self.commands.runtime_mut().platform().raise_window();
        }
        let mut failed = Vec::new();
        let runtime = self.commands.runtime();
        self.file_windows.started_at_sec.retain(|path, at_sec| {
            if WindowNotes::of(runtime, path).loaded.exists() {
                return false;
            }
            let still_starts = now_sec - *at_sec < LONGEST_START_SEC;
            if !still_starts {
                failed.push(path.clone());
            }
            still_starts
        });
        for path in failed {
            let name = [("name", describe_file_name(&path).into())];
            self.show_error(self.text_with("editor.content.not_opened", name));
        }
    }

    fn show_file_in_title(&mut self) {
        let runtime = self.runtime();
        let path = runtime.scene_path().map(str::to_owned);
        let is_unsaved = !UnsavedWork::find(runtime, WorkLostBy::OpeningAnotherScene).is_empty();
        let titled = Some((path.clone(), is_unsaved));
        if titled == self.file_windows.titled {
            return;
        }
        let before = std::mem::replace(&mut self.file_windows.titled, titled);
        let name = path.as_deref().map_or_else(
            || self.text("editor.outliner.no_scene"),
            |path| file_name(path).to_owned(),
        );
        let mark = if is_unsaved { UNSAVED_MARK } else { "" };
        let title = format!("{name}{mark} - Plana Editor");
        self.runtime_mut().platform().set_window_title(&title);
        if before.is_none_or(|(before, _)| before != path) {
            self.mark_open_file(path.as_deref());
        }
    }

    /// Only one window has a prefab or an effect open. This one closes it again when another was first.
    fn mark_open_file(&mut self, path: Option<&str>) {
        self.file_windows.open_mark = None;
        let is_open_by_itself = self.runtime().is_preview_stage_shown();
        let Some(path) = path.filter(|_| is_open_by_itself) else {
            return;
        };
        let notes = WindowNotes::of(self.runtime(), path);
        match ExclusiveFileLock::try_acquire(&notes.lock) {
            Ok(lock) => {
                take(&notes.raise);
                leave(&notes.loaded);
                self.file_windows.open_mark = Some((notes, lock));
            }
            Err(error) if error.code == ErrorCode::Refused => {
                let closed = self.runtime_mut().open_empty_scene("empty");
                if let Err(error) = closed {
                    warn!("'{path}' stays open in two windows: {}", error.message);
                }
                let text = self.text_with("editor.content.open_already", [("path", path.into())]);
                self.show_error(text);
            }
            Err(error) => warn!("'{path}' is not marked as open: {}", error.message),
        }
    }
}
