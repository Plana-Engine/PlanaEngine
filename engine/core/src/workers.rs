//! The threads that work for the frame and beside it, and how busy they are.

use std::sync::atomic::{AtomicUsize, Ordering};
use std::sync::mpsc::{RecvTimeoutError, channel};
use std::sync::{Arc, LazyLock, Mutex, Once, PoisonError};
use std::time::Duration;

use rayon::{ThreadPool, ThreadPoolBuilder};

use crate::sections;
pub use crate::thread_clock::go_first;
use crate::thread_clock::{ThreadClock, ThreadMoment};

/// How long work that is waited for takes before the threads are woken again.
const WAKE_AGAIN_AFTER: Duration = Duration::from_millis(1);

/// Threads of their own for one kind of work, which live as long as the program.
pub(crate) struct WorkerPool {
    threads: ThreadPool,
    waiting: Arc<AtomicUsize>,
}

struct Worker {
    clock: ThreadClock,
    /// What the load is counted from, the older one first.
    marks: [ThreadMoment; 2],
}

struct KnownPool {
    name: &'static str,
    /// Nobody counts the work of the common pool of rayon.
    waiting: Option<Arc<AtomicUsize>>,
    workers: Vec<Worker>,
}

static POOLS: Mutex<Vec<KnownPool>> = Mutex::new(Vec::new());

fn with_pools<R>(act: impl FnOnce(&mut Vec<KnownPool>) -> R) -> R {
    act(&mut POOLS.lock().unwrap_or_else(PoisonError::into_inner))
}

fn add_pool(name: &'static str, waiting: Option<Arc<AtomicUsize>>) {
    with_pools(|pools| {
        pools.push(KnownPool {
            name,
            waiting,
            workers: Vec::new(),
        });
    });
}

fn add_this_thread(pool: &'static str) {
    let Some(clock) = ThreadClock::of_this_thread() else {
        return;
    };
    let marks = [clock.read(); 2];
    with_pools(|pools| {
        if let Some(pool) = pools.iter_mut().find(|known| known.name == pool) {
            pool.workers.push(Worker { clock, marks });
        }
    });
}

/// A solver that blocks workers at a barrier must have the whole pool to itself.
/// A second world must never join the first world's barrier.
pub fn run_barrier(wait: &'static str, name: &'static str, work: impl FnOnce() + Send) {
    static GROUP: LazyLock<Mutex<WorkerPool>> = LazyLock::new(|| {
        let threads = (parallelism() / 4).clamp(2, 8);
        Mutex::new(WorkerPool::for_frames("physics", threads))
    });
    match GROUP.try_lock() {
        Ok(pool) => pool.run(wait, name, work),
        Err(_) => sections::time(wait, work),
    }
}

// The first caller may itself be in a smaller, private pool.
pub(crate) fn parallelism() -> usize {
    let available = std::thread::available_parallelism().map_or(1, usize::from);
    std::env::var("RAYON_NUM_THREADS")
        .ok()
        .and_then(|count| count.parse::<usize>().ok())
        .filter(|&count| count > 0)
        .map_or(available, |count| count.min(available))
}

impl WorkerPool {
    pub(crate) fn install<T: Send>(&self, work: impl FnOnce() -> T + Send) -> T {
        self.threads.install(work)
    }

    pub(crate) fn is_current(&self) -> bool {
        self.threads.current_thread_index().is_some()
    }

    /// For work that no frame waits for.
    pub fn new(name: &'static str, threads: usize) -> Self {
        Self::start(name, threads, || ())
    }

    /// For work that a frame waits for.
    pub fn for_frames(name: &'static str, threads: usize) -> Self {
        Self::start(name, threads, go_first)
    }

    fn start(name: &'static str, threads: usize, prepare_thread: fn()) -> Self {
        let waiting = Arc::new(AtomicUsize::new(0));
        add_pool(name, Some(Arc::clone(&waiting)));
        let builder = ThreadPoolBuilder::new()
            .thread_name(move |index| format!("{name} {index}"))
            .start_handler(move |_| {
                add_this_thread(name);
                prepare_thread();
            })
            .num_threads(threads);
        Self {
            threads: builder.build().expect("the threads of a pool start"),
            waiting,
        }
    }

    /// Does the work later. `name` begins with the module, as that of a section.
    pub fn spawn(&self, name: &'static str, work: impl FnOnce() + Send + 'static) {
        let waiting = Arc::clone(&self.waiting);
        waiting.fetch_add(1, Ordering::Relaxed);
        self.threads.spawn(move || {
            waiting.fetch_sub(1, Ordering::Relaxed);
            sections::time(name, work);
        });
    }

    /// Waits for work that shares itself out over these threads, and that may block its thread until another one did a
    /// part of it. Rayon may fail to wake a thread for a job that comes from within the pool, about once in a million
    /// times, and then nobody would ever do that part. A job from outside always wakes one.
    ///
    /// `wait` is the section of the thread that waits, `name` that of the work.
    pub fn run(&self, wait: &'static str, name: &'static str, work: impl FnOnce() + Send) {
        sections::wait_for(wait, &[name], || self.run_and_wait(name, work));
    }

    fn run_and_wait(&self, name: &'static str, work: impl FnOnce() + Send) {
        let (done, is_done) = channel::<()>();
        self.threads.in_place_scope(|scope| {
            scope.spawn(move |_| {
                sections::time(name, work);
                drop(done);
            });
            while is_done.recv_timeout(WAKE_AGAIN_AFTER) == Err(RecvTimeoutError::Timeout) {
                scope.spawn(|_| ());
            }
        });
    }
}

/// Of the common pool of rayon, which the systems and the renderer share their work out over.
pub const FRAME_POOL: &str = "frame";

/// The calling thread makes the frames. It and the common pool of rayon run before other programs from now on, and
/// that pool is counted too. Without this the game stands still while other programs keep all processors busy.
/// Threads that no frame waits for must stay as they are, not below: they would not run at all then, and a frame may still
/// need what they hold.
pub fn start_frame_threads() {
    go_first();
    static ONCE: Once = Once::new();
    ONCE.call_once(|| {
        add_pool(FRAME_POOL, None);
        rayon::spawn_broadcast(|_| {
            add_this_thread(FRAME_POOL);
            go_first();
        });
    });
}

#[derive(Clone, Debug, PartialEq)]
pub struct PoolLoad {
    pub pool: &'static str,
    pub threads: usize,
    /// Which part of the time the threads worked, from 0 to 1. Looking for work counts as well.
    pub busy: f64,
    /// Work that no thread has begun. Unknown for the common pool of rayon.
    pub waiting: Option<usize>,
}

/// Since the last call of `forget_load`, or the one before when that was with `keeps_newest`.
pub fn loads() -> Vec<PoolLoad> {
    with_pools(|pools| {
        let loads = pools.iter().map(|pool| {
            let shares = pool.workers.iter();
            let shares = shares.map(|worker| worker.clock.read().share_since(worker.marks[0]));
            PoolLoad {
                pool: pool.name,
                threads: pool.workers.len(),
                busy: shares.sum::<f64>() / pool.workers.len().max(1) as f64,
                waiting: (pool.waiting.as_ref()).map(|waiting| waiting.load(Ordering::Relaxed)),
            }
        });
        loads.collect()
    })
}

/// Counts from now on, or with `keeps_newest` from the last call on, so that there is always something to tell.
pub fn forget_load(keeps_newest: bool) {
    with_pools(|pools| {
        for worker in pools.iter_mut().flat_map(|pool| &mut pool.workers) {
            let now = worker.clock.read();
            let oldest = if keeps_newest { worker.marks[1] } else { now };
            worker.marks = [oldest, now];
        }
    });
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn work_that_no_thread_has_begun_waits() {
        let pool = WorkerPool::new("test", 1);
        let (free, wait) = channel::<()>();
        let (begins, begun) = channel();
        let (ends, ended) = channel();
        pool.spawn("test.first", move || {
            begins.send(()).unwrap();
            wait.recv().unwrap();
        });
        begun.recv().unwrap();
        pool.spawn("test.second", move || ends.send(()).unwrap());
        let load = || {
            loads()
                .into_iter()
                .find(|load| load.pool == "test")
                .unwrap()
        };
        assert_eq!((load().threads, load().waiting), (1, Some(1)));
        free.send(()).unwrap();
        ended.recv().unwrap();
        assert_eq!(load().waiting, Some(0));
        let mut threads = 0;
        pool.run("test.wait", "test.shares", || {
            threads = rayon::current_num_threads();
        });
        assert_eq!(threads, 1);
    }
}
