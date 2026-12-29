//! What the chat keeps on disk for the next run.

use std::path::{Path, PathBuf};

use log::warn;
use plana_core::error::{ErrorCode, Result};
use plana_core::json_object;
use plana_platform::disk::{
    ExclusiveFileLock, path_text, read_file, read_json_file, write_file_atomic,
};

const MAX_EDITORS: usize = 16;

/// A folder that no other running Editor uses, so that two never share what a reply changed or a restart.
#[derive(Debug, Default)]
pub struct ChatFolder {
    path: PathBuf,
    /// That of the first Editor: the agents that a person added count in every window.
    shared: PathBuf,
    /// Held while the Editor runs. `None` only when no lock file could be made there.
    _lock: Option<ExclusiveFileLock>,
}

/// Which conversation goes on after a restart, by the ids of its agent, its session and its mode.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub(super) struct SavedChat {
    pub agent: Option<String>,
    pub session: Option<String>,
    pub mode: Option<String>,
}

impl ChatFolder {
    /// `preferred` and its numbered copies, in the order in which Editors take them.
    pub fn list_choices(preferred: &Path) -> Vec<PathBuf> {
        let numbered = (2..=MAX_EDITORS).map(|number| {
            let mut folder = preferred.as_os_str().to_owned();
            folder.push(format!("_{number}"));
            PathBuf::from(folder)
        });
        std::iter::once(preferred.to_owned())
            .chain(numbered)
            .collect()
    }
    /// Refused while an Editor uses the folder.
    pub fn mark(folder: &Path) -> Result<ExclusiveFileLock> {
        // The lock says why when there is no folder.
        _ = std::fs::create_dir_all(folder);
        ExclusiveFileLock::try_acquire(&folder.join("in_use.lock"))
    }

    pub fn claim(preferred: &Path) -> Self {
        let claimed = |path: &Path, lock| Self {
            path: path.to_owned(),
            shared: preferred.to_owned(),
            _lock: lock,
        };
        for folder in Self::list_choices(preferred) {
            match Self::mark(&folder) {
                Ok(lock) => return claimed(&folder, Some(lock)),
                Err(error) if error.code == ErrorCode::Refused => {}
                Err(error) => {
                    warn!("The folder of the AI chat is not locked: {error}");
                    return claimed(preferred, None);
                }
            }
        }
        warn!(
            "{MAX_EDITORS} Editors already hold '{}' and its numbered copies",
            path_text(preferred)
        );
        claimed(preferred, None)
    }

    pub fn path(&self) -> &Path {
        &self.path
    }
    pub(super) fn is_of_first_editor(&self) -> bool {
        self.path == self.shared
    }
    pub(super) fn agents_file(&self) -> PathBuf {
        self.shared.join("agents.json")
    }
    /// The folders that other Editors use or used.
    pub(crate) fn others(&self) -> Vec<PathBuf> {
        let mut folders = Self::list_choices(&self.shared);
        folders.retain(|folder| *folder != self.path && folder.is_dir());
        folders
    }
    pub(crate) fn fast_restart_file(&self) -> PathBuf {
        self.path.join("fast_restart.json")
    }
    pub(crate) fn build_log_file(&self) -> PathBuf {
        self.path.join("rebuild.log")
    }
    pub fn restart_file(&self) -> PathBuf {
        self.path.join("restart.json")
    }
    pub(super) fn undo_folder(&self) -> PathBuf {
        self.path.join("undo")
    }
    // A new conversation deletes the folder of the undo with these.
    pub(super) fn untold_file(&self) -> PathBuf {
        self.undo_folder().join("pending_notice.txt")
    }
    pub(super) fn draft_file(&self) -> PathBuf {
        self.undo_folder().join("draft.txt")
    }
    pub(super) fn draft_files_file(&self) -> PathBuf {
        self.undo_folder().join("draft_files.txt")
    }
    /// Pictures that a person pasted into the conversation.
    pub(super) fn pasted_folder(&self) -> PathBuf {
        self.path.join("pasted")
    }

    pub(super) fn read_chat(&self) -> SavedChat {
        SavedChat::read(&self.path)
    }
    pub(super) fn write_chat(&self, chat: &SavedChat) {
        let text = |id: &Option<String>| id.clone().unwrap_or_default();
        let json = json_object! {
            "agent": text(&chat.agent),
            "session_id": text(&chat.session),
            "mode": text(&chat.mode),
        };
        let file = SavedChat::file(&self.path);
        if let Err(error) = write_file_atomic(&file, json.to_canonical_text().as_bytes()) {
            warn!("The AI chat cannot be continued after a restart: {error}");
        }
    }
}

impl SavedChat {
    fn file(folder: &Path) -> PathBuf {
        folder.join("session.json")
    }
    fn read(folder: &Path) -> Self {
        let json = match read_json_file(&Self::file(folder)) {
            Ok(json) => json,
            Err(error) => {
                if error.code != ErrorCode::NotFound {
                    warn!("The last AI chat cannot be continued: {error}");
                }
                return Self::default();
            }
        };
        let text = |key: &str| {
            let text = json[key].as_str().filter(|text| !text.is_empty());
            text.map(str::to_owned)
        };
        Self {
            agent: text("agent"),
            session: text("session_id"),
            mode: text("mode"),
        }
    }
}

/// By its id.
pub(super) fn read_picked_agent(file: &Path) -> Option<String> {
    let picked = read_json_file(file)
        .inspect_err(|error| {
            if error.code != ErrorCode::NotFound {
                warn!("Which AI was picked last is not known: {error}");
            }
        })
        .ok()?;
    picked["agent"].as_str().map(str::to_owned)
}
pub(super) fn write_picked_agent(file: &Path, id: &str) {
    let json = json_object! { "agent": id };
    if let Err(error) = write_file_atomic(file, json.to_canonical_text().as_bytes()) {
        warn!("Other engines do not learn which AI was picked: {error}");
    }
}

pub(super) fn keep_text(file: &Path, text: &str) {
    if text.is_empty() {
        return;
    }
    if let Err(error) = write_file_atomic(file, text.as_bytes()) {
        warn!("A text of the AI chat is not kept for the next run: {error}");
    }
}

pub(super) fn take_kept_text(file: &Path) -> String {
    match read_file(file) {
        Ok(bytes) => {
            _ = std::fs::remove_file(file);
            String::from_utf8_lossy(&bytes).into_owned()
        }
        Err(error) => {
            if error.code != ErrorCode::NotFound {
                warn!("A text that the AI chat kept from the last run is lost: {error}");
            }
            String::new()
        }
    }
}
