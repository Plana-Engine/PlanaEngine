//! Files by their place on the disk.

use std::fs::{File, OpenOptions, TryLockError};
use std::io::{ErrorKind, Write as _};
use std::path::{Component, Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};
use std::time::SystemTime;

use jiff::tz::TimeZone;
use jiff::{Timestamp, ZonedDateTime};
use plana_core::error::{Error, ErrorCode, Result, ResultContext as _};
use plana_core::hash::hash_string64;
use plana_core::json::Json;

/// A path as messages, files and commands show it: with `/` on every system.
pub fn path_text(path: &Path) -> String {
    let text = path.to_string_lossy();
    if cfg!(windows) {
        text.replace('\\', "/")
    } else {
        text.into_owned()
    }
}

/// Without `.` and `..`, also where nothing exists.
pub fn normalize(path: &Path) -> PathBuf {
    let mut normal = PathBuf::new();
    for part in path.components() {
        match part {
            Component::CurDir => {}
            Component::ParentDir
                if matches!(normal.components().next_back(), Some(Component::Normal(_))) =>
            {
                normal.pop();
            }
            part => normal.push(part),
        }
    }
    normal
}

/// The one real name of a file, which need not exist: a folder can also have a link, or on Windows a short 8.3 name or
/// other letter case.
pub fn real_path(path: &Path) -> PathBuf {
    let normal = normalize(path);
    let existing = normal
        .ancestors()
        .find_map(|folder| Some((folder, dunce::canonicalize(folder).ok()?)));
    match existing {
        Some((folder, real)) => match normal.strip_prefix(folder) {
            Ok(rest) if !rest.as_os_str().is_empty() => real.join(rest),
            _ => real,
        },
        None => normal,
    }
}

/// `20261227_140359` in the computer's time zone.
pub fn local_time_stamp_for_file_name() -> String {
    ZonedDateTime::now().strftime("%Y%m%d_%H%M%S").to_string()
}
/// `14:03:59` in the computer's time zone.
pub fn local_time_of_day(time: SystemTime) -> String {
    // A time outside the years 1 to 9999 is no time of a file.
    let time = Timestamp::try_from(time).unwrap_or_default();
    time.to_zoned_datetime(TimeZone::system())
        .strftime("%H:%M:%S")
        .to_string()
}

/// Differs after a write; cheap, because the content is not read.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct FileStamp {
    pub write_time: SystemTime,
    pub size_bytes: u64,
}

impl FileStamp {
    /// `None` when it is not a file.
    pub fn read(path: &Path) -> Option<Self> {
        Self::of(&std::fs::metadata(path).ok()?)
    }
    /// A listed folder's entry often holds its metadata already.
    pub fn of(metadata: &std::fs::Metadata) -> Option<Self> {
        let write_time = metadata.modified().ok()?;
        metadata.is_file().then_some(Self {
            write_time,
            size_bytes: metadata.len(),
        })
    }
}

fn io_failed(message: String) -> Error {
    Error::new(ErrorCode::IoFailed, message)
}

/// `NotFound` when there is no such file, `IoFailed` when it cannot be read.
pub fn read_file(path: &Path) -> Result<Vec<u8>> {
    std::fs::read(path).map_err(|error| {
        let code = if error.kind() == ErrorKind::NotFound {
            ErrorCode::NotFound
        } else {
            ErrorCode::IoFailed
        };
        Error::new(
            code,
            format!("'{}' cannot be opened: {error}", path_text(path)),
        )
    })
}

pub fn read_json_file(path: &Path) -> Result<Json> {
    Json::parse(&read_file(path)?).context(path_text(path))
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum FileReaders {
    Everyone,
    Owner,
}

/// Moves a new file over the old one, so a reader sees either of them whole and a failure leaves the old one.
pub fn write_file_atomic(target: &Path, bytes: &[u8]) -> Result<()> {
    write_file_atomic_for(target, bytes, FileReaders::Everyone)
}

pub fn write_file_atomic_for(target: &Path, bytes: &[u8], readers: FileReaders) -> Result<()> {
    static COUNTER: AtomicU64 = AtomicU64::new(1);
    if let Some(folder) = target.parent() {
        // A failure shows below, where the file cannot be created.
        _ = std::fs::create_dir_all(folder);
    }
    let mut temporary = target.as_os_str().to_owned();
    let number = COUNTER.fetch_add(1, Ordering::Relaxed);
    temporary.push(format!(".tmp.{}.{number}", std::process::id()));
    let temporary = PathBuf::from(temporary);

    let mut file = open_new(&temporary, readers).map_err(|error| {
        io_failed(format!(
            "'{}' cannot be created: {error}",
            path_text(&temporary)
        ))
    })?;
    let written = file.write_all(bytes);
    drop(file);
    written
        .map_err(|error| format!("'{}' could not be written: {error}", path_text(&temporary)))
        .and_then(|()| {
            move_over(&temporary, target)
                .map_err(|error| format!("'{}' cannot be replaced: {error}", path_text(target)))
        })
        .map_err(|message| {
            _ = std::fs::remove_file(&temporary);
            io_failed(message)
        })
}

fn open_new(path: &Path, readers: FileReaders) -> std::io::Result<File> {
    let mut options = OpenOptions::new();
    options.write(true).create(true).truncate(true);
    #[cfg(unix)]
    if readers == FileReaders::Owner {
        std::os::unix::fs::OpenOptionsExt::mode(&mut options, 0o600);
    }
    #[cfg(not(unix))]
    let _ = readers;
    options.open(path)
}

fn move_over(new: &Path, target: &Path) -> std::io::Result<()> {
    let mut moved = std::fs::rename(new, target);
    if cfg!(windows) && !target.is_dir() {
        // A virus scanner or indexer can hold a file that was just written for a moment.
        for _ in 0..10 {
            if moved.is_ok() {
                break;
            }
            std::thread::sleep(std::time::Duration::from_millis(20));
            moved = std::fs::rename(new, target);
        }
    }
    moved
}

pub fn append_to_file(target: &Path, bytes: &[u8]) -> Result<()> {
    let opened = OpenOptions::new().append(true).create(true).open(target);
    opened
        .and_then(|mut file| file.write_all(bytes))
        .map_err(|error| {
            io_failed(format!(
                "'{}' could not be written: {error}",
                path_text(target)
            ))
        })
}

/// The system frees it when its process ends, however that happens.
#[derive(Debug)]
pub struct ExclusiveFileLock {
    file: File,
}

impl ExclusiveFileLock {
    /// Waits until every earlier holder is done.
    pub fn acquire(path: &Path) -> Result<Self> {
        let file = Self::open(path)?;
        file.lock()
            .map_err(|error| Self::cannot_lock(path, &error))?;
        Ok(Self { file })
    }

    /// `Refused` while another holds it.
    pub fn try_acquire(path: &Path) -> Result<Self> {
        let file = Self::open(path)?;
        match file.try_lock() {
            Ok(()) => Ok(Self { file }),
            Err(TryLockError::WouldBlock) => Err(Error::new(
                ErrorCode::Refused,
                format!("'{}' is held by another process", path_text(path)),
            )),
            Err(TryLockError::Error(error)) => Err(Self::cannot_lock(path, &error)),
        }
    }

    fn open(path: &Path) -> Result<File> {
        if let Some(folder) = path.parent() {
            _ = std::fs::create_dir_all(folder);
        }
        let mut options = OpenOptions::new();
        options.read(true).write(true).create(true).truncate(false);
        options
            .open(path)
            .map_err(|error| io_failed(format!("'{}' cannot be opened: {error}", path_text(path))))
    }
    fn cannot_lock(path: &Path, error: &std::io::Error) -> Error {
        io_failed(format!("'{}' cannot be locked: {error}", path_text(path)))
    }
}

/// Closing the file alone would leave the lock to a program that is being started at this moment and still has a copy
/// of the open file.
impl Drop for ExclusiveFileLock {
    fn drop(&mut self) {
        _ = self.file.unlock();
    }
}

/// Whoever changes the manifest of a folder of cooked files holds the lock of this file.
pub fn cooked_lock_file(cooked_folder: &Path) -> PathBuf {
    // In the temporary folder: everything inside a cooked folder ships with the game.
    let folder = std::path::absolute(cooked_folder).unwrap_or_else(|_| cooked_folder.to_owned());
    std::env::temp_dir().join(format!(
        "plana_cook_{:016x}.lock",
        hash_string64(&path_text(&real_path(&folder)))
    ))
}
