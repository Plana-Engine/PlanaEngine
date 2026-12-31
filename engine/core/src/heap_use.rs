//! Who holds the memory of the process: the functions of this repository and of the game that asked for it while there
//! was a `Measuring`.

use std::cmp::Reverse;
use std::collections::BTreeMap;
use std::path::Path;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex, MutexGuard, PoisonError};
use std::time::Instant;

use rustc_hash::FxHashMap;

use crate::background;
use crate::heap_samples::{Stack, list_held};

const MOST_CALLERS: usize = 4;
/// Its containers are filled by others, who are told instead.
const TOOLBOX: &str = "core";
const UNNAMED: &str = "unnamed";
const CLOSURE: &str = "closure";

#[derive(Clone, Debug, PartialEq)]
pub struct HeapPart {
    /// The folder of a crate.
    pub name: String,
    pub bytes: u64,
    /// Since the last `reset_growth`, or since the first report.
    pub grown_bytes: i64,
}

#[derive(Clone, Debug, PartialEq)]
pub struct HeapUser {
    pub function: String,
    /// Those that called it, the nearest first.
    pub called_by: Vec<String>,
    pub bytes: u64,
    pub grown_bytes: i64,
}

/// An estimate from samples: 100 MB are right to about a seventh, 1 GB to a twentieth.
#[derive(Clone, Debug)]
pub struct HeapReport {
    pub made_at: Instant,
    pub bytes: u64,
    /// The largest first, as the users.
    pub parts: Vec<HeapPart>,
    pub users: Vec<HeapUser>,
}

#[derive(Default)]
struct Reports {
    latest: Option<Arc<HeapReport>>,
    before: Option<Vec<(Stack, f64)>>,
    /// Of an address: the functions of ours that are there, one inlined into the next, the innermost first.
    names: FxHashMap<usize, Vec<Function>>,
}

#[derive(Clone, Debug, PartialEq, Eq, PartialOrd, Ord)]
struct Function {
    module: Arc<str>,
    /// From the folder of the crate on.
    file: Arc<str>,
    name: Arc<str>,
}

static REPORTS: Mutex<Option<Reports>> = Mutex::new(None);
static IS_BEING_MADE: AtomicBool = AtomicBool::new(false);

fn lock() -> MutexGuard<'static, Option<Reports>> {
    REPORTS.lock().unwrap_or_else(PoisonError::into_inner)
}

/// The newest one that is ready. Finding names takes long the first time, so a thread in the background makes the next.
pub fn ask_for_report() -> Option<Arc<HeapReport>> {
    if !IS_BEING_MADE.swap(true, Ordering::AcqRel) {
        background::spawn("heap.report", || {
            make_report();
            IS_BEING_MADE.store(false, Ordering::Release);
        });
    }
    // The names are only looked at by the thread above, which holds the lock for a moment.
    lock().as_ref()?.latest.clone()
}

/// From now on the reports tell what grew since now.
pub fn reset_growth() {
    let held = list_held();
    lock().get_or_insert_default().before = Some(held);
}

fn make_report() {
    let held = list_held();
    let (before, mut names) = {
        let mut reports = lock();
        let reports = reports.get_or_insert_default();
        let before = reports.before.get_or_insert_with(|| held.clone()).clone();
        (before, std::mem::take(&mut reports.names))
    };
    let made_at = Instant::now();
    let mut users: BTreeMap<Vec<Function>, (f64, f64)> = BTreeMap::new();
    for (stack, bytes) in &held {
        users.entry(owners_of(stack, &mut names)).or_default().0 += bytes;
    }
    for (stack, bytes) in &before {
        users.entry(owners_of(stack, &mut names)).or_default().1 += bytes;
    }
    let report = Arc::new(HeapReport::new(made_at, &users));
    let mut reports = lock();
    let reports = reports.get_or_insert_default();
    reports.names = names;
    reports.latest = Some(report);
}

/// Who asked for it, and who called that. Empty when no name is known, as in a program without its debug symbols.
fn owners_of(stack: &Stack, names: &mut FxHashMap<usize, Vec<Function>>) -> Vec<Function> {
    let mut ours: Vec<Function> = Vec::new();
    for &address in &**stack {
        let named = names
            .entry(address)
            .or_insert_with(|| name_functions(address));
        for function in named {
            match ours.last_mut().filter(|last| last.file == function.file) {
                Some(last) if &*last.name == CLOSURE => *last = function.clone(),
                Some(last) if *last == *function || &*function.name == CLOSURE => {}
                _ => ours.push(function.clone()),
            }
        }
    }
    if ours.iter().any(|it| &*it.module != TOOLBOX) {
        ours.retain(|it| &*it.module != TOOLBOX);
    }
    ours.truncate(1 + MOST_CALLERS);
    ours
}

fn name_functions(address: usize) -> Vec<Function> {
    let mut found = Vec::new();
    backtrace::resolve(address as *mut _, |symbol| {
        let place = symbol.filename().and_then(find_our_place);
        if let (Some((module, file)), Some(name)) = (place, symbol.name()) {
            let name = shorten(&format!("{name:#}"));
            found.push(Function {
                file: format!("{module}/{file}").into(),
                module: module.into(),
                name: name.into(),
            });
        }
    });
    found
}

/// The folder of the crate and the file in it. `None` for the standard library, a crate that was downloaded and what
/// takes the samples.
fn find_our_place(file: &Path) -> Option<(String, String)> {
    let folders: Vec<_> = file.iter().filter_map(|folder| folder.to_str()).collect();
    let is_foreign = |folder: &&str| matches!(*folder, "rustc" | "registry" | "checkouts");
    if folders.iter().any(is_foreign) || file.ends_with("heap_samples.rs") {
        return None;
    }
    let source = folders
        .iter()
        .rposition(|&folder| folder == "src" || folder == "tests")?;
    let module = folders.get(source.checked_sub(1)?)?;
    Some(((*module).to_owned(), folders[source + 1..].join("/")))
}

/// `<a::B<c::D> as e::F>::g::<h>::{closure#0}` is `g`. Of what is inlined the symbols have no more than that.
fn shorten(name: &str) -> String {
    let mut depth = 0_u32;
    let mut outside = String::new();
    for (at, letter) in name.char_indices() {
        match letter {
            '<' | '{' | '(' => depth += 1,
            '>' if name[..at].ends_with('-') => {}
            '>' | '}' | ')' => depth = depth.saturating_sub(1),
            _ if depth == 0 => outside.push(letter),
            _ => {}
        }
    }
    let words = outside.split(|it: char| !it.is_alphanumeric() && it != '_');
    // Windows writes `closure$0`.
    let mut names = words.filter(|word| {
        *word != CLOSURE && word.starts_with(|it: char| it.is_alphabetic() || it == '_')
    });
    names.next_back().unwrap_or(CLOSURE).to_owned()
}

impl HeapReport {
    fn new(made_at: Instant, users: &BTreeMap<Vec<Function>, (f64, f64)>) -> Self {
        let mut parts: BTreeMap<&str, (f64, f64)> = BTreeMap::new();
        let mut listed = Vec::new();
        for (functions, &(now, before)) in users {
            let module = functions.first().map_or(UNNAMED, |it| &*it.module);
            let part = parts.entry(module).or_default();
            part.0 += now;
            part.1 += before;
            let mut names = functions
                .iter()
                .map(|it| format!("{} {}", it.file, it.name));
            if let Some(function) = names.next() {
                listed.push(HeapUser {
                    function,
                    called_by: names.collect(),
                    bytes: now as u64,
                    grown_bytes: (now - before) as i64,
                });
            }
        }
        listed.sort_by_key(|user| Reverse(user.bytes));
        let parts = parts.into_iter();
        let mut parts: Vec<_> = parts
            .map(|(module, (now, before))| HeapPart {
                name: module.to_owned(),
                bytes: now as u64,
                grown_bytes: (now - before) as i64,
            })
            .collect();
        parts.sort_by_key(|part| Reverse(part.bytes));
        Self {
            made_at,
            bytes: parts.iter().map(|part| part.bytes).sum(),
            parts,
            users: listed,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::measuring::in_tests::measure;

    const MB: usize = 1 << 20;

    #[inline(never)]
    fn hold_small_boxes(bytes: usize) -> Vec<Vec<u8>> {
        let mut boxes = Vec::new();
        for _ in 0..bytes / 1024 {
            boxes.push(vec![1; 1024]);
        }
        boxes
    }

    fn report() -> Arc<HeapReport> {
        make_report();
        lock().as_ref().unwrap().latest.clone().unwrap()
    }

    fn held_mb(report: &HeapReport) -> (u64, i64) {
        let name = "core/heap_use.rs hold_small_boxes";
        let is_it =
            |user: &&HeapUser| user.function == name || user.called_by.iter().any(|it| it == name);
        let found = report.users.iter().filter(is_it);
        found.fold((0, 0), |(bytes, grown), user| {
            (
                bytes + user.bytes / MB as u64,
                grown + user.grown_bytes / MB as i64,
            )
        })
    }

    #[test]
    fn a_report_names_who_holds_memory_until_it_is_freed() {
        let measuring = measure();
        reset_growth();
        let boxes = hold_small_boxes(400 * MB);
        let (held, grown) = held_mb(&report());
        assert!((300..500).contains(&held), "{held}");
        assert!((300..500).contains(&grown), "{grown}");
        reset_growth();
        assert_eq!(held_mb(&report()).1, 0);
        // Also after the measuring.
        drop(measuring);
        drop(boxes);
        let (held, grown) = held_mb(&report());
        assert_eq!(held, 0);
        assert!((-500..-300).contains(&grown), "{grown}");
    }

    #[test]
    fn names_are_short() {
        for (name, short) in [
            ("<a::B<c::D<e>> as f::G>::h::<i::J>::{closure#0}", "h"),
            ("a::b::c", "c"),
            ("a::b::<fn() -> c::D>::e_1", "e_1"),
            ("c", "c"),
            ("{closure#0}", "closure"),
            ("a::b::closure$0", "b"),
            ("a::impl$3::clone::closure$1", "clone"),
            ("closure$0", "closure"),
        ] {
            assert_eq!(shorten(name), short);
        }
    }

    #[test]
    fn downloaded_code_is_not_ours() {
        let place = |file| find_our_place(Path::new(file));
        let ours = place("/home/a/engine/physics/src/walker/steps.rs");
        assert_eq!(ours, Some(("physics".into(), "walker/steps.rs".into())));
        for file in [
            "/rustc/abc/library/alloc/src/vec/mod.rs",
            "/root/.cargo/registry/src/index/rapier/src/lib.rs",
            "/root/.cargo/git/checkouts/a/b/src/lib.rs",
        ] {
            assert_eq!(place(file), None);
        }
    }
}
