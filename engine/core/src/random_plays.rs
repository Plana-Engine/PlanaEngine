//! For tests that try many random plays, to find what only goes wrong when several things come together.

use std::any::Any;
use std::cell::Cell;
use std::fmt::Debug;
use std::panic::{AssertUnwindSafe, catch_unwind, set_hook, take_hook};
use std::sync::Once;

use crate::random::RandomStream;

/// The first seed instead of 1, and how many plays each test tries instead of its own count.
pub const SEED_VARIABLE: &str = "PLANA_RANDOM_SEED";
pub const COUNT_VARIABLE: &str = "PLANA_RANDOM_PLAYS";

/// How often a failed play is tried with fewer steps.
const MAX_SHORTENING_RUNS: usize = 400;

thread_local! {
    static IS_QUIET: Cell<bool> = const { Cell::new(false) };
}

/// A panic of this thread that `body` causes is only returned, not printed.
fn catch_quietly(body: impl FnOnce()) -> Option<String> {
    static HOOK: Once = Once::new();
    HOOK.call_once(|| {
        let print = take_hook();
        set_hook(Box::new(move |panic| {
            if !IS_QUIET.get() {
                print(panic);
            }
        }));
    });
    IS_QUIET.set(true);
    let result = catch_unwind(AssertUnwindSafe(body));
    IS_QUIET.set(false);
    result.err().map(|panic| message_of(&*panic))
}

fn number_of(variable: &str) -> Option<u64> {
    let text = std::env::var(variable).ok()?;
    let number = text.parse();
    Some(number.unwrap_or_else(|_| panic!("{variable} is no whole number: '{text}'")))
}

fn message_of(panic: &(dyn Any + Send)) -> String {
    let text = panic.downcast_ref::<&str>().map(|text| (*text).to_owned());
    text.or_else(|| panic.downcast_ref::<String>().cloned())
        .unwrap_or_else(|| "it panicked".to_owned())
}

/// Plays the steps that `make` gives for each of `count` seeds. `play` panics when something is wrong; the shortest
/// play found that still goes wrong is then reported.
#[track_caller]
pub fn check_random_plays<Step: Clone + Debug>(
    count: u64,
    make: impl Fn(&mut RandomStream) -> Vec<Step>,
    play: impl Fn(&[Step]),
) {
    let first = number_of(SEED_VARIABLE).unwrap_or(1);
    let count = number_of(COUNT_VARIABLE).unwrap_or(count);
    let find_problem = |steps: &[Step]| catch_quietly(|| play(steps));
    for seed in (0..count).map(|index| first.wrapping_add(index)) {
        let steps = make(&mut RandomStream::new(seed));
        if let Some(problem) = find_problem(&steps) {
            let (steps, problem) = shorten(steps, problem, find_problem);
            panic!(
                "{problem}\nafter these steps, the shortest play found:\n{steps:#?}\n\
                 Play it again with {SEED_VARIABLE}={seed} {COUNT_VARIABLE}=1"
            );
        }
    }
}

/// Leaves out steps, many at once first, for as long as something still goes wrong.
fn shorten<Step: Clone>(
    mut steps: Vec<Step>,
    mut problem: String,
    find_problem: impl Fn(&[Step]) -> Option<String>,
) -> (Vec<Step>, String) {
    let mut runs = 0;
    let mut size = steps.len().div_ceil(2);
    while size > 0 {
        let mut start = 0;
        let mut is_shorter = false;
        while start < steps.len() && runs < MAX_SHORTENING_RUNS {
            let end = (start + size).min(steps.len());
            let fewer = [&steps[..start], &steps[end..]].concat();
            runs += 1;
            if let Some(still) = find_problem(&fewer) {
                (steps, problem) = (fewer, still);
                is_shorter = true;
            } else {
                start = end;
            }
        }
        if size > 1 {
            size /= 2;
        } else if !is_shorter || runs >= MAX_SHORTENING_RUNS {
            break;
        }
    }
    (steps, problem)
}
