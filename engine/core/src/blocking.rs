//! Driver calls and external compilers can block for seconds. Nested work shares
//! this pool, so neither shader count nor pipeline variants create more threads.

use std::panic::{AssertUnwindSafe, catch_unwind, resume_unwind};
use std::sync::mpsc::{Receiver, channel};
use std::sync::{Arc, LazyLock, OnceLock};

use rayon::prelude::*;

use crate::workers::{WorkerPool, parallelism};

static POOL: LazyLock<WorkerPool> = LazyLock::new(|| WorkerPool::new("blocking", parallelism()));

/// A detached read publishes its result through the owner's asset or streaming slot.
pub fn spawn(name: &'static str, work: impl FnOnce() + Send + 'static) {
    POOL.spawn(name, work);
}

pub fn for_each<T: Sync>(items: &[T], work: impl Fn(&T) + Sync + Send) {
    POOL.install(|| items.par_iter().for_each(work));
}

pub fn map<T: Send, R: Send>(items: Vec<T>, work: impl Fn(T) -> R + Sync + Send) -> Vec<R> {
    POOL.install(|| items.into_par_iter().map(work).collect())
}

pub fn join<A: Send, B: Send>(
    a: impl FnOnce() -> A + Send,
    b: impl FnOnce() -> B + Send,
) -> (A, B) {
    POOL.install(|| rayon::join(a, b))
}

pub fn scope<'a>(work: impl FnOnce(&rayon::Scope<'a>) + Send) {
    POOL.install(|| rayon::scope(work));
}

/// An asynchronous owner waits at shutdown too, before releasing the device.
pub struct Task<T> {
    done: Arc<OnceLock<()>>,
    result: Receiver<std::thread::Result<T>>,
}

impl<T: Send + 'static> Task<T> {
    pub fn start(name: &'static str, work: impl FnOnce() -> T + Send + 'static) -> Self {
        let (send, result) = channel();
        let done = Arc::new(OnceLock::new());
        let notify = done.clone();
        spawn(name, move || {
            let _ = send.send(catch_unwind(AssertUnwindSafe(work)));
            let _ = notify.set(());
        });
        Self { done, result }
    }

    pub fn finish(self) -> T {
        self.wait();
        let result = self
            .result
            .recv()
            .expect("the worker always sends its result");
        result.unwrap_or_else(|panic| resume_unwind(panic))
    }
}

impl<T> Task<T> {
    pub fn is_finished(&self) -> bool {
        self.done.get().is_some()
    }

    fn wait(&self) {
        if POOL.is_current() {
            while !self.is_finished() {
                rayon::yield_now();
            }
        } else {
            self.done.wait();
        }
    }
}

impl<T> Drop for Task<T> {
    fn drop(&mut self) {
        self.wait();
    }
}
