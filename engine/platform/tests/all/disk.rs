use std::process::Command;
use std::sync::atomic::{AtomicBool, AtomicU32, Ordering};

use plana_core::error::ErrorCode;
use plana_platform::disk::{
    ExclusiveFileLock, FileReaders, append_to_file, local_time_of_day,
    local_time_stamp_for_file_name, path_text, read_file, write_file_atomic, write_file_atomic_for,
};

use crate::{put, temporary_folder};

#[test]
fn atomic_writes_replace_the_file_and_keep_korean_names() {
    let folder = temporary_folder();
    let target = folder.path().join("sub/프라나.txt");
    write_file_atomic(&target, b"first").unwrap();
    write_file_atomic(&target, b"second").unwrap();
    assert_eq!(read_file(&target).unwrap(), b"second");
    let left = std::fs::read_dir(folder.path().join("sub"))
        .unwrap()
        .count();
    assert_eq!(left, 1, "no temporary file stays");
}

#[test]
fn atomic_writes_say_which_step_failed() {
    let folder = temporary_folder();
    put(&folder.path().join("file"), "not a folder");
    let below_file =
        write_file_atomic(&folder.path().join("file/target.txt"), b"text").unwrap_err();
    assert!(
        below_file.message.contains("cannot be created"),
        "{below_file}"
    );

    let full = folder.path().join("folder");
    put(&full.join("inside.txt"), "kept");
    let error = write_file_atomic(&full, b"text").unwrap_err();
    let start = format!("'{}' cannot be replaced: ", path_text(&full));
    assert!(error.message.starts_with(&start), "{error}");
    assert!(full.join("inside.txt").exists());

    let empty = folder.path().join("empty");
    std::fs::create_dir(&empty).unwrap();
    assert!(write_file_atomic(&empty, b"text").is_err());
    assert!(empty.is_dir());
}

#[test]
fn a_file_for_its_owner_can_be_added_to() {
    let folder = temporary_folder();
    let file = folder.path().join("secret");
    write_file_atomic_for(&file, b"ab", FileReaders::Owner).unwrap();
    #[cfg(unix)]
    {
        use std::os::unix::fs::PermissionsExt as _;
        let mode = std::fs::metadata(&file).unwrap().permissions().mode();
        assert_eq!(mode & 0o777, 0o600);
    }
    append_to_file(&file, b"c").unwrap();
    assert_eq!(read_file(&file).unwrap(), b"abc");
    assert!(append_to_file(folder.path(), b"c").is_err());
}

#[test]
fn a_missing_file_and_one_that_cannot_be_read_differ() {
    let folder = temporary_folder();
    let missing = read_file(&folder.path().join("missing")).unwrap_err();
    assert_eq!(missing.code, ErrorCode::NotFound);
    assert!(missing.message.contains("cannot be opened"));
    assert_eq!(
        read_file(folder.path()).unwrap_err().code,
        ErrorCode::IoFailed
    );
}

#[test]
fn times_are_written_for_file_names_and_for_the_log() {
    let stamp = local_time_stamp_for_file_name();
    let shape: String = stamp
        .chars()
        .map(|letter| if letter.is_ascii_digit() { '0' } else { letter })
        .collect();
    assert_eq!(shape, "00000000_000000");
    assert!(stamp <= local_time_stamp_for_file_name());
    let time = local_time_of_day(std::time::SystemTime::now());
    assert_eq!(
        time.replace(|letter: char| letter.is_ascii_digit(), "0"),
        "00:00:00"
    );
}

#[test]
fn an_exclusive_lock_lets_one_holder_in_at_a_time() {
    let folder = temporary_folder();
    let path = folder.path().join("folder/held.lock");
    let first = ExclusiveFileLock::try_acquire(&path).unwrap();
    assert_eq!(
        ExclusiveFileLock::try_acquire(&path).unwrap_err().code,
        ErrorCode::Refused
    );
    drop(first);
    assert!(ExclusiveFileLock::try_acquire(&path).is_ok());
}

#[test]
fn a_child_that_starts_does_not_keep_the_lock() {
    let folder = temporary_folder();
    let path = folder.path().join("held.lock");
    let is_done = AtomicBool::new(false);
    std::thread::scope(|scope| {
        scope.spawn(|| {
            while !is_done.load(Ordering::SeqCst) {
                _ = Command::new("no such program").spawn();
            }
        });
        let refused = (0..2000).filter(|_| ExclusiveFileLock::try_acquire(&path).is_err());
        let refused = refused.count();
        is_done.store(true, Ordering::SeqCst);
        assert_eq!(refused, 0);
    });
}

#[test]
fn everyone_who_waits_for_an_exclusive_lock_gets_it() {
    let folder = temporary_folder();
    let path = folder.path().join("held.lock");
    let held = ExclusiveFileLock::try_acquire(&path).unwrap();
    let inside = AtomicU32::new(0);
    std::thread::scope(|scope| {
        for _ in 0..8 {
            scope.spawn(|| {
                for _ in 0..50 {
                    let _lock = ExclusiveFileLock::acquire(&path).unwrap();
                    assert_eq!(inside.fetch_add(1, Ordering::SeqCst), 0);
                    inside.fetch_sub(1, Ordering::SeqCst);
                }
            });
        }
        assert_eq!(inside.load(Ordering::SeqCst), 0);
        drop(held);
    });
}
