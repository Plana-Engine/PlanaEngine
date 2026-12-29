//! The tests of `plana_platform` as one program, which links faster than one for each file.

mod build_info;
mod crash;
mod disk;
mod download;
mod file_system;
mod file_watcher;
mod folder_watcher;
mod gamepad;
mod headless;
mod known_games;
mod local_players;
mod log_file;
mod pak;
mod process;
mod speaker;
mod window;

use std::path::Path;
use std::time::{Duration, Instant};

use plana_core::input::{InputFrame, KeyCode};

/// A folder of the test's own, gone when it is dropped.
fn temporary_folder() -> tempfile::TempDir {
    tempfile::tempdir().expect("a temporary folder")
}

fn put(file: &Path, text: impl AsRef<[u8]>) {
    std::fs::create_dir_all(file.parent().expect("a folder")).expect("a folder can be made");
    std::fs::write(file, text).expect("a file can be written");
}

/// For what another thread or the system does. Fails the test when it does not come within a time that is ample.
fn wait_for<T>(mut answer: impl FnMut() -> Option<T>) -> T {
    let start = Instant::now();
    loop {
        if let Some(answer) = answer() {
            return answer;
        }
        assert!(start.elapsed() < Duration::from_secs(20), "waited too long");
        std::thread::sleep(Duration::from_millis(2));
    }
}

fn holding(keys: &[KeyCode]) -> InputFrame {
    let mut frame = InputFrame::default();
    keys.iter().for_each(|&key| frame.keys.down.insert(key));
    frame
}

use std::sync::{Mutex, MutexGuard, PoisonError};

/// SDL can run once in a process: a test holds this while it uses SDL.
fn sdl_alone() -> MutexGuard<'static, ()> {
    static ONE_AT_A_TIME: Mutex<()> = Mutex::new(());
    ONE_AT_A_TIME.lock().unwrap_or_else(PoisonError::into_inner)
}
