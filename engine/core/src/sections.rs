//! Named sections of engine code and the time that they take on the thread that runs the frames, or on the one that
//! draws. What these only wait for is a section too, as what other threads do cannot be seen here.

use std::cell::RefCell;
use std::time::{Duration, Instant};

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
}

struct Section {
    name: &'static str,
    parent: Option<usize>,
    runs: u32,
    time: Duration,
}

/// Every section that ever ran keeps its place, so that measuring one takes no memory anew.
#[derive(Default)]
struct Sections {
    known: Vec<Section>,
    running: Option<usize>,
}

thread_local! {
    static SECTIONS: RefCell<Sections> = RefCell::default();
}

struct Running {
    place: usize,
    start: Instant,
}

impl Running {
    fn start(name: &'static str) -> Self {
        let place = SECTIONS.with_borrow_mut(|sections| {
            let parent = sections.running;
            let is_it = |known: &Section| known.parent == parent && known.name == name;
            let place = sections.known.iter().position(is_it);
            let place = place.unwrap_or_else(|| {
                sections.known.push(Section {
                    name,
                    parent,
                    runs: 0,
                    time: Duration::ZERO,
                });
                sections.known.len() - 1
            });
            sections.running = Some(place);
            place
        });
        Self {
            place,
            start: Instant::now(),
        }
    }
}

impl Drop for Running {
    fn drop(&mut self) {
        let time = self.start.elapsed();
        SECTIONS.with_borrow_mut(|sections| {
            let section = &mut sections.known[self.place];
            section.runs += 1;
            section.time += time;
            sections.running = section.parent;
        });
    }
}

/// Runs `act` as a section with this name, which begins with the module like the name of a system. For steps of a frame,
/// not for each of many things: measuring takes a part of a microsecond.
pub fn time<R>(name: &'static str, act: impl FnOnce() -> R) -> R {
    let _running = Running::start(name);
    act()
}

/// What ran on this thread since the last call. What ran in a section follows it, the slowest first.
pub fn take() -> Vec<SectionTime> {
    SECTIONS.with_borrow_mut(|sections| {
        let mut taken = Vec::new();
        sections.list_within(None, 0, &mut taken);
        for section in &mut sections.known {
            section.runs = 0;
            section.time = Duration::ZERO;
        }
        taken
    })
}

impl Sections {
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
            });
            self.list_within(Some(place), depth + 1, listed);
        }
    }
}

#[cfg(test)]
mod tests {
    use std::panic::{AssertUnwindSafe, catch_unwind};
    use std::thread::sleep;

    use super::*;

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
