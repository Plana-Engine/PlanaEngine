//! Where the messages of the `log` crate's macros go: the console, and whoever listens.

use std::cell::Cell;
use std::collections::{BTreeMap, VecDeque};
use std::io::{self, Write};
use std::path::Path;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, LazyLock, Mutex, MutexGuard, Once, PoisonError, RwLock};
use std::time::Instant;

pub use log::{Level, LevelFilter};
use log::{Log, Metadata, Record};

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Context {
    /// Empty outside a system.
    pub system: &'static str,
    pub tick: u64,
}

pub struct Message<'a> {
    pub level: Level,
    pub category: &'a str,
    pub text: &'a str,
    pub file: &'a str,
    pub line: u32,
    /// Since the program first logged something.
    pub time_ns: u64,
    pub context: Context,
}

type Listener = Arc<dyn Fn(&Message) + Send + Sync>;

struct Logger {
    listeners: Mutex<(u64, Vec<(u64, Listener)>)>,
    levels: RwLock<(LevelFilter, BTreeMap<String, LevelFilter>)>,
    console: AtomicBool,
    start: Instant,
}

static LOGGER: LazyLock<Logger> = LazyLock::new(|| Logger {
    listeners: Mutex::default(),
    levels: RwLock::new((LevelFilter::Info, BTreeMap::new())),
    console: AtomicBool::new(true),
    start: Instant::now(),
});

thread_local! {
    static CONTEXT: Cell<Context> = const { Cell::new(Context { system: "", tick: 0 }) };
}

/// "Cooker" for `plana_cooker::texture`, "RenderExtract" for `plana_render_extract`, "wgpu" for a library.
fn category_of(target: &str) -> String {
    let crate_name = target.split("::").next().unwrap_or_default();
    let Some(module) = crate_name.strip_prefix("plana_") else {
        return crate_name.to_owned();
    };
    let capitalized = |word: &str| {
        let mut letters = word.chars();
        letters.next().map_or_else(String::new, |first| {
            first.to_ascii_uppercase().to_string() + letters.as_str()
        })
    };
    module.split('_').map(capitalized).collect()
}

fn lock<T>(mutex: &Mutex<T>) -> MutexGuard<'_, T> {
    mutex.lock().unwrap_or_else(PoisonError::into_inner)
}

impl Logger {
    fn level_of(&self, category: &str) -> LevelFilter {
        let levels = self.levels.read().unwrap_or_else(PoisonError::into_inner);
        levels.1.get(category).copied().unwrap_or(levels.0)
    }
}

impl Log for Logger {
    fn enabled(&self, metadata: &Metadata) -> bool {
        metadata.level() <= self.level_of(&category_of(metadata.target()))
    }

    fn log(&self, record: &Record) {
        let category = category_of(record.target());
        if record.level() > self.level_of(&category) {
            return;
        }
        let text = record.args().to_string();
        let message = Message {
            level: record.level(),
            category: &category,
            text: &text,
            file: record.file().unwrap_or_default(),
            line: record.line().unwrap_or_default(),
            time_ns: u64::try_from(self.start.elapsed().as_nanos()).unwrap_or(u64::MAX),
            context: CONTEXT.get(),
        };
        if self.console.load(Ordering::Relaxed) {
            // Whoever started the program may have stopped listening.
            _ = writeln!(io::stderr(), "[{}][{category}] {text}", message.level);
        }
        // Copied, so that a listener may log or stop listening.
        let listeners: Vec<Listener> = lock(&self.listeners)
            .1
            .iter()
            .map(|(_, listener)| listener.clone())
            .collect();
        for listener in listeners {
            listener(&message);
        }
    }

    fn flush(&self) {}
}

/// Sends the messages of the whole program here; every program calls it first.
pub fn start() {
    static STARTED: Once = Once::new();
    STARTED.call_once(|| {
        if log::set_logger(&*LOGGER).is_ok() {
            log::set_max_level(LevelFilter::Info);
        }
    });
}

fn change_levels(change: impl FnOnce(&mut (LevelFilter, BTreeMap<String, LevelFilter>))) {
    let mut levels = LOGGER
        .levels
        .write()
        .unwrap_or_else(PoisonError::into_inner);
    change(&mut levels);
    log::set_max_level(levels.1.values().copied().fold(levels.0, Ord::max));
}

pub fn set_level(level: LevelFilter) {
    change_levels(|levels| *levels = (level, BTreeMap::new()));
}

pub fn set_category_level(category: &str, level: LevelFilter) {
    change_levels(|levels| _ = levels.1.insert(category.to_owned(), level));
}

/// The lowest level that is kept, and that of the categories with one of their own.
pub fn levels() -> (LevelFilter, BTreeMap<String, LevelFilter>) {
    LOGGER
        .levels
        .read()
        .unwrap_or_else(PoisonError::into_inner)
        .clone()
}

pub fn set_console(enabled: bool) {
    LOGGER.console.store(enabled, Ordering::Relaxed);
}

/// Listens until it is dropped.
pub struct Listening(u64);

pub fn listen(listener: impl Fn(&Message) + Send + Sync + 'static) -> Listening {
    let mut listeners = lock(&LOGGER.listeners);
    listeners.0 += 1;
    let id = listeners.0;
    listeners.1.push((id, Arc::new(listener)));
    Listening(id)
}

impl Drop for Listening {
    fn drop(&mut self) {
        lock(&LOGGER.listeners).1.retain(|(id, _)| *id != self.0);
    }
}

/// The system that runs on this thread, for a crash report.
pub fn context() -> Context {
    CONTEXT.get()
}

/// What this thread logs in `body` is marked with the system and tick.
pub fn in_context<T>(context: Context, body: impl FnOnce() -> T) -> T {
    struct Restore(Context);
    impl Drop for Restore {
        fn drop(&mut self) {
            CONTEXT.set(self.0);
        }
    }
    let _restore = Restore(CONTEXT.replace(context));
    body()
}

/// Runs `body` and returns what this thread logged meanwhile, for tests.
pub fn capture<T>(body: impl FnOnce() -> T) -> (T, Vec<(Level, String)>) {
    start();
    let captured = Arc::new(Mutex::new(Vec::new()));
    let (kept, thread) = (captured.clone(), std::thread::current().id());
    let listening = listen(move |message| {
        if std::thread::current().id() == thread {
            lock(&kept).push((message.level, message.text.to_owned()));
        }
    });
    let result = body();
    drop(listening);
    let lines = std::mem::take(&mut *lock(&captured));
    (result, lines)
}

#[derive(Clone, Debug)]
pub struct HistoryEntry {
    pub sequence: u64,
    pub level: Level,
    pub category: String,
    pub text: String,
    /// "file.rs:12" of a warning or an error.
    pub source: String,
    pub context: Context,
    pub time_ns: u64,
}

#[derive(Debug, Default)]
pub struct HistoryPart {
    pub entries: Vec<HistoryEntry>,
    pub last_sequence: u64,
    /// Newer than the asked sequence, but no longer kept.
    pub evicted: u64,
    pub over_limit: usize,
}

/// The latest messages, for tools that ask for them later.
pub struct History {
    kept: Arc<Mutex<Kept>>,
    _listening: Listening,
}

struct Kept {
    entries: VecDeque<HistoryEntry>,
    last_sequence: u64,
}

impl History {
    pub const DEFAULT_CAPACITY: usize = 2000;
    pub const MAX_TEXT_BYTES: usize = 4000;

    pub fn new(capacity: usize) -> Self {
        let kept = Arc::new(Mutex::new(Kept {
            entries: VecDeque::new(),
            last_sequence: 0,
        }));
        let shared = kept.clone();
        let listening = listen(move |message| lock(&shared).add(message, capacity.max(1)));
        Self {
            kept,
            _listening: listening,
        }
    }

    /// The newest `limit` entries after a sequence that are at least as severe as `least`, oldest first.
    pub fn read(&self, after: u64, least: Level, limit: usize) -> HistoryPart {
        let kept = lock(&self.kept);
        let oldest = kept
            .entries
            .front()
            .map_or(after, |entry| entry.sequence - 1);
        let wanted = || {
            kept.entries
                .iter()
                .filter(|entry| entry.sequence > after && entry.level <= least)
        };
        let over_limit = wanted().count().saturating_sub(limit);
        HistoryPart {
            entries: wanted().skip(over_limit).cloned().collect(),
            last_sequence: kept.last_sequence,
            evicted: oldest.saturating_sub(after),
            over_limit,
        }
    }

    pub fn count_after(&self, after: u64, level: Level) -> usize {
        lock(&self.kept)
            .entries
            .iter()
            .filter(|entry| entry.sequence > after && entry.level == level)
            .count()
    }

    pub fn last_sequence(&self) -> u64 {
        lock(&self.kept).last_sequence
    }
}

impl Kept {
    fn add(&mut self, message: &Message, capacity: usize) {
        let mut text = message.text.to_owned();
        if text.len() > History::MAX_TEXT_BYTES {
            text.truncate(text.floor_char_boundary(History::MAX_TEXT_BYTES));
            text += "...";
        }
        let file = Path::new(message.file)
            .file_name()
            .unwrap_or_default()
            .to_string_lossy();
        let source = if message.level <= Level::Warn && !file.is_empty() {
            format!("{file}:{}", message.line)
        } else {
            String::new()
        };
        self.last_sequence += 1;
        if self.entries.len() == capacity {
            self.entries.pop_front();
        }
        self.entries.push_back(HistoryEntry {
            sequence: self.last_sequence,
            level: message.level,
            category: message.category.to_owned(),
            text,
            source,
            context: message.context,
            time_ns: message.time_ns,
        });
    }
}

/// "warn", "Warning" or "ERROR" as a level.
pub fn parse_level(name: &str) -> Option<Level> {
    if name.eq_ignore_ascii_case("warning") {
        Some(Level::Warn)
    } else {
        name.parse().ok()
    }
}
