//! Many worlds at once.

use std::sync::atomic::{AtomicUsize, Ordering};
use std::thread;

/// Runs `work` for every item, each world stepping on one thread of its own.
///
/// Never `rayon::par_iter`: a world that steps inside a pool waits for a task of that pool, so as many worlds as
/// the pool has threads wait for each other for ever (rapier 0.36.1, `join_deferred_bvh_optimize`).
pub fn map_worlds<T: Sync, R: Send>(items: &[T], work: impl Fn(&T) -> R + Sync) -> Vec<R> {
    let next = AtomicUsize::new(0);
    let threads = thread::available_parallelism().map_or(1, usize::from);
    let mut results: Vec<(usize, R)> = thread::scope(|scope| {
        let workers: Vec<_> = (0..threads)
            .map(|_| {
                scope.spawn(|| {
                    on_one_thread(|| {
                        std::iter::from_fn(|| {
                            let index = next.fetch_add(1, Ordering::Relaxed);
                            items.get(index).map(|item| (index, work(item)))
                        })
                        .collect::<Vec<_>>()
                    })
                })
            })
            .collect();
        workers.into_iter().flat_map(|worker| worker.join().unwrap()).collect()
    });
    results.sort_by_key(|(index, _)| *index);
    results.into_iter().map(|(_, result)| result).collect()
}

pub fn on_one_thread<R: Send>(work: impl FnOnce() -> R + Send) -> R {
    on_threads(1, work)
}

pub fn on_threads<R: Send>(count: usize, work: impl FnOnce() -> R + Send) -> R {
    rayon::ThreadPoolBuilder::new().num_threads(count).build().unwrap().install(work)
}
