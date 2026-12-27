use std::io::Write as _;
use std::path::Path;
use std::time::Duration;

use plana_platform::folder_watcher::FolderWatcher;

use crate::{put, temporary_folder, wait_for};

fn wait_until_told(watcher: &mut FolderWatcher, file: &Path) {
    wait_for(|| {
        let changes = watcher.take_changes();
        (changes.any_file || changes.files.contains(file)).then_some(())
    });
}

#[test]
fn a_watched_folder_tells_of_files_written_renamed_and_removed_at_any_depth() {
    let folder = temporary_folder();
    let root = folder.path();
    let below = root.join("a/b");
    std::fs::create_dir_all(&below).unwrap();
    put(&root.join("old.json"), "{}");

    let mut watcher = FolderWatcher::default();
    assert!(!watcher.is_watching(&below.join("new.json")));
    watcher.watch(root);
    assert!(watcher.is_watching(&below.join("new.json")));
    assert!(!watcher.is_watching(root));
    assert!(!watcher.is_watching(&root.parent().unwrap().join("other.json")));
    assert!(watcher.take_changes().is_empty());

    put(&below.join("new.json"), "{}");
    wait_until_told(&mut watcher, &below.join("new.json"));

    // Editors save to another file and rename it over the old one.
    put(&root.join("old.json.tmp"), "[]");
    std::fs::rename(root.join("old.json.tmp"), root.join("old.json")).unwrap();
    wait_until_told(&mut watcher, &root.join("old.json"));

    std::fs::remove_file(below.join("new.json")).unwrap();
    wait_until_told(&mut watcher, &below.join("new.json"));

    let added = root.join("added");
    std::fs::create_dir(&added).unwrap();
    wait_until_told(&mut watcher, &added);
    put(&added.join("inside.json"), "{}");
    wait_until_told(&mut watcher, &added.join("inside.json"));

    watcher.clear();
    put(&below.join("new.json"), "{}");
    assert!(watcher.take_changes().is_empty());
}

#[test]
fn a_folder_is_not_told_of_a_file_before_its_writer_closed_it() {
    let folder = temporary_folder();
    let file = folder.path().join("big.bin");
    let mut watcher = FolderWatcher::default();
    watcher.watch(folder.path());

    let mut writer = std::fs::File::create(&file).unwrap();
    writer.write_all(b"first half").unwrap();
    std::thread::sleep(Duration::from_millis(50));
    assert!(watcher.take_changes().is_empty());
    writer.write_all(b"second half").unwrap();
    drop(writer);
    wait_until_told(&mut watcher, &file);
}

#[test]
fn a_folder_that_the_system_cannot_watch_is_looked_at_from_time_to_time() {
    let folder = temporary_folder();
    let missing = folder.path().join("missing");
    let mut watcher = FolderWatcher::default();
    let ((), logged) = plana_core::logging::capture(|| watcher.watch(&missing));
    assert!(
        logged[0].1.contains("does not tell of changes"),
        "{logged:?}"
    );
    for _ in 0..2 {
        wait_for(|| watcher.take_changes().any_file.then_some(()));
    }
}
