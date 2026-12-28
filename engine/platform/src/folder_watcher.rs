//! Tells which files below a folder changed.

use std::collections::{BTreeMap, BTreeSet};
use std::path::{Path, PathBuf};
use std::sync::mpsc::{Receiver, channel};
use std::time::{Duration, Instant};

use notify::event::{CreateKind, EventKind, ModifyKind};
use notify::{Config, Event, EventKindMask, RecommendedWatcher, RecursiveMode, Watcher as _};

use crate::disk::{normalize, path_text};

const LOOK_INTERVAL_WITHOUT_NOTICES: Duration = Duration::from_millis(500);

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct FolderChanges {
    /// Written, added, renamed or removed. A written file is listed only once its writer has closed it.
    pub files: BTreeSet<PathBuf>,
    /// More changed than the system told: any file may have.
    pub any_file: bool,
}

impl FolderChanges {
    pub fn is_empty(&self) -> bool {
        self.files.is_empty() && !self.any_file
    }
}

/// The system tells it what changed, so asking every frame costs nothing and reads no file.
#[derive(Default)]
pub struct FolderWatcher {
    notices: Option<Notices>,
    folders: Vec<PathBuf>,
    /// The system does not tell of every folder, so all files are looked at from time to time.
    is_untold: bool,
    look_again: Option<Instant>,
    /// Changed files whose writer may not be done, with the time of their last change.
    written: BTreeMap<PathBuf, Instant>,
}

struct Notices {
    watcher: RecommendedWatcher,
    events: Receiver<notify::Result<Event>>,
}

impl Notices {
    fn start() -> notify::Result<Self> {
        let (sender, events) = channel();
        let mut kinds = EventKindMask::CREATE | EventKindMask::REMOVE | EventKindMask::MODIFY_NAME;
        // Linux tells when a writer closes a file, Windows only that it was written.
        kinds |= if cfg!(windows) {
            EventKindMask::CORE
        } else {
            EventKindMask::ACCESS_CLOSE
        };
        let config = Config::default()
            .with_follow_symlinks(false)
            .with_event_kinds(kinds);
        Ok(Self {
            watcher: RecommendedWatcher::new(sender, config)?,
            events,
        })
    }
}

impl FolderWatcher {
    /// The folder with everything below it.
    pub fn watch(&mut self, folder: &Path) {
        let folder = normalize(folder);
        if let Err(error) = self.ask_for_notices(&folder) {
            log::warn!(
                "The operating system does not tell of changes in '{}': {error}",
                path_text(&folder)
            );
            self.is_untold = true;
        }
        self.folders.push(folder);
    }

    fn ask_for_notices(&mut self, folder: &Path) -> notify::Result<()> {
        let notices = match &mut self.notices {
            Some(notices) => notices,
            None => self.notices.insert(Notices::start()?),
        };
        notices.watcher.watch(folder, RecursiveMode::Recursive)
    }

    pub fn is_watching(&self, file: &Path) -> bool {
        let file = normalize(file);
        let mut folders = self.folders.iter();
        folders.any(|folder| file != *folder && file.starts_with(folder))
    }

    pub fn clear(&mut self) {
        *self = Self::default();
    }

    pub fn take_changes(&mut self) -> FolderChanges {
        let mut changes = FolderChanges::default();
        let now = Instant::now();
        if let Some(notices) = &self.notices {
            for event in notices.events.try_iter() {
                match event {
                    Ok(event) => read_notice(event, now, &mut self.written, &mut changes),
                    Err(error) => {
                        log::warn!(
                            "The operating system stopped telling of changes in files: {error}"
                        );
                        self.is_untold = true;
                        changes.any_file = true;
                    }
                }
            }
        }
        self.written.retain(|file, last_change| {
            let is_done =
                now - *last_change >= LONGEST_WAIT_FOR_WRITER || !is_open_for_writing(file);
            if is_done {
                changes.files.insert(file.clone());
            }
            !is_done
        });
        if self.look_again.is_some_and(|time| time <= now) {
            self.look_again = None;
            changes.any_file = true;
        } else if self.look_again.is_none() && (self.is_untold || changes.any_file) {
            // A new folder's files may have come before the system was asked about it.
            self.look_again = Some(now + LOOK_INTERVAL_WITHOUT_NOTICES);
        }
        changes
    }
}

/// Some programs keep a file open after they saved it.
const LONGEST_WAIT_FOR_WRITER: Duration = Duration::from_secs(1);

#[cfg(windows)]
fn is_open_for_writing(file: &Path) -> bool {
    use std::os::windows::fs::OpenOptionsExt as _;
    const FILE_SHARE_READ: u32 = 1;
    const FILE_SHARE_DELETE: u32 = 4;
    const ERROR_SHARING_VIOLATION: i32 = 32;
    // Refused while another program holds the file open for writing, because this does not share that.
    let mut options = std::fs::OpenOptions::new();
    options
        .read(true)
        .share_mode(FILE_SHARE_READ | FILE_SHARE_DELETE);
    let opened = options.open(file);
    opened.is_err_and(|error| error.raw_os_error() == Some(ERROR_SHARING_VIOLATION))
}

#[cfg(not(windows))]
fn is_open_for_writing(_file: &Path) -> bool {
    false
}

fn read_notice(
    event: Event,
    now: Instant,
    written: &mut BTreeMap<PathBuf, Instant>,
    changes: &mut FolderChanges,
) {
    changes.any_file |= event.need_rescan();
    // Its close follows.
    let is_still_written = !cfg!(windows) && event.kind == EventKind::Create(CreateKind::File);
    for path in event.paths {
        if path.is_dir() {
            // Files that are not named may have come with a folder.
            let is_moved = matches!(
                event.kind,
                EventKind::Create(_) | EventKind::Modify(ModifyKind::Name(_))
            );
            changes.any_file |= is_moved;
        } else if !is_still_written {
            written.insert(path, now);
        }
    }
}
