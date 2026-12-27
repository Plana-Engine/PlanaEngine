//! Which file keeps the unsaved edits for the run after a crash. It lies with the conversation of the AI chat, which
//! no other running Editor uses.

use std::collections::BTreeSet;
use std::path::{Path, PathBuf};

use log::warn;
use plana_agent::EditorCommands;
use plana_agent::unsaved::{list_kept_files, read_leftover};
use plana_core::hash::hash_bytes64;
use plana_runtime::runtime::Runtime;

use crate::context::EditorContext;
use crate::file_windows::is_open_in_a_window;
use crate::panels::ChatFolder;

/// How the run before this one ended.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub(crate) enum LastRun {
    Ended,
    Crashed,
    /// Its game goes on in this one, edits and all.
    GoesOn,
}

fn game_name(runtime: &Runtime) -> &str {
    runtime.game_name().unwrap_or("engine")
}

/// The windows of prefabs and effects share it, whatever folder their chats have.
fn windows_folder(chat_folder: &Path) -> PathBuf {
    chat_folder.with_file_name("unsaved_window_edits")
}

/// A prefab or an effect in a window of its own has a file of its own, so its edits wait until it is opened again.
fn file_of(chat_folder: &Path, runtime: &Runtime) -> PathBuf {
    let game = game_name(runtime);
    if !runtime.is_preview_stage_shown() {
        return chat_folder.join(format!("unsaved_edits_{game}.json"));
    }
    let path = runtime.scene_path().unwrap_or_default();
    let name = format!("{game}_{:016x}.json", hash_bytes64(path.as_bytes()));
    windows_folder(chat_folder).join(name)
}

/// Keeps the edits from now on, and offers those that earlier runs left.
pub(crate) fn open(cx: &mut EditorContext, folder: &ChatFolder, last_run: LastRun) {
    let file = file_of(folder.path(), cx.runtime());
    cx.commands.kept_edits_mut().open(file.clone());
    match last_run {
        LastRun::GoesOn => cx.commands.kept_edits_mut().take_leftover_as_live(),
        // The other Editors start again by themselves, each with its own edits.
        LastRun::Crashed => {}
        LastRun::Ended if cx.runtime().is_preview_stage_shown() => {}
        LastRun::Ended => {
            offer_edits_of_other_editors(cx.commands, folder, &file);
            tell_of_window_edits(cx, folder.path());
        }
    }
}

/// Of those that used the other folders and no longer run.
fn offer_edits_of_other_editors(
    commands: &mut EditorCommands,
    folder: &ChatFolder,
    own_file: &Path,
) {
    let (mut files, mut marks) = (Vec::new(), Vec::new());
    for other in folder.others() {
        let kept = list_kept_files(&other.join(own_file.file_name().unwrap_or_default()));
        if !kept.is_empty()
            && let Ok(mark) = ChatFolder::mark(&other)
        {
            files.extend(kept);
            marks.push(mark);
        }
    }
    commands.kept_edits_mut().offer_also(files, marks);
}

fn tell_of_window_edits(cx: &mut EditorContext, chat_folder: &Path) {
    let own_start = format!("{}_", game_name(cx.runtime()));
    let entries = std::fs::read_dir(windows_folder(chat_folder));
    let mut waiting = BTreeSet::new();
    for entry in entries.into_iter().flatten().flatten() {
        let name = entry.file_name();
        let name = name.to_string_lossy();
        // Those that were put off have more than the hash before the ending.
        let is_kept = name.strip_prefix(&own_start).is_some_and(|rest| {
            let hash = rest.split('.').next().unwrap_or_default();
            hash.len() == 16 && hash.bytes().all(|letter| letter.is_ascii_hexdigit())
        });
        if is_kept
            && let Ok(leftover) = read_leftover(&entry.path())
            && let Some(path) = leftover.scene_path
            && !is_open_in_a_window(cx.runtime(), &path)
        {
            waiting.insert(path);
        }
    }
    if !waiting.is_empty() {
        let paths = waiting.into_iter().collect::<Vec<_>>().join(", ");
        warn!("Unsaved edits of a window that crashed wait in {paths}");
        cx.say_with("editor.status.window_edits_wait", [("paths", paths.into())]);
    }
}

/// A window that opens another file keeps the edits of that one under its own name.
pub(crate) fn follow_open_file(commands: &mut EditorCommands, chat_folder: &Path) {
    let own_file = file_of(chat_folder, commands.runtime());
    let kept = commands.kept_edits_mut();
    if kept.file().is_some_and(|file| file != own_file) {
        kept.close();
        kept.open(own_file);
    }
}
