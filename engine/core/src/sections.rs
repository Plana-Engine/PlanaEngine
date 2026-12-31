//! Named sections of engine code and the time that they take on the thread that runs the frames, or on the one that
//! draws. What these only wait for is a section too. The work of other threads is a section to them, so that a wait can
//! tell which part of it took long. All of it only while there is a `Measuring`.

use std::collections::VecDeque;
use std::sync::{Arc, Mutex, MutexGuard, PoisonError, Weak};
use std::time::{Duration, Instant};

use crate::measuring::Measuring;
use crate::thread_clock::ThreadMoment;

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
    /// The work of another thread that the longest run waited for, or the part of it that took most of the wait. Only of
    /// a section that waits for such work, when it took long.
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
        let sections = Arc::new(Mutex::new(Sections::default()));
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

struct Running<'a> {
    awaited: &'a [&'static str],
}

impl<'a> Running<'a> {
    fn start(name: &'static str, awaited: &'a [&'static str]) -> Self {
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
            });
        });
        Self { awaited }
    }
}

impl Drop for Running<'_> {
    fn drop(&mut self) {
        let Some((place, start, time)) = with_own(Sections::end_last) else {
            return;
        };
        let Some(first) = self.awaited.first().filter(|_| time >= LONG_WAIT) else {
            return;
        };
        // Not while the own sections are locked: two threads may look at each other.
        let part = longest_part(self.awaited, start, start + time);
        with_own(|sections| {
            let section = &mut sections.known[place];
            if time > section.longest_wait {
                section.longest_wait = time;
                section.waited_for = part.or(Some(*first));
            }
        });
    }
}

/// Which work with one of these names took most of this time, or which section in it when that was most of it.
fn longest_part(names: &[&str], start: Instant, end: Instant) -> Option<&'static str> {
    let threads: Vec<_> = lock(&THREADS).iter().filter_map(Weak::upgrade).collect();
    let overlap = |work: &Work| {
        let shared = work.end.min(end);
        shared.saturating_duration_since(work.start.max(start))
    };
    let mut best: Option<(Duration, &'static str)> = None;
    for thread in threads {
        let works = lock(&thread).works(end);
        let named = works.iter().filter(|work| names.contains(&work.name));
        let Some(mut work) = named.max_by_key(|work| overlap(work)) else {
            continue;
        };
        let longest = overlap(work);
        while let Some(inner) = works
            .iter()
            .filter(|inner| inner.depth == work.depth + 1)
            .filter(|inner| inner.start >= work.start && inner.end <= work.end)
            .find(|inner| overlap(inner) * 2 > longest)
        {
            work = inner;
        }
        if !longest.is_zero() && best.is_none_or(|(most, _)| longest > most) {
            best = Some((longest, work.name));
        }
    }
    best.map(|(_, name)| name)
}

/// Runs `act` as a section with this name, which begins with the module like the name of a system. For steps of a frame,
/// not for each of many things: measuring takes up to a microsecond.
pub fn time<R>(name: &'static str, act: impl FnOnce() -> R) -> R {
    let _running = Measuring::is_on().then(|| Running::start(name, &[]));
    act()
}

/// Like `time`, for an `act` that waits until another thread did the work that the sections `awaited` measure.
pub fn wait_for<R>(name: &'static str, awaited: &[&'static str], act: impl FnOnce() -> R) -> R {
    let _running = Measuring::is_on().then(|| Running::start(name, awaited));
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
    /// Returns its place, its start and how long it took.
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
        Some((open.place, open.start, time))
    }

    /// With what still runs.
    fn works(&self, now: Instant) -> Vec<Work> {
        let open = self.open.iter().enumerate();
        let open = open.map(|(depth, open)| Work {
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
    use std::sync::{RwLock, RwLockReadGuard};
    use std::thread::sleep;

    use super::*;

    /// Not in the test that measures nothing.
    static MEASURES: RwLock<()> = RwLock::new(());

    fn measure() -> (RwLockReadGuard<'static, ()>, Measuring) {
        let turn = MEASURES.read().unwrap_or_else(PoisonError::into_inner);
        (turn, Measuring::start())
    }

    #[test]
    fn nothing_is_measured_while_nobody_asks() {
        let _alone = MEASURES.write().unwrap_or_else(PoisonError::into_inner);
        time("unasked", || {
            let measuring = Measuring::start();
            time("asked", || drop(measuring));
            time("unasked_again", || {});
        });
        assert_eq!(shape(&take()), [("asked", None, 0, 1)]);
    }

    fn shape(taken: &[SectionTime]) -> Vec<(&str, Option<&str>, u32, u32)> {
        let sections = taken.iter();
        sections
            .map(|it| (it.name, it.within, it.depth, it.runs))
            .collect()
    }

    #[test]
    fn sections_are_told_within_those_they_ran_in_slowest_first() {
        let _measuring = measure();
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

    /// What a wait tells while another thread does `work`, which is still open or not when the wait ends.
    fn waited_for(awaited: &[&'static str], is_over: bool) -> Option<&'static str> {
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
        wait_for("wait", awaited, || done.recv().unwrap());
        leave.send(()).unwrap();
        worker.join().unwrap();
        take()[0].waited_for
    }

    #[test]
    fn a_wait_tells_which_part_of_the_awaited_work_took_long() {
        let _measuring = measure();
        for is_over in [true, false] {
            assert_eq!(waited_for(&["other", "work"], is_over), Some("work.slow"));
        }
    }

    #[test]
    fn a_wait_never_names_work_that_only_ran_meanwhile() {
        let _measuring = measure();
        assert_eq!(waited_for(&["not_begun"], true), Some("not_begun"));
        assert_eq!(waited_for(&[], true), None);
    }

    #[test]
    fn a_short_wait_names_nothing() {
        let _measuring = measure();
        wait_for("wait", &["work"], || {});
        assert_eq!(take()[0].waited_for, None);
    }

    #[test]
    fn a_first_long_wait_shows_in_the_section_around_it() {
        let _measuring = measure();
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
        let _measuring = measure();
        let failed = catch_unwind(AssertUnwindSafe(|| time("fails", || panic!("on purpose"))));
        assert!(failed.is_err());
        time("next", || {});
        let taken = take();
        let mut names: Vec<_> = taken.iter().map(|it| (it.name, it.within)).collect();
        names.sort_unstable();
        assert_eq!(names, [("fails", None), ("next", None)]);
    }
}
