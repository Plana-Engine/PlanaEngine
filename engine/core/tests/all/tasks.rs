//! The queue to which a nested job goes must still be able to make progress.

use std::sync::Arc;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::time::Duration;

use plana_core::background::Prepared;
use plana_core::blocking::{self, Task};

#[test]
fn a_shared_preparation_runs_once() {
    let calls = Arc::new(AtomicUsize::new(0));
    let count = calls.clone();
    let made = Prepared::new("test.prepare", move || {
        count.fetch_add(1, Ordering::Relaxed)
    });
    assert_eq!(rayon::join(|| *made.get(), || *made.get()), (0, 0));
    assert_eq!(calls.load(Ordering::Relaxed), 1);
}

#[test]
fn nested_driver_work_stays_on_the_same_bounded_pool() {
    let (done, ready) = std::sync::mpsc::channel();
    let task = Task::start("test.driver", move || {
        let indices = blocking::map((0..64).collect(), |index| {
            let thread = std::thread::current();
            assert!(thread.name().unwrap().starts_with("blocking "));
            blocking::join(|| index, || rayon::current_thread_index().unwrap())
        });
        let nested = Task::start("test.nested", rayon::current_num_threads);
        let _ = done.send((indices, nested.finish()));
    });
    let (indices, workers) = ready.recv_timeout(Duration::from_secs(10)).unwrap();
    task.finish();
    assert!(workers <= std::thread::available_parallelism().unwrap().get());
    for (expected, (index, worker)) in indices.into_iter().enumerate() {
        assert_eq!(index, expected);
        assert!(worker < workers);
    }
}

#[test]
fn dropping_a_task_waits_for_the_last_write() {
    let (done, ready) = std::sync::mpsc::channel();
    drop(Task::start("test.write", move || done.send(()).unwrap()));
    assert_eq!(ready.try_recv(), Ok(()));
}
