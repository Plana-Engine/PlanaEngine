//! Work on other threads.

use std::thread::{JoinHandle, ScopedJoinHandle};

/// A frame does not wait for it. Dropping it does.
pub struct Background<T>(Option<JoinHandle<T>>);

impl<T: Send + 'static> Background<T> {
    pub fn start(name: &str, work: impl FnOnce() -> T + Send + 'static) -> Self {
        let thread = std::thread::Builder::new().name(name.to_owned());
        Self(Some(
            thread.spawn(work).expect("the system has threads left"),
        ))
    }

    pub fn is_finished(&self) -> bool {
        self.0.as_ref().is_some_and(JoinHandle::is_finished)
    }

    /// Waits for it.
    pub fn finish(mut self) -> T {
        let thread = self.0.take().expect("it is only taken here and in drop");
        thread
            .join()
            .unwrap_or_else(|panic| std::panic::resume_unwind(panic))
    }
}

impl<T> Drop for Background<T> {
    fn drop(&mut self) {
        if let Some(thread) = self.0.take() {
            // Nobody wants the result any more, and a panic was reported where it happened.
            let _ = thread.join();
        }
    }
}

/// Waits for a thread of a scope.
pub fn finish<T>(thread: ScopedJoinHandle<'_, T>) -> T {
    thread
        .join()
        .unwrap_or_else(|panic| std::panic::resume_unwind(panic))
}

/// Makes one thing from each item, all at once. The threads are not those that the frames calculate with, as a driver
/// may take seconds for a pipeline.
pub fn make_all<T: Send, M: Send, const N: usize>(
    items: [T; N],
    make: impl Fn(T) -> M + Sync,
) -> [M; N] {
    let make = &make;
    std::thread::scope(|scope| {
        let threads = items.map(|item| scope.spawn(move || make(item)));
        threads.map(finish)
    })
}
