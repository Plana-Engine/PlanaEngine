//! Named sections of engine code and the time that they take on the thread that runs the frames, or on the one that
//! draws. What these only wait for is a section too. The work of other threads is a section to them, so that a wait can
//! tell what it was for.

use std::collections::VecDeque;
use std::sync::{Arc, Mutex, MutexGuard, PoisonError, Weak};
use std::time::{Duration, Instant};

use crate::thread_clock::{ThreadClock, ThreadMoment};

/// One section of a frame, within all that ran in it.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct SectionTime {
    pub name: &'static str,
    /// The section that it ran in, directly.
    pub within: Option<&'static str>,
    pub depth: u32,
    pub runs: u32,
    /// With what ran in it.
    pub ms: f64,
    /// How long of it the thread ran on a processor. The rest it waited, or the system ran others. `None` when it took
    /// long for the first time in a while: then only the section around it knows.
    pub ran_ms: Option<f64>,
    /// What another thread did during the longest wait, if a wait was long and something is known of it.
    pub waited_for: Option<&'static str>,
}

struct Section {
    name: &'static str,
    parent: Option<usize>,
    runs: u32,
    time: Duration,
    ran: Duration,
    /// Whether `ran` counts all of `time`.
    knows_ran: bool,
    /// How many of the next runs ask how long the thread ran, which takes most of what measuring costs.
    asking_runs: u32,
    longest_wait: Duration,
    waited_for: Option<&'static str>,
}

/// A section that did not end yet.
struct Open {
    place: usize,
    start: Instant,
    start_of_thread: Option<ThreadMoment>,
    /// In the sections that ran in it.
    waited_inside: Duration,
}

/// For threads that waited meanwhile.
#[derive(Clone, Copy)]
struct Work {
    name: &'static str,
    depth: usize,
    start: Instant,
    end: Instant,
}

/// Every section that ever ran keeps its place, so that measuring one takes no memory anew.
#[derive(Default)]
struct Sections {
    known: Vec<Section>,
    open: Vec<Open>,
    /// Of the thread that they run on.
    clock: Option<ThreadClock>,
    /// The newest ones that took long, in the order they ended.
    done: VecDeque<Work>,
}

/// A wait that is shorter is not looked into.
const LONG_WAIT: Duration = Duration::from_micros(500);
const LONG_WORK: Duration = Duration::from_micros(100);
const KEPT_WORK: usize = 64;

/// How many runs a section is asked after one that took long.
const ASKED_RUNS: u32 = 1000;

static THREADS: Mutex<Vec<Weak<Mutex<Sections>>>> = Mutex::new(Vec::new());

thread_local! {
    static SECTIONS: Arc<Mutex<Sections>> = {
        let sections = Arc::new(Mutex::new(Sections {
            clock: ThreadClock::of_this_thread(),
            ..Sections::default()
        }));
        let mut threads = lock(&THREADS);
        threads.retain(|thread| thread.strong_count() > 0);
        threads.push(Arc::downgrade(&sections));
        sections
    };
}

fn lock<T>(value: &Mutex<T>) -> MutexGuard<'_, T> {
    value.lock().unwrap_or_else(PoisonError::into_inner)
}

fn with_own<R>(act: impl FnOnce(&mut Sections) -> R) -> R {
    SECTIONS.with(|sections| act(&mut lock(sections)))
}

struct Running;

impl Running {
    fn start(name: &'static str) -> Self {
        with_own(|sections| {
            let parent = sections.open.last().map(|open| open.place);
            let is_it = |known: &Section| known.parent == parent && known.name == name;
            let place = sections.known.iter().position(is_it);
            let place = place.unwrap_or_else(|| {
                sections.known.push(Section {
                    name,
                    parent,
                    runs: 0,
                    time: Duration::ZERO,
                    ran: Duration::ZERO,
                    knows_ran: true,
                    asking_runs: 0,
                    longest_wait: Duration::ZERO,
                    waited_for: None,
                });
                sections.known.len() - 1
            });
            let section = &mut sections.known[place];
            let asks = section.asking_runs > 0;
            section.asking_runs = section.asking_runs.saturating_sub(1);
            sections.open.push(Open {
                place,
                start: Instant::now(),
                start_of_thread: asks.then(ThreadMoment::now),
                waited_inside: Duration::ZERO,
            });
        });
        Self
    }
}

impl Drop for Running {
    fn drop(&mut self) {
        let long_wait = with_own(Sections::end_last);
        if let Some((place, start, wait)) = long_wait {
            // Not while the own sections are locked: two threads may look at each other.
            let work = find_work(start, Instant::now());
            with_own(|sections| {
                let section = &mut sections.known[place];
                section.longest_wait = wait;
                section.waited_for = work;
            });
        }
    }
}

/// What another thread did for most of this time, as exactly as it is known.
fn find_work(start: Instant, end: Instant) -> Option<&'static str> {
    let threads: Vec<_> = lock(&THREADS).iter().filter_map(Weak::upgrade).collect();
    let overlap = |work: &Work| {
        let shared = work.end.min(end);
        shared.saturating_duration_since(work.start.max(start))
    };
    let mut best: Option<(Duration, &'static str)> = None;
    for thread in threads {
        if SECTIONS.with(|own| Arc::ptr_eq(own, &thread)) {
            continue;
        }
        let works = lock(&thread).works(end);
        let Some(mut work) = works.iter().max_by_key(|work| overlap(work)) else {
            continue;
        };
        let longest = overlap(work);
        // What ran in it tells more when it was most of it.
        while let Some(inner) = works
            .iter()
            .filter(|inner| inner.depth > work.depth && overlap(inner) * 2 >= longest)
            .min_by_key(|inner| inner.depth)
        {
            work = inner;
        }
        if best.is_none_or(|(most, _)| longest > most) {
            best = Some((longest, work.name));
        }
    }
    let (longest, name) = best?;
    (longest * 2 >= end - start).then_some(name)
}

/// Runs `act` as a section with this name, which begins with the module like the name of a system. For steps of a frame,
/// not for each of many things: measuring takes up to a microsecond.
pub fn time<R>(name: &'static str, act: impl FnOnce() -> R) -> R {
    let _running = Running::start(name);
    act()
}

/// What ran on this thread since the last call. What ran in a section follows it, the slowest first.
pub fn take() -> Vec<SectionTime> {
    with_own(|sections| {
        let mut taken = Vec::new();
        sections.list_within(None, 0, &mut taken);
        for section in &mut sections.known {
            section.runs = 0;
            section.time = Duration::ZERO;
            section.ran = Duration::ZERO;
            section.knows_ran = true;
            section.longest_wait = Duration::ZERO;
            section.waited_for = None;
        }
        taken
    })
}

impl Sections {
    /// Returns its place, its start and how long it waited when that is worth a look.
    fn end_last(&mut self) -> Option<(usize, Instant, Duration)> {
        let open = self.open.pop()?;
        let end = Instant::now();
        let time = end - open.start;
        let is_long = time >= LONG_WORK;
        let ran = (open.start_of_thread).map(|start| ThreadMoment::now().share_since(start));
        let section = &mut self.known[open.place];
        section.knows_ran &= ran.is_some() || !is_long;
        let ran = ran.map_or(time, |share| time.mul_f64(share));
        section.runs += 1;
        section.time += time;
        section.ran += ran;
        let waited = time.saturating_sub(ran);
        if let Some(outer) = self.open.last_mut() {
            outer.waited_inside += waited;
        }
        if is_long {
            section.asking_runs = ASKED_RUNS;
            if self.done.len() == KEPT_WORK {
                self.done.pop_front();
            }
            self.done.push_back(Work {
                name: section.name,
                depth: self.open.len(),
                start: open.start,
                end,
            });
        }
        let wait = waited.saturating_sub(open.waited_inside);
        let is_worth_it = wait >= LONG_WAIT && wait > section.longest_wait;
        is_worth_it.then_some((open.place, open.start, wait))
    }

    /// With what still runs, but not what itself still waits: that may be for the thread that asks.
    fn works(&self, now: Instant) -> Vec<Work> {
        let read = self.clock.as_ref().map(ThreadClock::read);
        let waits = |open: &Open| {
            let ran = read.zip(open.start_of_thread);
            ran.is_some_and(|(now, start)| now.share_since(start) < 0.5)
        };
        let open = self.open.iter().enumerate();
        let open = open
            .filter(|(_, open)| !waits(open))
            .map(|(depth, open)| Work {
                name: self.known[open.place].name,
                depth,
                start: open.start,
                end: now,
            });
        self.done.iter().copied().chain(open).collect()
    }

    fn list_within(&self, parent: Option<usize>, depth: u32, listed: &mut Vec<SectionTime>) {
        let known = self.known.iter().enumerate();
        let mut inside: Vec<_> = known
            .filter(|(_, section)| section.parent == parent && section.runs > 0)
            .collect();
        inside.sort_by_key(|(_, section)| std::cmp::Reverse(section.time));
        for (place, section) in inside {
            listed.push(SectionTime {
                name: section.name,
                within: parent.map(|parent| self.known[parent].name),
                depth,
                runs: section.runs,
                ms: section.time.as_secs_f64() * 1000.0,
                ran_ms: section
                    .knows_ran
                    .then_some(section.ran.as_secs_f64() * 1000.0),
                waited_for: section.waited_for,
            });
            self.list_within(Some(place), depth + 1, listed);
        }
    }
}

#[cfg(test)]
mod tests {
    use std::panic::{AssertUnwindSafe, catch_unwind};
    use std::sync::mpsc::channel;
    use std::thread::sleep;

    use super::*;

    /// For the tests that ask what other threads did, which those of other tests would answer too.
    static LOOKS_AT_OTHERS: Mutex<()> = Mutex::new(());

    fn shape(taken: &[SectionTime]) -> Vec<(&str, Option<&str>, u32, u32)> {
        let sections = taken.iter();
        sections
            .map(|it| (it.name, it.within, it.depth, it.runs))
            .collect()
    }

    #[test]
    fn sections_are_told_within_those_they_ran_in_slowest_first() {
        time("quick", || {});
        for _ in 0..2 {
            time("slow", || {
                time("part", || sleep(Duration::from_millis(2)));
            });
        }
        time("part", || {});
        let taken = take();
        assert_eq!(
            shape(&taken)[..2],
            [("slow", None, 0, 2), ("part", Some("slow"), 1, 2)]
        );
        assert_eq!(taken.len(), 4);
        assert!(taken[1].ms >= 4.0 && taken[0].ms >= taken[1].ms);
        assert_eq!(take(), []);
    }

    #[test]
    fn a_wait_tells_what_the_other_thread_did() {
        let _alone = lock(&LOOKS_AT_OTHERS);
        time("outer", || {
            time("wait", || sleep(LONG_WORK));
        });
        take();
        for is_over in [true, false] {
            let (sender, done) = channel();
            let (leave, may_leave) = channel::<()>();
            let worker = std::thread::spawn(move || {
                let tell = || {
                    sender.send(()).unwrap();
                    may_leave.recv().unwrap();
                };
                time("work", || {
                    time("work.quick", || {});
                    time("work.slow", || sleep(Duration::from_millis(30)));
                    if !is_over {
                        tell();
                    }
                });
                if is_over {
                    tell();
                }
            });
            time("outer", || time("wait", || done.recv().unwrap()));
            leave.send(()).unwrap();
            worker.join().unwrap();
            let taken = take();
            assert_eq!(taken[1].name, "wait");
            assert_eq!(taken[1].waited_for, Some("work.slow"));
            assert_eq!(taken[0].waited_for, None, "the wait was in another section");
            assert!(taken[1].ran_ms.unwrap() < taken[1].ms * 0.5, "{taken:?}");
        }
    }

    #[test]
    fn a_thread_that_still_waits_is_not_what_another_one_waits_for() {
        let _alone = lock(&LOOKS_AT_OTHERS);
        const WAIT: Duration = Duration::from_millis(30);
        let (begins, begun) = channel();
        let (leave, may_leave) = channel::<()>();
        let waiter = std::thread::spawn(move || {
            time("waits", || sleep(LONG_WORK));
            time("waits", || {
                begins.send(()).unwrap();
                may_leave.recv().unwrap();
            });
        });
        begun.recv().unwrap();
        for _ in 0..2 {
            time("card", || sleep(WAIT));
        }
        leave.send(()).unwrap();
        waiter.join().unwrap();
        let taken = take();
        assert_eq!((taken[0].name, taken[0].waited_for), ("card", None));
    }

    #[test]
    fn a_first_long_wait_shows_in_the_section_around_it() {
        time("outer", || sleep(LONG_WORK));
        assert_eq!(take()[0].ran_ms, None);
        time("outer", || {
            time("wait", || sleep(Duration::from_millis(10)));
        });
        let taken = take();
        assert!(taken[0].ran_ms.unwrap() < taken[0].ms * 0.5, "{taken:?}");
        assert_eq!((taken[1].name, taken[1].ran_ms), ("wait", None));
    }

    #[test]
    fn a_section_that_failed_is_left() {
        let failed = catch_unwind(AssertUnwindSafe(|| time("fails", || panic!("on purpose"))));
        assert!(failed.is_err());
        time("next", || {});
        let taken = take();
        let mut names: Vec<_> = taken.iter().map(|it| (it.name, it.within)).collect();
        names.sort_unstable();
        assert_eq!(names, [("fails", None), ("next", None)]);
    }
}
