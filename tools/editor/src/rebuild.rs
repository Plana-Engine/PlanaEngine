//! Builds the engine again after its code changed, and goes on with the new code: in the world that runs when only
//! the game changed, in a new process when the engine did.

use std::path::{Path, PathBuf};
use std::process::Command;
use std::time::{Instant, SystemTime, UNIX_EPOCH};

use log::{info, warn};
use plana_agent::ai_chat::entries::EntryKind;
use plana_agent::ai_chat::restart::{
    CameBack, RestartNote, build_failed_message, swap_failed_message, swap_message,
};
use plana_agent::editor_commands::RebuildRestart;
use plana_core::error::Result;
use plana_platform::disk::{path_text, write_file_atomic};
use plana_platform::process::launch;
use plana_runtime::game_build::{BuildOutcome, FinishedBuild, GameBuild, OutsideBuild};
use plana_runtime::game_library::GameLibrary;
use plana_runtime::runtime::Runtime;

use crate::context::EditorContext;
use crate::next_run::ProgramStart;
use crate::panels::{AiChat, ChatFolder};

pub struct RebuildOptions {
    /// Those of cargo that make the program and its game.
    pub packages: Vec<String>,
    /// `None` when the next code of the game is in no file that this program could load again.
    pub game_library: Option<GameLibrary>,
    /// The folder of a game that lies outside the engine's: only the game is built then.
    pub outside_game: Option<PathBuf>,
}

struct Builder {
    options: RebuildOptions,
    start: ProgramStart,
    build: GameBuild,
}

#[derive(Default)]
pub struct Rebuild {
    /// `None` when this program cannot be built.
    builder: Option<Builder>,
    /// Waits for the end of the AI's reply.
    requested: Option<RebuildRestart>,
    building: Option<RebuildRestart>,
    /// How it went, for the AI.
    news: Option<String>,
}

impl Rebuild {
    pub(crate) fn new(options: Option<RebuildOptions>, start: Option<&ProgramStart>) -> Self {
        let builder = options.zip(start).map(|(options, start)| Builder {
            options,
            build: GameBuild::new(&start.program),
            start: start.clone(),
        });
        Self {
            builder,
            ..Self::default()
        }
    }

    pub fn request(&mut self, restart: RebuildRestart) {
        self.requested = Some(restart);
    }
    /// New code waits for the reply's end, or is being built.
    pub fn is_pending(&self) -> bool {
        self.requested.is_some() || self.building.is_some()
    }
    /// The game goes on with the code it has.
    pub fn cancel(&mut self) {
        self.requested = None;
        self.building = None;
        if let Some(builder) = &mut self.builder {
            builder.build.cancel();
        }
    }
    pub(crate) fn take_news(&mut self) -> Option<String> {
        self.news.take()
    }
}

/// At the start of every frame, so that no part of a frame meets a world of other code than the part before it.
pub(crate) fn update(cx: &mut EditorContext, chat: &mut AiChat) {
    if let Some(asked) = cx.commands.requested_rebuild_restart() {
        cx.rebuild.request(asked);
        chat.add_note(EntryKind::Status, cx.text("editor.chat.rebuild_waits"));
    }
    if cx.rebuild.building.is_none()
        && !chat.is_reply_open()
        && let Some(asked) = cx.rebuild.requested.take()
        && start_build(cx, chat)
    {
        cx.rebuild.building = Some(asked);
    }
    // The drag holds entities of this world.
    if cx.drag.is_going() {
        return;
    }
    let builder = cx.rebuild.builder.as_mut();
    if let Some(finished) = builder.and_then(|builder| builder.build.take_result())
        && let Some(asked) = cx.rebuild.building.take()
    {
        finish_build(cx, chat, asked, &finished);
    }
}

fn start_build(cx: &mut EditorContext, chat: &mut AiChat) -> bool {
    let outside = cx.rebuild.builder.as_ref();
    let outside = outside.and_then(|builder| builder.options.outside_game.clone());
    let place = outside.as_deref().or(chat.repository());
    let (Some(builder), Some(repository)) = (&mut cx.rebuild.builder, place) else {
        let text = cx.text("editor.chat.rebuild_needs_repository");
        chat.add_note(EntryKind::Error, text);
        return false;
    };
    let packages = builder.options.packages.iter().map(String::as_str);
    let packages: Vec<_> = packages.collect();
    let started = if outside.is_some() {
        builder
            .build
            .start_outside(repository, OutsideBuild::Making)
    } else {
        builder.build.start(repository, &packages)
    };
    match started {
        Ok(()) => {
            chat.add_note(EntryKind::Status, cx.text("editor.chat.building"));
            true
        }
        Err(error) => {
            add_failure(cx, chat, "editor.chat.rebuild_failed", error.message);
            false
        }
    }
}

fn add_failure(cx: &EditorContext, chat: &mut AiChat, text: &str, reason: String) {
    let text = cx.text_with(text, [("reason", reason.into())]);
    chat.add_note(EntryKind::Error, text);
}

fn finish_build(
    cx: &mut EditorContext,
    chat: &mut AiChat,
    asked: RebuildRestart,
    build: &FinishedBuild,
) {
    if let Some(folder) = chat.folder()
        && let Err(error) = write_file_atomic(&folder.build_log_file(), build.output.as_bytes())
    {
        warn!("The output of the build is not kept: {}", error.message);
    }
    if build.outcome == BuildOutcome::Failed {
        cx.rebuild.news = Some(build_failed_message(&build.output, build.build_sec));
        return;
    }
    let builder = cx.rebuild.builder.as_ref();
    let library = builder.and_then(|builder| builder.options.game_library.as_ref());
    let can_swap = build.outcome == BuildOutcome::GameOnly && asked == RebuildRestart::GoOn;
    match library.filter(|_| can_swap) {
        Some(library) => {
            let news = swap_game(library, cx.commands.runtime_mut(), build.build_sec);
            cx.rebuild.news = Some(news);
        }
        None => restart(cx, chat, asked, build.build_sec),
    }
}

fn swap_game(library: &GameLibrary, runtime: &mut Runtime, build_sec: f64) -> String {
    let start = Instant::now();
    match library.reload(runtime) {
        Ok(dropped) => {
            let swap_ms = start.elapsed().as_secs_f64() * 1000.0;
            info!(
                "The new game code runs: build {build_sec:.1} s, swap {swap_ms:.0} ms, {} dropped",
                dropped.len()
            );
            swap_message(build_sec, swap_ms, &dropped)
        }
        Err(error) => swap_failed_message(&error.message),
    }
}

/// Starts the program that was built, and ends this one.
fn restart(cx: &mut EditorContext, chat: &mut AiChat, asked: RebuildRestart, build_sec: f64) {
    let (Some(builder), Some(folder)) = (&cx.rebuild.builder, chat.folder()) else {
        return;
    };
    let start = builder.start.clone();
    let (chat_folder, note_file) = (folder.path().to_owned(), folder.restart_file());
    let game_file = folder.fast_restart_file();

    let runtime = cx.commands.runtime_mut();
    let scene = runtime.scene_path().map(str::to_owned);
    let kept = match asked {
        RebuildRestart::GoOn => Some(runtime.write_fast_restart(&path_text(&game_file))),
        RebuildRestart::Fresh => None,
    };
    let goes_on = matches!(kept, Some(Ok(())));
    if let Some(Err(error)) = kept {
        add_failure(cx, chat, "editor.chat.restart_from_file", error.message);
    }
    let opened_scene = scene.as_deref().filter(|_| !goes_on);
    let next = start.after_restart(&chat_folder, opened_scene, std::process::id());
    let note = RestartNote {
        fast_restart: goes_on.then(|| game_file.clone()),
        build_sec,
        launched_unix_ms: unix_ms(),
        person_messages: chat.waiting_person_messages(),
        scene,
    };
    let mut command = Command::new(&next.program);
    command.args(&next.arguments);
    if let Err(error) = note.write(&note_file).and_then(|()| launch(command)) {
        _ = std::fs::remove_file(&game_file);
        _ = std::fs::remove_file(&note_file);
        add_failure(cx, chat, "editor.chat.restart_failed", error.message);
        return;
    }
    info!("Quitting for the engine that was built");
    chat.keep_for_next_run(cx.shell);
    chat.close(cx);
    cx.commands.leave_unsaved_edits_for_next_run();
    cx.commands.request_quit();
}

fn unix_ms() -> i64 {
    let now = SystemTime::now().duration_since(UNIX_EPOCH);
    now.map_or(0, |now| now.as_millis() as i64)
}

/// What the engine left that restarted into this one.
pub(crate) struct Restarted {
    pub note: RestartNote,
    pub came_back: CameBack,
}

impl Restarted {
    /// The game is where it was, with its unsaved edits.
    pub fn went_on(&self) -> bool {
        self.note.fast_restart.is_some() && self.came_back.game.is_ok()
    }
}

/// Goes on with the game of the engine that restarted into this one. `None` when none did.
pub(crate) fn come_back(
    runtime: &mut Runtime,
    folder: &ChatFolder,
    old_engine_was_stopped: bool,
) -> Result<Option<Restarted>> {
    let Some(note) = RestartNote::take(&folder.restart_file())? else {
        return Ok(None);
    };
    let start = Instant::now();
    let start_sec = (unix_ms() - note.launched_unix_ms) as f64 / 1000.0;
    let game = match &note.fast_restart {
        Some(file) => load_game(runtime, file, note.scene.as_deref()),
        None => Ok(Vec::new()),
    };
    let came_back = CameBack {
        start_sec,
        restore_ms: start.elapsed().as_secs_f64() * 1000.0,
        game,
        old_engine_was_stopped,
    };
    info!(
        "Came back after a build of {:.0} s: start {:.1} s, restore {:.0} ms",
        note.build_sec, came_back.start_sec, came_back.restore_ms
    );
    Ok(Some(Restarted { note, came_back }))
}

/// When the game cannot go on, its scene opens from the file.
fn load_game(
    runtime: &mut Runtime,
    file: &Path,
    scene: Option<&str>,
) -> std::result::Result<Vec<String>, String> {
    let loaded = runtime.load_fast_restart(&path_text(file));
    _ = std::fs::remove_file(file);
    loaded.map_err(|error| {
        let mut reason = error.message;
        if let Some(scene) = scene
            && let Err(error) = runtime.load_scene(scene)
        {
            reason += &format!("; the scene did not load either: {}", error.message);
        }
        reason
    })
}
