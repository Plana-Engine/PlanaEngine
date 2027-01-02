use std::fs::File;
use std::time::{Duration, Instant};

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
fn polling_skips_unchanged_content_but_a_full_scan_still_reads_it() {
    let folder = temporary_folder();
    let path = folder.path().join("stable.json");
    put(&path, "1");
    let mut watcher = FileWatcher::default();
    watcher.watch_file("stable.json", &path).unwrap();
    assert_eq!(watcher.poll_changes(), []);
    let reads = |watcher: &FileWatcher| {
        watcher.inspect()["files"][0]["content_reads"]
            .as_u64()
            .unwrap()
    };
    let after_first_poll = reads(&watcher);
    for _ in 0..3 {
        assert_eq!(watcher.poll_changes(), []);
    }
    assert_eq!(reads(&watcher), after_first_poll);
    assert_eq!(watcher.read_all_for_changes(), []);
    assert_eq!(reads(&watcher), after_first_poll + 1);
}

#[test]
fn polling_finds_same_stamp_writes_immediately_in_content_path_order() {
    let folder = temporary_folder();
    let mut watcher = FileWatcher::default();
    for name in ["z.json", "unchanged.json", "a.json", "m.json"] {
        let path = folder.path().join(name);
        put(&path, "0");
        watcher.watch_file(name, &path).unwrap();
    }
    assert_eq!(watcher.poll_changes(), []);
    for revision in 1..=16 {
        let value = if revision % 2 == 1 { "1" } else { "2" };
        for name in ["z.json", "a.json", "m.json"] {
            let path = folder.path().join(name);
            let stamp = std::fs::metadata(&path).unwrap().modified().unwrap();
            put(&path, value);
            let file = File::options().write(true).open(&path).unwrap();
            file.set_modified(stamp).unwrap();
        }
        let changes = watcher.poll_changes();
        let names: Vec<_> = changes.iter().map(|c| c.content_path.as_str()).collect();
        assert_eq!(names, ["a.json", "m.json", "z.json"]);
        for change in changes {
            assert_eq!(change.revision, revision);
            assert_eq!(change.content.as_deref(), Some(value.as_bytes()));
        }
        assert_eq!(watcher.poll_changes(), []);
    }
}

#[test]
fn polling_tracks_replacements_removals_and_new_files_without_waiting() {
    let around = temporary_folder();
    let folder = around.path().join("yard.scene");
    let path = folder.join("등대.entity.json");
    let mut watcher = FileWatcher::default();
    watcher.watch_new_files("game://yard.scene/", &folder, ".entity.json");
    put(&path, "1");
    let created = watcher.poll_changes();
    assert_eq!(created.len(), 1);
    assert_eq!(
        created[0].content_path,
        "game://yard.scene/등대.entity.json"
    );
    assert_eq!(watcher.poll_changes(), []);
    let stamp = std::fs::metadata(&path).unwrap().modified().unwrap();
    let replacement = around.path().join("other");
    put(&replacement, "2");
    File::options()
        .write(true)
        .open(&replacement)
        .unwrap()
        .set_modified(stamp)
        .unwrap();
    std::fs::rename(replacement, &path).unwrap();
    let replaced = watcher.poll_changes();
    assert_eq!(replaced.len(), 1);
    assert_eq!(replaced[0].content.as_deref(), Some(b"2".as_slice()));
    std::fs::remove_file(&path).unwrap();
    assert_eq!(watcher.poll_changes(), []);
    assert_eq!(watcher.poll_changes(), []);
    let removed = watcher.poll_changes();
    assert_eq!(removed.len(), 1);
    assert_eq!(removed[0].content, None);
    assert_eq!(watcher.poll_changes(), []);
    put(&path, "2");
    let restored = watcher.poll_changes();
    assert_eq!(restored.len(), 1);
    assert_eq!(restored[0].content.as_deref(), Some(b"2".as_slice()));
    assert_eq!(watcher.read_all_for_changes(), []);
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

#[test]
fn a_file_in_a_folder_moved_away_is_told_as_gone() {
    let around = temporary_folder();
    let content = around.path().join("content");
    let file = content.join("tuning/doors.json");
    put(&file, "{}");
    let mut watcher = FileWatcher::default();
    watcher.watch_folder(&content);
    watcher
        .watch_file("game://tuning/doors.json", &file)
        .unwrap();
    assert_eq!(watcher.take_changes(), []);

    // As a file manager does that moves a deleted folder to the trash.
    std::fs::rename(content.join("tuning"), around.path().join("trash")).unwrap();
    assert!(!file.exists());
    let start = Instant::now();
    let mut told = Vec::new();
    while told.is_empty() && start.elapsed() < Duration::from_secs(5) {
        told = watcher.take_changes();
        std::thread::sleep(Duration::from_millis(5));
    }
    assert_eq!(told.len(), 1, "nothing told that the file is gone");
    assert_eq!(told[0].content, None);
}

#[test]
fn new_files_of_a_folder_are_told_also_when_it_was_not_there_yet() {
    let around = temporary_folder();
    let folder = around.path().join("yard.scene");
    let mut watcher = FileWatcher::default();
    watcher.watch_new_files("game://yard.scene/", &folder, ".entity.json");
    assert_eq!(watcher.take_changes(), []);

    put(&folder.join("notes.txt"), "not of the scene");
    put(&folder.join("Crate.entity.json"), "1");
    let new = wait_for(|| watcher.take_changes().pop());
    assert_eq!(new.content_path, "game://yard.scene/Crate.entity.json");
    assert_eq!(new.content.as_deref(), Some(b"1".as_slice()));
    assert_eq!(watcher.read_all_for_changes(), []);

    put(&folder.join("Crate.entity.json"), "22");
    let changed = wait_for(|| watcher.take_changes().pop());
    assert_eq!(changed.content.as_deref(), Some(b"22".as_slice()));

    put(&folder.join("Well.entity.json"), "1");
    let second = wait_for(|| watcher.take_changes().pop());
    assert_eq!(second.content_path, "game://yard.scene/Well.entity.json");
    std::fs::remove_file(folder.join("Crate.entity.json")).unwrap();
    let gone = wait_for(|| watcher.take_changes().pop());
    assert_eq!(gone.content_path, "game://yard.scene/Crate.entity.json");
    assert_eq!(gone.content, None);

    watcher.unwatch_folder("game://yard.scene/");
    assert_eq!(watcher.watched_count(), 0);
    put(&folder.join("Later.entity.json"), "1");
    assert_eq!(watcher.read_all_for_changes(), []);
}
