//! Other programs: starting them, talking to them and waiting for their end.

use std::fs::File;
use std::io::{Read, Seek as _, SeekFrom, Write as _};
use std::path::{Path, PathBuf};
use std::process::{Child, ChildStdin, Command, ExitStatus, Stdio};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex, PoisonError};
use std::thread::{JoinHandle, sleep};
use std::time::{Duration, Instant};

use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result};

use crate::disk::path_text;
use crate::process_tree::ProcessTree;

/// Where this program lies.
pub fn executable_folder() -> PathBuf {
    let executable = std::env::current_exe().unwrap_or_default();
    executable.parent().map(Path::to_owned).unwrap_or_default()
}

/// Physical memory this process uses now; `None` when the system does not tell.
pub fn process_memory_bytes() -> Option<u64> {
    Some(memory_stats::memory_stats()?.physical_mem as u64)
}

/// Whether it has ended before `timeout`; true also for one that never ran.
pub fn wait_for_process_exit(process: u32, timeout: Duration) -> bool {
    let start = Instant::now();
    while crate::process_tree::is_running(process) {
        if start.elapsed() >= timeout {
            return false;
        }
        sleep(Duration::from_millis(20).min(timeout));
    }
    true
}

/// Ends another process at once and says whether it is gone.
pub fn stop_process(process: u32) -> bool {
    crate::process_tree::kill(process);
    wait_for_process_exit(process, Duration::from_secs(10))
}

pub(crate) fn cannot_start(command: &Command, error: &std::io::Error) -> Error {
    let program = path_text(Path::new(command.get_program()));
    Error::new(
        ErrorCode::IoFailed,
        format!("'{program}' cannot be started: {error}"),
    )
}

/// Starts a program that goes on by itself, also when this one ends, and returns its process.
pub fn launch(mut command: Command) -> Result<u32> {
    match command.spawn() {
        Ok(child) => Ok(child.id()),
        Err(error) => Err(cannot_start(&command, &error)),
    }
}

/// A program that goes on by itself, also when this one ends. Until then this one learns how it ended.
pub struct WatchedProcess {
    child: Child,
    /// All that it writes. A pipe would break when this program ends.
    told: File,
}

impl WatchedProcess {
    pub fn launch(mut command: Command) -> Result<Self> {
        let no_file = |error: std::io::Error| Error::new(ErrorCode::IoFailed, error.to_string());
        let told = tempfile::tempfile().map_err(no_file)?;
        command.stdin(Stdio::null());
        command.stdout(told.try_clone().map_err(no_file)?);
        command.stderr(told.try_clone().map_err(no_file)?);
        match command.spawn() {
            Ok(child) => Ok(Self { child, told }),
            Err(error) => Err(cannot_start(&command, &error)),
        }
    }

    /// `None` while it runs; afterwards with the end of what it wrote.
    pub fn poll_end(&mut self) -> Option<FinishedProcess> {
        const MOST_BYTES: u64 = 4096;
        let status = self.child.try_wait().ok()??;
        let length = self.told.seek(SeekFrom::End(0)).unwrap_or(0);
        let start = SeekFrom::Start(length.saturating_sub(MOST_BYTES));
        let mut bytes = Vec::new();
        let read = self.told.seek(start);
        if let Err(error) = read.and_then(|_| self.told.read_to_end(&mut bytes)) {
            log::warn!("What a program wrote cannot be read: {error}");
        }
        let text = String::from_utf8_lossy(&bytes);
        Some(FinishedProcess {
            exit_code: code_of(status),
            output_lines: text.lines().map(str::to_owned).collect(),
            error_lines: Vec::new(),
        })
    }
}

/// On Windows a console program that a window program starts would open a window of its own.
pub fn hide_console(command: &mut Command) {
    #[cfg(windows)]
    {
        const CREATE_NO_WINDOW: u32 = 0x0800_0000;
        std::os::windows::process::CommandExt::creation_flags(command, CREATE_NO_WINDOW);
    }
    #[cfg(not(windows))]
    let _ = command;
}

pub fn find_executable_on_path(name: &str) -> Option<PathBuf> {
    which::which(name).ok()
}

/// What a program wrote, taken in whole lines.
#[derive(Default)]
struct LineBuffer {
    pending: Mutex<Vec<u8>>,
    is_closed: AtomicBool,
}

impl LineBuffer {
    fn read_all(&self, mut pipe: impl Read) {
        let mut buffer = vec![0; 64 * 1024];
        loop {
            match pipe.read(&mut buffer) {
                Ok(0) => break,
                Ok(size) => self.lock().extend(&buffer[..size]),
                Err(error) if error.kind() == std::io::ErrorKind::Interrupted => {}
                Err(_) => break,
            }
        }
        self.is_closed.store(true, Ordering::Release);
    }
    fn lock(&self) -> std::sync::MutexGuard<'_, Vec<u8>> {
        self.pending.lock().unwrap_or_else(PoisonError::into_inner)
    }
    fn is_closed(&self) -> bool {
        self.is_closed.load(Ordering::Acquire)
    }
    fn take_lines(&self) -> Vec<String> {
        // Asked first: a line without an end counts only when nothing follows it.
        let is_closed = self.is_closed();
        let mut pending = self.lock();
        let whole = if is_closed {
            pending.len()
        } else {
            memchr::memrchr(b'\n', &pending).map_or(0, |end| end + 1)
        };
        let text: Vec<u8> = pending.drain(..whole).collect();
        String::from_utf8_lossy(&text)
            .lines()
            .map(str::to_owned)
            .collect()
    }
}

/// A program that this one talks to. It ends with all that it started when this is dropped.
pub struct ChildProcess {
    tree: ProcessTree,
    input: Option<ChildStdin>,
    output: Arc<LineBuffer>,
    errors: Arc<LineBuffer>,
    threads: Vec<JoinHandle<()>>,
}

impl ChildProcess {
    pub fn start(mut command: Command) -> Result<Self> {
        command
            .stdin(Stdio::piped())
            .stdout(Stdio::piped())
            .stderr(Stdio::piped());
        let mut tree = ProcessTree::start(command)?;
        let (input, output, errors) = tree.take_pipes();
        let mut started = Self {
            tree,
            input,
            output: Arc::default(),
            errors: Arc::default(),
            threads: Vec::new(),
        };
        if let (Some(output), Some(errors)) = (output, errors) {
            let (output_lines, error_lines) = (started.output.clone(), started.errors.clone());
            started.threads = vec![
                std::thread::spawn(move || output_lines.read_all(output)),
                std::thread::spawn(move || error_lines.read_all(errors)),
            ];
        }
        Ok(started)
    }

    /// Fails when the program does not read any more.
    pub fn write(&mut self, bytes: &[u8]) -> Result<()> {
        let Some(input) = &mut self.input else {
            bail!("the program's input is closed");
        };
        input.write_all(bytes).map_err(|error| {
            Error::new(
                ErrorCode::IoFailed,
                format!("the program does not read: {error}"),
            )
        })
    }
    pub fn write_line(&mut self, line: &str) -> Result<()> {
        self.write(format!("{line}\n").as_bytes())
    }
    pub fn close_input(&mut self) {
        self.input = None;
    }
    /// Writes a long last text and closes the input, both on another thread. Nobody hears of a program that ends before it
    /// has read all: its own output says why.
    pub fn write_last(&mut self, text: impl FnOnce() -> String + Send + 'static) {
        if let Some(mut input) = self.input.take() {
            self.threads.push(std::thread::spawn(move || {
                _ = input.write_all(text().as_bytes());
            }));
        }
    }

    pub fn take_output_lines(&mut self) -> Vec<String> {
        self.output.take_lines()
    }
    pub fn take_error_lines(&mut self) -> Vec<String> {
        self.errors.take_lines()
    }

    pub fn is_running(&mut self) -> bool {
        self.tree.exit_code().is_none()
    }
    /// `None` until the program has ended and all that it wrote has arrived.
    pub fn exit_code(&mut self) -> Option<i32> {
        let code = self.tree.exit_code()?;
        (self.output.is_closed() && self.errors.is_closed()).then_some(code)
    }
}

impl Drop for ChildProcess {
    fn drop(&mut self) {
        self.tree.kill();
        self.close_input();
        for thread in self.threads.drain(..) {
            _ = thread.join();
        }
    }
}

/// As a shell counts it: 128 and the signal for a program that a signal ended.
pub(crate) fn code_of(status: ExitStatus) -> i32 {
    #[cfg(unix)]
    if let Some(signal) = std::os::unix::process::ExitStatusExt::signal(&status) {
        return 128 + signal;
    }
    status.code().unwrap_or(-1)
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct FinishedProcess {
    pub exit_code: i32,
    pub output_lines: Vec<String>,
    pub error_lines: Vec<String>,
}

impl FinishedProcess {
    /// What an engine's program that failed says is wrong: its log from the first error on.
    pub fn engine_error(&self) -> String {
        const MARK: &str = "[ERROR]";
        let lines: Vec<_> = self.output_lines.iter().chain(&self.error_lines).collect();
        let first = lines.iter().position(|line| line.contains(MARK));
        let mut told = Vec::new();
        for line in &lines[first.unwrap_or(0)..] {
            let line = line.trim_start_matches(MARK).trim_start_matches("[Cli]");
            told.push(line.trim_start_matches("Error:").trim());
        }
        if told.is_empty() {
            format!("exit code {}", self.exit_code)
        } else {
            told.join("\n")
        }
    }

    /// What a cargo command that failed says is wrong: what it wrote from the first error on.
    pub fn cargo_error(&self) -> String {
        let is_error = |line: &String| line.starts_with("error");
        let first = self.error_lines.iter().position(is_error);
        self.error_lines[first.unwrap_or(0)..].join("\n")
    }
}

/// Runs a program without input to its end. `Cancelled` once `stop` is set, which ends the program.
pub fn run(
    command: Command,
    stop: &AtomicBool,
    mut while_running: impl FnMut(),
) -> Result<FinishedProcess> {
    run_and_read(command, stop, |_| while_running())
}

/// Runs a program without input to its end, and logs what it writes as errors, such as the progress of cargo, at once.
pub fn run_and_log(command: Command) -> Result<FinishedProcess> {
    run_and_read(command, &AtomicBool::new(false), |new_lines| {
        for line in new_lines {
            log::info!("{line}");
        }
    })
}

/// `while_running` gets the lines that the program wrote as errors since the last time.
fn run_and_read(
    command: Command,
    stop: &AtomicBool,
    mut while_running: impl FnMut(&[String]),
) -> Result<FinishedProcess> {
    let mut process = ChildProcess::start(command)?;
    process.close_input();
    let mut error_lines = Vec::new();
    let exit_code = loop {
        // Asked first: what the program wrote before it ended is then there to be taken.
        let exit_code = process.exit_code();
        let new_lines = process.take_error_lines();
        while_running(&new_lines);
        error_lines.extend(new_lines);
        if let Some(code) = exit_code {
            break code;
        }
        if stop.load(Ordering::Relaxed) {
            return Err(Error::new(ErrorCode::Cancelled, "stopped"));
        }
        sleep(Duration::from_millis(10));
    };
    Ok(FinishedProcess {
        exit_code,
        output_lines: process.take_output_lines(),
        error_lines,
    })
}

/// As `run`, but an exit code other than 0 is an error with the last line the program wrote as an error.
pub fn run_to_end(command: Command, stop: &AtomicBool, while_running: impl FnMut()) -> Result<()> {
    let finished = run(command, stop, while_running)?;
    if finished.exit_code == 0 {
        return Ok(());
    }
    let last_error = finished
        .error_lines
        .into_iter()
        .rfind(|line| !line.is_empty());
    Err(Error::invalid(last_error.unwrap_or_else(|| {
        format!("exit code {}", finished.exit_code)
    })))
}
