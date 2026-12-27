//! What a crash of this program leaves behind: a report with the callstack, on Windows also a minidump.
//!
//! A panic is a crash too once the handler is installed, except below `catch_panic`. Tests and tools that catch panics
//! themselves do not install it.

use std::cell::Cell;
use std::fmt::Write;
use std::fs::File;
use std::io::Write as _;
use std::panic::{AssertUnwindSafe, PanicHookInfo, catch_unwind};
use std::path::{Path, PathBuf};
use std::sync::RwLock;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::Duration;

use jiff::Timestamp;
use jiff::tz::Offset;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::logging;

use crate::crash_calls::{self, PreparedProgram};
use crate::disk::{path_text, real_path};
use crate::file_system::user_data_folder;
use crate::process::executable_folder;

/// The program to start once a crash is reported.
#[derive(Clone, Debug, PartialEq, Eq)]
pub struct Relaunch {
    pub program: PathBuf,
    pub arguments: Vec<String>,
}

/// All that a report needs, ready before the crash.
struct CrashState {
    folder: Option<PathBuf>,
    /// Of the report's path: its folder and the program's name.
    path_start: String,
    note: String,
    notice: String,
    relaunch: Option<PreparedProgram>,
}

/// A crash only tries to read it, which neither waits nor uses the heap: the crashed thread may hold the heap's lock.
static STATE: RwLock<CrashState> = RwLock::new(CrashState {
    folder: None,
    path_start: String::new(),
    note: String::new(),
    notice: String::new(),
    relaunch: None,
});

static IS_REPORTING: AtomicBool = AtomicBool::new(false);

fn change_state(change: impl FnOnce(&mut CrashState)) {
    change(
        &mut STATE
            .write()
            .unwrap_or_else(std::sync::PoisonError::into_inner),
    );
}

/// Reports go to `folder`, or else to `default_crash_report_folder`. Installed once for the rest of the program.
pub fn install_crash_handler(folder: Option<&Path>) {
    let folder = folder.map_or_else(
        || default_crash_report_folder(&executable_folder()),
        Path::to_owned,
    );
    if let Err(error) = std::fs::create_dir_all(&folder) {
        log::error!(
            "'{}' cannot be created for crash reports: {error}",
            path_text(&folder)
        );
    }
    let program = std::env::current_exe().unwrap_or_default();
    let name = program.file_stem().unwrap_or("plana".as_ref());
    let path_start = folder.join(name).to_string_lossy().into_owned();
    change_state(|state| {
        state.path_start = path_start;
        state.folder = Some(folder);
    });
    static INSTALL: std::sync::Once = std::sync::Once::new();
    INSTALL.call_once(|| {
        std::panic::set_hook(Box::new(report_panic));
        crash_calls::install();
    });
}

/// `None` while no handler is installed.
pub fn crash_report_folder() -> Option<PathBuf> {
    STATE.read().ok()?.folder.clone()
}

/// The scratch folder of a checkout, else the person's data folder.
pub fn default_crash_report_folder(executable_folder: &Path) -> PathBuf {
    let is_checkout = |folder: &&Path| {
        ["Cargo.toml", "content", "engine"]
            .iter()
            .all(|name| folder.join(name).exists())
    };
    if let Some(checkout) = executable_folder.ancestors().find(is_checkout) {
        return checkout.join("scratch/crashes");
    }
    let folder = user_data_folder("plana").unwrap_or_else(|| executable_folder.to_owned());
    folder.join("crashes")
}

/// One line that every later report holds.
pub fn set_crash_report_note(note: String) {
    change_state(|state| state.note = note);
}

/// What to start once a crash is reported. On Windows not under a debugger.
pub fn set_crash_relaunch(relaunch: Option<&Relaunch>) {
    let prepared = relaunch.map(PreparedProgram::new);
    change_state(|state| state.relaunch = prepared);
}

/// What a message box says after a crash, before the report's path, while nothing is started again. Only on Windows,
/// and not under a debugger.
pub fn set_crash_notice(text: String) {
    change_state(|state| state.notice = text);
}

/// The newest report that a crashed process of this program left.
pub fn find_crash_report(process: u32) -> Option<PathBuf> {
    let ending = format!("_{process}.txt");
    let entries = std::fs::read_dir(real_path(&crash_report_folder()?)).ok()?;
    // The name holds the time, so a later report of a reused process number sorts last.
    entries
        .flatten()
        .filter(|entry| entry.file_name().to_string_lossy().ends_with(&ending))
        .map(|entry| entry.path())
        .max()
}

thread_local! {
    static CATCHES_PANICS: Cell<bool> = const { Cell::new(false) };
}

/// For a call into a library that panics where it should fail. Nothing that a panic leaves half done may be used after.
pub fn catch_panic<T>(call: impl FnOnce() -> T) -> Result<T> {
    let before = CATCHES_PANICS.replace(true);
    let called = catch_unwind(AssertUnwindSafe(call));
    CATCHES_PANICS.set(before);
    called.map_err(|panic| {
        let text = panic.downcast_ref::<String>().map(String::as_str);
        let text = text.or_else(|| panic.downcast_ref::<&str>().copied());
        Error::new(ErrorCode::Internal, text.unwrap_or("no message"))
    })
}

/// Whether this is the first crash. Others are only a consequence of it, or come from another thread at the same time:
/// they wait until the first one is reported, which ends the program. Not forever, as the report itself may crash.
pub(crate) fn start_reporting() -> bool {
    let is_first = !IS_REPORTING.swap(true, Ordering::SeqCst);
    if !is_first {
        std::thread::sleep(Duration::from_secs(10));
    }
    is_first
}

fn report_panic(panic: &PanicHookInfo) {
    if CATCHES_PANICS.get() {
        return;
    }
    if !start_reporting() {
        crash_calls::end_process();
    }
    let message = panic.payload_as_str().unwrap_or("no message");
    let logging::Context { system, tick } = logging::context();
    let system = if system.is_empty() {
        String::new()
    } else {
        format!(" in system {system} at tick {tick}")
    };
    let place = panic
        .location()
        .map(|place| format!(" at {place}"))
        .unwrap_or_default();
    let reason = format!("panic{system}: {message}{place}");
    let frames = std::backtrace::Backtrace::force_capture();
    crash_calls::report_from_this_thread(&reason, &|report| write!(report, "{frames}"));
    crash_calls::end_process();
}

/// Text of a fixed size, put together without the heap. What does not fit is cut off.
pub(crate) struct ShortText {
    bytes: [u8; 1024],
    length: usize,
}

impl ShortText {
    pub fn new() -> Self {
        Self {
            bytes: [0; 1024],
            length: 0,
        }
    }
    pub fn as_str(&self) -> &str {
        str::from_utf8(&self.bytes[..self.length]).unwrap_or_default()
    }
}

impl Write for ShortText {
    fn write_str(&mut self, text: &str) -> std::fmt::Result {
        let room = &mut self.bytes[self.length..];
        let length = text.floor_char_boundary(room.len());
        room[..length].copy_from_slice(&text.as_bytes()[..length]);
        self.length += length;
        Ok(())
    }
}

/// Writes to the standard error output and into the report's file at once, without the heap.
pub(crate) struct Report {
    pub file: Option<File>,
}

impl Write for Report {
    fn write_str(&mut self, text: &str) -> std::fmt::Result {
        crash_calls::write_to_standard_error(text.as_bytes());
        if let Some(file) = &mut self.file {
            // There is nowhere left to tell of a failure.
            _ = file.write_all(text.as_bytes());
        }
        Ok(())
    }
}

pub(crate) type WriteFrames<'a> = &'a (dyn Fn(&mut Report) -> std::fmt::Result + Sync);

/// `write_minidump` gets the path to write to and is asked first: the steps after it may need a heap that is broken.
pub(crate) fn report_crash(
    reason: &str,
    write_frames: WriteFrames,
    write_minidump: Option<&dyn Fn(&str) -> std::io::Result<()>>,
) -> std::fmt::Result {
    let Ok(state) = STATE.try_read() else {
        crash_calls::write_to_standard_error(
            b"[FATAL][Crash] while the crash handler was being set up\n",
        );
        return Ok(());
    };
    let now = Offset::UTC.to_datetime(Timestamp::now());
    let mut path = ShortText::new();
    write!(
        path,
        "{}_{:04}{:02}{:02}_{:02}{:02}{:02}_{}",
        state.path_start,
        now.year(),
        now.month(),
        now.day(),
        now.hour(),
        now.minute(),
        now.second(),
        std::process::id()
    )?;
    let base_length = path.length;
    path.write_str(".dmp")?;
    let minidump = write_minidump.map(|write| write(path.as_str()));
    let mut report = Report { file: None };
    path.length = base_length;
    path.write_str(".txt")?;
    // Paths of ordinary length are opened without the heap.
    report.file = File::create(path.as_str()).ok();

    writeln!(report, "[FATAL][Crash] {reason}")?;
    if !state.note.is_empty() {
        writeln!(report, "[FATAL][Crash] {}", state.note)?;
    }
    writeln!(report, "[FATAL][Crash] callstack:")?;
    write_frames(&mut report)?;
    match minidump {
        Some(Ok(())) => {
            path.length = base_length;
            writeln!(report, "[FATAL][Crash] minidump: {}.dmp", path.as_str())?;
        }
        Some(Err(error)) => writeln!(report, "[FATAL][Crash] minidump not written: {error}")?,
        None => {}
    }
    path.length = base_length;
    path.write_str(".txt")?;
    writeln!(report, "[FATAL][Crash] report: {}", path.as_str())?;
    report.file = None;

    if crash_calls::is_debugger_present() {
        return Ok(());
    }
    if let Some(relaunch) = &state.relaunch {
        if let Err(error) = relaunch.start() {
            writeln!(report, "[FATAL][Crash] not started again: {error}")?;
        }
    } else if !state.notice.is_empty() {
        crash_calls::show_notice(&state.notice, path.as_str());
    }
    Ok(())
}
