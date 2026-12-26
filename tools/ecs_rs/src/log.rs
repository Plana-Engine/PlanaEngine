use std::cell::RefCell;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Level {
    Warn,
    Error,
}

thread_local! {
    static CAPTURED: RefCell<Option<Vec<(Level, String)>>> = const { RefCell::new(None) };
}

pub fn write(level: Level, message: &str) {
    let kept = CAPTURED.with_borrow_mut(|captured| {
        captured.as_mut().map(|lines| lines.push((level, message.to_owned()))).is_some()
    });
    if !kept {
        eprintln!("[{level:?}] {message}");
    }
}

/// Runs `body` and returns what this thread logged meanwhile instead of printing it.
pub fn capture<T>(body: impl FnOnce() -> T) -> (T, Vec<(Level, String)>) {
    CAPTURED.set(Some(Vec::new()));
    let result = body();
    (result, CAPTURED.take().unwrap_or_default())
}

#[macro_export]
macro_rules! warn {
    ($($text:tt)*) => { $crate::log::write($crate::log::Level::Warn, &format!($($text)*)) };
}
#[macro_export]
macro_rules! error {
    ($($text:tt)*) => { $crate::log::write($crate::log::Level::Error, &format!($($text)*)) };
}
