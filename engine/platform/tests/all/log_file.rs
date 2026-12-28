use std::path::{Path, PathBuf};

use plana_core::logging::{Context, in_context, start};
use plana_platform::log_file::{LogFile, LogLimits};

use crate::{put, temporary_folder};

/// Oldest first.
fn logs_in(folder: &Path) -> Vec<PathBuf> {
    let entries = std::fs::read_dir(folder).unwrap().flatten();
    let mut logs: Vec<_> = entries.map(|entry| entry.path()).collect();
    logs.sort();
    logs
}

#[test]
fn a_message_is_in_the_file_at_once_with_what_it_is_about() {
    start();
    let folder = temporary_folder();
    let log = LogFile::start(&folder.path().join("made/logs"), LogLimits::default()).unwrap();
    let read = || std::fs::read_to_string(log.path()).unwrap();
    log::info!("the pond opens");
    assert!(read().contains("the pond opens\n"), "{}", read());
    let context = Context {
        system: "pond.fish",
        tick: 7,
    };
    in_context(context, || log::error!("no fish"));
    let text = read();
    let line = text.lines().find(|line| line.contains("no fish")).unwrap();
    assert!(
        line.contains("[ERROR][all] no fish (in pond.fish at tick 7) ("),
        "{line}"
    );
    assert!(line.contains("log_file.rs:"), "{line}");

    let path = log.path().to_owned();
    drop(log);
    log::info!("after the log");
    let ended = std::fs::read_to_string(path).unwrap();
    assert!(!ended.contains("after the log"));
}

#[test]
fn a_long_log_and_many_runs_keep_only_the_newest_files() {
    start();
    let folder = temporary_folder();
    let program = std::env::current_exe().unwrap();
    let program = program.file_stem().unwrap().to_str().unwrap();
    let old = |day: u32| {
        folder
            .path()
            .join(format!("{program}_202001{day:02}_000000_1_001.log"))
    };
    (1..=5).for_each(|day| put(&old(day), "old"));
    let foreign = folder.path().join("0_notes.txt");
    put(&foreign, "stays");

    let limits = LogLimits {
        files: 3,
        file_bytes: 1000,
    };
    let _log = LogFile::start(folder.path(), limits).unwrap();
    let logs = logs_in(folder.path());
    assert_eq!(logs[..3], [foreign.clone(), old(4), old(5)]);
    assert_eq!(logs.len(), 4);

    for number in 0..100 {
        log::info!(
            "message {number} of a game that talks a lot, {}",
            "-".repeat(100)
        );
    }
    let logs = logs_in(folder.path());
    assert_eq!(logs[0], foreign);
    assert_eq!(logs.len(), 4);
    for log in &logs[1..] {
        assert!(std::fs::metadata(log).unwrap().len() <= 1000);
    }
    // Another test may have logged since.
    let kept: String = logs[1..]
        .iter()
        .map(|log| std::fs::read_to_string(log).unwrap())
        .collect();
    assert!(kept.contains("message 99 "), "{kept}");
}

#[test]
fn a_folder_that_cannot_be_made_is_an_error() {
    let folder = temporary_folder();
    let file = folder.path().join("file");
    put(&file, "");
    let error = LogFile::start(&file.join("logs"), LogLimits::default()).err();
    assert!(error.unwrap().message.contains("no log file in"));
}
