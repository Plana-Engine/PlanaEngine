//! Builds the engine again after its code changed, and goes on with the new code.

use std::path::Path;
use std::time::{Instant, SystemTime, UNIX_EPOCH};

use log::info;

use plana_agent::ai_chat::entries::EntryKind;
use plana_agent::ai_chat::restart::{CameBack, RestartNote};
use plana_agent::editor_commands::RebuildRestart;
use plana_core::error::Result;
use plana_platform::disk::path_text;
use plana_runtime::runtime::Runtime;

use crate::context::EditorContext;
use crate::panels::AiChat;

#[derive(Default)]
pub struct Rebuild {
    /// Waits for the end of the AI's reply.
    requested: Option<RebuildRestart>,
}

impl Rebuild {
    pub fn request(&mut self, restart: RebuildRestart) {
        self.requested = Some(restart);
    }
    /// New code waits for the reply's end, is being built or is about to be taken over.
    pub fn is_pending(&self) -> bool {
        self.requested.is_some()
    }
    /// The game goes on with the code it has.
    pub fn cancel(&mut self) {
        self.requested = None;
    }
}

/// In every frame.
pub(crate) fn update(cx: &mut EditorContext, chat: &mut AiChat) {
    if let Some(asked) = cx.commands.requested_rebuild_restart() {
        cx.rebuild.request(asked);
        chat.add_note(EntryKind::Status, cx.text("editor.chat.rebuild_waits"));
    }
    if chat.is_reply_open() || cx.rebuild.requested.take().is_none() {
        return;
    }
    // No build starts from the Editor yet, so a person has to do it.
    let text = cx.text("editor.chat.rebuild_needs_repository");
    chat.add_note(EntryKind::Error, text);
}

/// Goes on with the game of the engine that restarted into this one. `None` when none did.
pub(crate) fn come_back(
    runtime: &mut Runtime,
    restart_file: &Path,
) -> Result<Option<(RestartNote, CameBack)>> {
    let Some(note) = RestartNote::take(restart_file)? else {
        return Ok(None);
    };
    let mut came_back = CameBack {
        start_sec: 0.0,
        restore_ms: 0.0,
        game: Ok(Vec::new()),
        old_engine_was_stopped: false,
    };
    let Some(game) = &note.fast_restart else {
        return Ok(Some((note, came_back)));
    };
    let now = SystemTime::now().duration_since(UNIX_EPOCH);
    came_back.start_sec = now.map_or(0.0, |now| {
        now.as_secs_f64() - note.launched_unix_ms as f64 / 1000.0
    });
    let start = Instant::now();
    let loaded = runtime.load_fast_restart(&path_text(game));
    came_back.restore_ms = start.elapsed().as_secs_f64() * 1000.0;
    _ = std::fs::remove_file(game);
    came_back.game = loaded.map_err(|error| {
        let mut reason = error.message;
        if let Some(scene) = &note.scene
            && let Err(error) = runtime.load_scene(scene)
        {
            reason += &format!("; the scene did not load either: {}", error.message);
        }
        reason
    });
    info!(
        "Came back after a build of {:.0} s: start {:.1} s, restore {:.0} ms",
        note.build_sec, came_back.start_sec, came_back.restore_ms
    );
    Ok(Some((note, came_back)))
}
