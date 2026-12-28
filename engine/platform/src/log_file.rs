//! The log of a program that nobody watches, in a file.

use std::fmt::Write as _;
use std::fs::File;
use std::io::Write as _;
use std::path::{Path, PathBuf};
use std::sync::{Mutex, PoisonError};

use jiff::Timestamp;
use jiff::tz::Offset;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::logging::{self, Level, Listening, Message};

use crate::disk::path_text;

/// How much a folder of logs holds. A full file is continued in a new one, and the oldest are deleted.
#[derive(Clone, Copy, Debug)]
pub struct LogLimits {
    pub files: usize,
    pub file_bytes: usize,
}

impl Default for LogLimits {
    fn default() -> Self {
        Self {
            files: 10,
            file_bytes: 1024 * 1024,
        }
    }
}

struct OpenLog {
    folder: PathBuf,
    limits: LogLimits,
    /// How many files this process has begun.
    part: u32,
    /// `None` once writing failed, as on a full disk.
    file: Option<File>,
    path: PathBuf,
    written_bytes: usize,
}

/// Writes every message until it is dropped. Each is in the file at once, so a crash loses none.
pub struct LogFile {
    path: PathBuf,
    _listening: Listening,
}

impl LogFile {
    /// Begins a file named like the crash reports: the program, the time and the process.
    pub fn start(folder: &Path, limits: LogLimits) -> Result<Self> {
        let mut log = OpenLog {
            folder: folder.to_owned(),
            limits,
            part: 0,
            file: None,
            path: PathBuf::new(),
            written_bytes: 0,
        };
        log.begin_file().map_err(|error| {
            let message = format!("no log file in '{}': {error}", path_text(folder));
            Error::new(ErrorCode::IoFailed, message)
        })?;
        let path = log.path.clone();
        let log = Mutex::new(log);
        let listening = logging::listen(move |message| {
            log.lock()
                .unwrap_or_else(PoisonError::into_inner)
                .add(&line_of(message));
        });
        Ok(Self {
            path,
            _listening: listening,
        })
    }

    /// The first file of this run.
    pub fn path(&self) -> &Path {
        &self.path
    }
}

// Nothing here may log: the messages would come back to it.
impl OpenLog {
    fn begin_file(&mut self) -> std::io::Result<()> {
        self.file = None;
        std::fs::create_dir_all(&self.folder)?;
        let program = std::env::current_exe().unwrap_or_default();
        let name = program.file_stem().unwrap_or("plana".as_ref());
        let start = format!("{}_", name.to_string_lossy());
        delete_oldest(&self.folder, &start, self.limits.files.saturating_sub(1))?;

        self.part += 1;
        let time = Offset::UTC
            .to_datetime(Timestamp::now())
            .strftime("%Y%m%d_%H%M%S");
        let (process, part) = (std::process::id(), self.part);
        self.path = self
            .folder
            .join(format!("{start}{time}_{process}_{part:03}.log"));
        self.file = Some(File::create(&self.path)?);
        self.written_bytes = 0;
        Ok(())
    }

    fn add(&mut self, line: &str) {
        let is_full = self.written_bytes + line.len() > self.limits.file_bytes;
        if self.file.is_some() && self.written_bytes > 0 && is_full && self.begin_file().is_err() {
            self.file = None;
        }
        let Some(file) = &mut self.file else { return };
        if file.write_all(line.as_bytes()).is_err() {
            self.file = None;
        }
        self.written_bytes += line.len();
    }
}

/// Their names hold the time, so the oldest sort first.
fn delete_oldest(folder: &Path, name_start: &str, kept: usize) -> std::io::Result<()> {
    let mut logs: Vec<_> = std::fs::read_dir(folder)?
        .flatten()
        .filter(|entry| {
            let name = entry.file_name();
            let name = name.to_string_lossy();
            name.starts_with(name_start) && name.ends_with(".log")
        })
        .map(|entry| entry.path())
        .collect();
    logs.sort();
    for log in &logs[..logs.len().saturating_sub(kept)] {
        // One that another program holds open goes the next time.
        _ = std::fs::remove_file(log);
    }
    Ok(())
}

fn line_of(message: &Message) -> String {
    let (level, category, text) = (message.level, message.category, message.text);
    let mut line = format!("{:.3} [{level}][{category}] {text}", Timestamp::now());
    let context = message.context;
    if !context.system.is_empty() {
        _ = write!(line, " (in {} at tick {})", context.system, context.tick);
    }
    if message.level <= Level::Warn && !message.file.is_empty() {
        _ = write!(line, " ({}:{})", message.file, message.line);
    }
    line.push('\n');
    line
}
