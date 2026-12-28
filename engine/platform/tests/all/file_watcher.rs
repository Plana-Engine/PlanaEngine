use std::fs::File;

use plana_core::error::ErrorCode;
use plana_platform::disk::path_text;
use plana_platform::file_watcher::FileWatcher;

use crate::{put, temporary_folder, wait_for};

#[test]
fn a_file_that_cannot_be_watched_is_named() {
    let folder = temporary_folder();
    let mut watcher = FileWatcher::default();
    let missing = folder.path().join("missing.json");
    let error = watcher
        .watch_file("engine://missing.json", &missing)
        .unwrap_err();
    assert_eq!(error.code, ErrorCode::NotFound);
    assert_eq!(
        error.message,
        format!("'{}' is not a file", path_text(&missing))
    );
    assert!(
        watcher
            .watch_file("engine://folder", folder.path())
            .is_err()
    );
    assert_eq!(watcher.watched_count(), 0);

    put(&missing, "{}");
    watcher
        .watch_file("engine://missing.json", &missing)
        .unwrap();
    watcher
        .watch_file("engine://missing.json", &missing)
        .unwrap();
    assert_eq!(watcher.watched_count(), 1);
    assert!(watcher.is_watching("engine://missing.json"));
    watcher.unwatch_file("engine://missing.json");
    assert_eq!(watcher.watched_count(), 0);
}

#[test]
fn a_removed_file_is_told_once_and_again_when_it_is_back() {
    let folder = temporary_folder();
    let file = folder.path().join("level.json");
    put(&file, "{}");
    let mut watcher = FileWatcher::default();
    watcher.watch_file("engine://level.json", &file).unwrap();
    assert_eq!(watcher.take_changes(), []);

    // A program that saves by replacing the file leaves none for a moment.
    std::fs::remove_file(&file).unwrap();
    assert_eq!(watcher.read_all_for_changes(), []);
    put(&file, "{}");
    assert_eq!(watcher.read_all_for_changes(), []);

    std::fs::remove_file(&file).unwrap();
    let gone = wait_for(|| watcher.take_changes().pop());
    assert_eq!(gone.content_path, "engine://level.json");
    assert_eq!(gone.content, None);
    for _ in 0..10 {
        assert_eq!(watcher.read_all_for_changes(), []);
    }

    put(&file, "{}");
    let back = wait_for(|| watcher.take_changes().pop());
    assert_eq!(back.content.as_deref(), Some(b"{}".as_slice()));
    assert_eq!(watcher.read_all_for_changes(), []);

    // A program that makes the file before it writes into it.
    std::fs::remove_file(&file).unwrap();
    wait_for(|| watcher.take_changes().pop());
    put(&file, "");
    assert_eq!(watcher.read_all_for_changes(), []);
    put(&file, "{}");
    let back = wait_for(|| watcher.take_changes().pop());
    assert_eq!(back.content.as_deref(), Some(b"{}".as_slice()));
}

#[test]
fn a_change_is_found_without_reading_the_files_that_did_not_change() {
    let folder = temporary_folder();
    let mut watcher = FileWatcher::default();
    for name in ["a.json", "b.json"] {
        put(&folder.path().join(name), "1");
        watcher.watch_file(name, &folder.path().join(name)).unwrap();
    }
    assert_eq!(watcher.take_changes(), []);

    // Same size and same time stamp: only the system's notice shows that it changed.
    let changed = folder.path().join("b.json");
    let written = std::fs::metadata(&changed).unwrap().modified().unwrap();
    put(&changed, "2");
    let file = File::options().write(true).open(&changed).unwrap();
    file.set_modified(written).unwrap();
    drop(file);

    let change = wait_for(|| watcher.take_changes().pop());
    assert_eq!(change.content_path, "b.json");
    assert_eq!(change.revision, 1);
    assert_eq!(change.content.as_deref(), Some(b"2".as_slice()));
}
