use std::sync::atomic::{AtomicIsize, Ordering};
use std::sync::{LazyLock, Mutex, PoisonError};
use std::thread;

static IDLE_CORES: LazyLock<AtomicIsize> = LazyLock::new(|| {
    let cores = thread::available_parallelism().map_or(1, |count| isize::try_from(count.get()).unwrap_or(1));
    AtomicIsize::new(cores - 1)
});

fn try_take_idle_core() -> bool {
    IDLE_CORES.try_update(Ordering::Relaxed, Ordering::Relaxed, |idle| (idle > 0).then(|| idle - 1)).is_ok()
}

/// Gives every item to `body`, on this thread and the cores that no other call uses, so that a body may call it again.
pub fn for_each<T: Send>(items: impl ExactSizeIterator<Item = T> + Send, body: impl Fn(T) + Sync) {
    let count = items.len();
    let items = Mutex::new(items);
    let work = || {
        loop {
            let item = items.lock().unwrap_or_else(PoisonError::into_inner).next();
            let Some(item) = item else { return };
            body(item);
        }
    };
    thread::scope(|scope| {
        for _ in 1..count {
            if !try_take_idle_core() {
                break;
            }
            scope.spawn(|| {
                work();
                IDLE_CORES.fetch_add(1, Ordering::Relaxed);
            });
        }
        work();
    });
}

/// The result of `make` for every item, in their order.
pub fn map<T: Sync, R: Send>(items: &[T], make: impl Fn(&T) -> R + Sync) -> Vec<R> {
    let mut results: Vec<Option<R>> = items.iter().map(|_| None).collect();
    for_each(items.iter().zip(&mut results), |(item, result)| *result = Some(make(item)));
    results.into_iter().flatten().collect()
}
