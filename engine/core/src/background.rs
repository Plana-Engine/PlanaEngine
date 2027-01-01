//! Work outside the frame pool. A deadline uses Prepared so it can start work still in the queue.

use std::ops::Deref;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, LazyLock};

use crate::workers::WorkerPool;

static THREADS: LazyLock<WorkerPool> = LazyLock::new(|| {
    let threads = (crate::workers::parallelism() / 2).max(1);
    WorkerPool::new("background", threads)
});

/// What `work` divides with rayon stays on these threads as well. `name` is that of a section.
pub fn spawn(name: &'static str, work: impl FnOnce() + Send + 'static) {
    THREADS.spawn(name, work);
}

/// Shared across snapshots. The first reader can start a queued job itself, even on a
/// single worker. Dropping all readers before it starts cancels it.
#[derive(Debug)]
pub struct Prepared<T>(Arc<Preparation<T>>);

#[derive(Debug)]
struct Preparation<T> {
    claimed: AtomicBool,
    value: LazyLock<T, Box<dyn FnOnce() -> T + Send>>,
}

impl<T: Send + Sync + 'static> Prepared<T> {
    pub fn new(name: &'static str, work: impl FnOnce() -> T + Send + 'static) -> Self {
        let value = Self(Arc::new(Preparation {
            claimed: AtomicBool::new(false),
            value: LazyLock::new(Box::new(work)),
        }));
        let queued = Arc::downgrade(&value.0);
        spawn(name, move || {
            // A reader may be running parallel work on this same pool. Never
            // block a worker on the queued copy of the work it just started.
            if let Some(value) = queued.upgrade()
                && !value.claimed.swap(true, Ordering::Relaxed)
            {
                LazyLock::force(&value.value);
            }
        });
        value
    }

    pub fn get(&self) -> &T {
        self.0.claimed.store(true, Ordering::Relaxed);
        LazyLock::force(&self.0.value)
    }
}

/// A value that is so large that freeing it takes long: a thread in the background does it, whoever held it last.
#[derive(Debug)]
pub struct FreedInBackground<T: Send + 'static>(Option<T>);

impl<T: Send + 'static> From<T> for FreedInBackground<T> {
    fn from(value: T) -> Self {
        Self(Some(value))
    }
}

impl<T: Send + 'static> Deref for FreedInBackground<T> {
    type Target = T;
    fn deref(&self) -> &T {
        self.0.as_ref().expect("only `drop` takes it")
    }
}

impl<T: Send + 'static> Drop for FreedInBackground<T> {
    fn drop(&mut self) {
        let value = self.0.take();
        spawn("background.free", move || drop(value));
    }
}

#[cfg(test)]
mod tests {
    use std::sync::mpsc::{Sender, channel};
    use std::thread;

    use super::*;

    struct TellsWhoFreedIt(Sender<Option<String>>);
    impl Drop for TellsWhoFreedIt {
        fn drop(&mut self) {
            let name = thread::current().name().map(str::to_owned);
            self.0.send(name).unwrap();
        }
    }

    #[test]
    fn a_background_thread_frees_the_value() {
        let (sender, freed_by) = channel();
        drop(FreedInBackground::from(TellsWhoFreedIt(sender)));
        let name = freed_by.recv().unwrap().unwrap();
        assert!(name.starts_with("background "), "{name}");
    }

    #[test]
    fn a_frame_calculates_while_all_background_threads_are_busy() {
        let (release, wait) = channel::<()>();
        let wait = std::sync::Arc::new(std::sync::Mutex::new(wait));
        for _ in 0..rayon::current_num_threads() {
            let wait = wait.clone();
            spawn("test.wait", move || {
                drop(wait.lock().map(|wait| wait.recv()));
            });
        }
        assert_eq!(rayon::join(|| 1, || 2), (1, 2));
        drop(release);
    }
}
