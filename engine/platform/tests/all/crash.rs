#![allow(unsafe_code)]

use std::alloc::{GlobalAlloc as _, Layout, System};
use std::hint::black_box;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::AtomicBool;
use std::time::{Duration, Instant};

use plana_core::logging::{Context, in_context};
use plana_platform::crash::{
    Relaunch, catch_panic, crash_report_folder, default_crash_report_folder, find_crash_report,
    install_crash_handler, set_crash_relaunch, set_crash_report_note,
};
use plana_platform::process::{FinishedProcess, run, wait_for_process_exit};

use crate::{put, temporary_folder, wait_for};

/// The folder for the reports and the kind of crash, for a run of this test program that shall crash.
const FOLDER: &str = "PLANA_CRASH_PROBE_FOLDER";
const MODE: &str = "PLANA_CRASH_PROBE_MODE";
const PROBE: [&str; 3] = ["--exact", "crash::crash_probe", "--nocapture"];

#[test]
fn crash_probe() {
    let Some(folder) = std::env::var_os(FOLDER).map(PathBuf::from) else {
        return;
    };
    install_crash_handler(Some(&folder));
    set_crash_report_note("random seed: 42".to_owned());
    // Only the program that the crashed one started has one argument more.
    let mut arguments = std::env::args();
    if let Some(crashed) =
        arguments.find_map(|argument| argument.strip_prefix("after-")?.parse().ok())
    {
        started_after(crashed, &folder);
    }
    match std::env::var(MODE).as_deref() {
        Ok("access violation") => probe_writes_through_null(),
        Ok("panic") => {
            let caught = catch_panic(|| probe_panics(black_box(2))).unwrap_err();
            assert_eq!(caught.message, "crash probe assertion, value 2");
            let context = Context {
                system: "card_game.battle",
                tick: 7,
            };
            in_context(context, || probe_panics(black_box(3)));
        }
        Ok("panic and access violation") => {
            std::thread::spawn(move || {
                wait_for(|| std::fs::read_dir(&folder).unwrap().next().map(|_| ()));
                probe_writes_through_null();
            });
            probe_panics(black_box(3));
        }
        Ok("abort") => probe_aborts(),
        Ok("heap corruption") => probe_breaks_the_heap(),
        Ok("stack overflow") => {
            let thread = std::thread::spawn(|| probe_recurses(0));
            _ = thread.join();
        }
        Ok("relaunch") => {
            let after = format!("after-{}", std::process::id());
            let arguments = PROBE.into_iter().chain(["--skip", &after]);
            set_crash_relaunch(Some(&Relaunch {
                program: std::env::current_exe().unwrap(),
                arguments: arguments.map(str::to_owned).collect(),
            }));
            probe_writes_through_null();
        }
        _ => {}
    }
    unreachable!("the probe did not crash");
}

#[inline(never)]
fn probe_writes_through_null() {
    let target = black_box(std::ptr::without_provenance_mut::<i32>(0));
    // SAFETY: none. The crash is the point.
    unsafe { target.write_volatile(42) };
}

#[inline(never)]
fn probe_panics(value: i32) {
    assert!(value == 0, "crash probe assertion, value {value}");
}

#[inline(never)]
fn probe_aborts() {
    unsafe extern "C" {
        fn abort() -> !;
    }
    // SAFETY: only ends the program.
    unsafe { abort() }
}

/// The heap finds the damage in a later call, while it holds its own lock.
#[inline(never)]
fn probe_breaks_the_heap() {
    if cfg!(windows) {
        let layout = Layout::from_size_align(64, 8).unwrap();
        // SAFETY: none. It overwrites what the heap keeps before the block.
        unsafe {
            let block = System.alloc(layout);
            block.sub(16).write_bytes(b'A', 16);
            System.dealloc(block, layout);
        }
        // The callstack names this function only when the call above is not its last.
        black_box(&layout);
        return;
    }
    // glibc takes its lock only once a second thread runs, which the test program's main thread makes sure of.
    let layout = Layout::from_size_align(4000, 8).unwrap();
    // The first blocks fill the gaps, so that the last one lies at the end of the heap.
    for block in 0..200 {
        // SAFETY: none. It writes past the end of the block.
        unsafe {
            let memory = black_box(System.alloc(layout));
            if block > 100 {
                memory.write_bytes(b'A', 4016);
            }
        }
    }
}

#[inline(never)]
#[expect(unconditional_recursion, reason = "the overflow is the point")]
fn probe_recurses(depth: u32) -> u32 {
    let memory = black_box([depth; 1024]);
    probe_recurses(depth + 1) + memory[0]
}

/// Itself crashes afterwards, to show that a started process still reports its own crash.
fn started_after(crashed: u32, folder: &Path) {
    assert!(wait_for_process_exit(crashed, Duration::from_secs(30)));
    let report = find_crash_report(crashed).unwrap_or_default();
    let partial = folder.join("relaunched.part");
    put(&partial, report.to_str().unwrap());
    std::fs::rename(partial, folder.join("relaunched.txt")).unwrap();
    probe_writes_through_null();
}

fn run_probe(folder: &Path, mode: &str) -> FinishedProcess {
    let mut command = Command::new(std::env::current_exe().unwrap());
    command.args(PROBE).env(FOLDER, folder).env(MODE, mode);
    let start = Instant::now();
    run(command, &AtomicBool::new(false), || {
        if start.elapsed() > Duration::from_secs(60) {
            let texts = std::fs::read_dir(folder)
                .unwrap()
                .flatten()
                .filter(|file| file.path().extension().is_some_and(|found| found == "txt"));
            let texts: Vec<_> = texts
                .map(|file| std::fs::read_to_string(file.path()))
                .collect();
            panic!("the program that crashed ('{mode}') does not end: {texts:?}");
        }
    })
    .unwrap()
}

/// The text of the one report in the folder.
fn read_report(folder: &Path, extension: &str) -> Vec<u8> {
    let files = std::fs::read_dir(folder)
        .unwrap()
        .flatten()
        .map(|entry| entry.path());
    let mut reports = files.filter(|file| file.extension().is_some_and(|found| found == extension));
    std::fs::read(reports.next().expect("a report")).unwrap()
}

#[track_caller]
fn check_report(mode: &str, reason: &str, function: &str) {
    let folder = temporary_folder();
    let crashed = run_probe(folder.path(), mode);
    let told = crashed.error_lines.join("\n");
    assert_ne!(crashed.exit_code, 0, "{told}");
    let report = String::from_utf8(read_report(folder.path(), "txt")).unwrap();
    for part in [
        reason,
        "[FATAL][Crash] random seed: 42\n",
        "[FATAL][Crash] callstack:\n",
        "[FATAL][Crash] report: ",
    ] {
        assert!(report.contains(part), "no '{part}' in:\n{report}");
    }
    // Linux names only the program after a signal: finding functions takes the heap.
    let frame = if cfg!(windows) || mode.starts_with("panic") {
        function
    } else {
        "all"
    };
    let frames = report.split_once("callstack:").unwrap().1;
    assert!(frames.contains(frame), "no '{frame}' in:\n{report}");
    let first_line = report.lines().next().unwrap();
    assert!(
        told.contains(first_line),
        "the console shows it too:\n{told}"
    );
    if cfg!(windows) {
        assert_ne!(read_report(folder.path(), "dmp").len(), 0);
        assert!(report.contains("[FATAL][Crash] minidump: "), "{report}");
    }
}

#[test]
fn an_access_violation_is_reported() {
    let reason = if cfg!(windows) {
        "access violation (write of address 0x0)"
    } else {
        "SIGSEGV"
    };
    check_report("access violation", reason, "probe_writes_through_null");
}

#[test]
fn a_panic_is_reported_with_the_system_that_ran() {
    let reason = "panic in system card_game.battle at tick 7: crash probe assertion, value 3 at ";
    check_report("panic", reason, "probe_panics");
}

#[test]
fn a_second_crash_does_not_cut_off_the_report_of_the_first() {
    let reason = "panic: crash probe assertion, value 3 at ";
    check_report("panic and access violation", reason, "probe_panics");
}

#[test]
fn an_abort_is_reported() {
    let reason = if cfg!(windows) {
        "abort() called"
    } else {
        "SIGABRT"
    };
    check_report("abort", reason, "probe_aborts");
}

#[test]
fn a_broken_heap_is_reported() {
    let reason = if cfg!(windows) {
        "heap corruption"
    } else {
        "SIGABRT"
    };
    check_report("heap corruption", reason, "probe_breaks_the_heap");
}

#[test]
fn a_stack_overflow_of_any_thread_is_reported() {
    let reason = if cfg!(windows) {
        "stack overflow"
    } else {
        "SIGSEGV"
    };
    check_report("stack overflow", reason, "probe_recurses");
}

#[test]
fn a_crash_starts_the_asked_program_which_finds_the_report_and_can_crash_in_turn() {
    let folder = temporary_folder();
    assert_ne!(run_probe(folder.path(), "relaunch").exit_code, 0);
    let count_reports = || {
        let files = std::fs::read_dir(folder.path()).unwrap().flatten();
        let names = files.map(|file| file.file_name().into_string().unwrap());
        names
            .filter(|name| name.ends_with(".txt") && name != "relaunched.txt")
            .count()
    };
    wait_for(|| (count_reports() == 2).then_some(()));
    let found = std::fs::read_to_string(folder.path().join("relaunched.txt")).unwrap();
    assert!(Path::new(&found).is_file(), "'{found}'");
}

#[test]
fn reports_go_to_the_checkouts_scratch_folder_or_to_the_persons_data_folder() {
    assert_eq!(
        crash_report_folder(),
        None,
        "tests do not install the handler"
    );
    let folder = temporary_folder();
    let checkout = folder.path().join("checkout");
    put(&checkout.join("Cargo.toml"), "");
    std::fs::create_dir_all(checkout.join("engine/content")).unwrap();
    let built = checkout.join("target/debug");
    assert_eq!(
        default_crash_report_folder(&built),
        checkout.join("scratch/crashes")
    );
    let installed = default_crash_report_folder(&folder.path().join("installed"));
    assert!(installed.ends_with("crashes") && !installed.starts_with(&checkout));
}
