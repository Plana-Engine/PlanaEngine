//! Fails a test in which the engine logs an error: the engine goes on after one, so nothing else would show it.

use std::sync::{Arc, Mutex, PoisonError};
use std::thread::{self, ThreadId};

use plana_core::logging::{self, Level, Listening};

/// Listens until it is dropped, and fails the test then at the latest.
pub(crate) struct LoggedErrors {
    texts: Arc<Mutex<Vec<String>>>,
    _listening: Listening,
}

impl LoggedErrors {
    /// All systems of a game run on the thread that ticks it. Other tests of the program run on other threads.
    pub fn of_this_thread() -> Self {
        Self::listen(Some(thread::current().id()))
    }

    pub fn of_every_thread() -> Self {
        Self::listen(None)
    }

    fn listen(only: Option<ThreadId>) -> Self {
        logging::start();
        let texts = Arc::new(Mutex::new(Vec::new()));
        let kept = texts.clone();
        let listening = logging::listen(move |message| {
            let is_ours = only.is_none_or(|thread| thread == thread::current().id());
            if message.level == Level::Error && is_ours {
                let mut kept = kept.lock().unwrap_or_else(PoisonError::into_inner);
                kept.push(message.text.to_owned());
            }
        });
        Self {
            texts,
            _listening: listening,
        }
    }

    /// For a runtime that did not start: whoever asked for it has its error, as on a machine that cannot draw.
    pub fn forget(&self) {
        self.take();
    }

    fn take(&self) -> Vec<String> {
        std::mem::take(&mut *self.texts.lock().unwrap_or_else(PoisonError::into_inner))
    }

    pub fn assert_none(&self) {
        let texts = self.take();
        assert!(texts.is_empty(), "the engine logged errors: {texts:#?}");
    }
}

impl Drop for LoggedErrors {
    fn drop(&mut self) {
        if !thread::panicking() {
            self.assert_none();
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    #[should_panic(expected = "a door has no hinge")]
    fn an_error_fails_the_test() {
        let _errors = LoggedErrors::of_this_thread();
        log::error!("a door has no hinge");
    }

    #[test]
    fn a_warning_and_the_error_of_another_test_do_not() {
        let _errors = LoggedErrors::of_this_thread();
        log::warn!("a door creaks");
        let other_test = thread::spawn(|| log::error!("another door has no hinge"));
        other_test.join().unwrap();
    }
}
