//! Work that no frame waits for. A frame that calculates in the common pool of rayon would wait there for such work too,
//! so it has threads of its own, and only half as many as the machine runs at once.

use std::ops::Deref;
use std::sync::LazyLock;

use rayon::{ThreadPool, ThreadPoolBuilder};

static THREADS: LazyLock<ThreadPool> = LazyLock::new(|| {
    let builder = ThreadPoolBuilder::new()
        .thread_name(|index| format!("background {index}"))
        .num_threads((rayon::current_num_threads() / 2).max(1));
    builder.build().expect("the background threads start")
});

/// What `work` divides with rayon stays on these threads as well.
pub fn spawn(work: impl FnOnce() + Send + 'static) {
    THREADS.spawn(work);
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
        spawn(move || drop(value));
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
            spawn(move || drop(wait.lock().map(|wait| wait.recv())));
        }
        assert_eq!(rayon::join(|| 1, || 2), (1, 2));
        drop(release);
    }
}
