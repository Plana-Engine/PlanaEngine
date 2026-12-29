//! Undo of a reply's changes, in a git repository of its own: files that the reply did not change stay.

use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::AtomicBool;

use plana_agent::EditSource;
use plana_agent::ai_chat::code_checkpoint::{
    CodeCheckpoint, FileBefore, is_built_file, read_checkpoints, write_checkpoints,
};
use plana_core::error::ErrorCode;
use plana_core::json_object;
use plana_platform::process::{find_executable_on_path, run_to_end};
use tempfile::TempDir;

use crate::engine::TestEngine;

fn git(folder: &Path, arguments: &[&str]) {
    let mut command = Command::new(find_executable_on_path("git").expect("git"));
    let settings = [
        "user.name=plana-test",
        "user.email=plana-test@example.invalid",
        "commit.gpgsign=false",
        "core.autocrlf=false",
    ];
    for setting in settings {
        command.args(["-c", setting]);
    }
    command.args(arguments).current_dir(folder);
    run_to_end(command, &AtomicBool::new(false), || ()).unwrap();
}

/// A repository with the committed files level.txt and gone.txt. Git ignores its folder local/.
struct Repository {
    root: TempDir,
}

impl Repository {
    fn new() -> Self {
        let repository = Self {
            root: tempfile::tempdir().unwrap(),
        };
        std::fs::create_dir(repository.folder()).unwrap();
        repository.git(&["init", "-q"]);
        // Windows machines often set it for all repositories.
        repository.git(&["config", "core.autocrlf", "false"]);
        repository.write(".gitignore", "/local/\n");
        repository.write("level.txt", "before the reply");
        repository.write("gone.txt", "g");
        repository.git(&["add", "-A"]);
        repository.git(&["commit", "-q", "-m", "base"]);
        repository
    }
    fn folder(&self) -> PathBuf {
        self.root.path().join("repo")
    }
    fn storage(&self) -> PathBuf {
        self.root.path().join("undo")
    }
    fn git(&self, arguments: &[&str]) {
        git(&self.folder(), arguments);
    }
    fn write(&self, name: &str, text: &str) {
        let file = self.folder().join(name);
        std::fs::create_dir_all(file.parent().unwrap()).unwrap();
        std::fs::write(file, text).unwrap();
    }
    /// Empty when the file is missing.
    fn read(&self, name: &str) -> String {
        std::fs::read_to_string(self.folder().join(name)).unwrap_or_default()
    }
    fn begin_reply(&self) -> CodeCheckpoint {
        CodeCheckpoint::begin(&self.folder(), &self.storage()).unwrap()
    }
}

const NONE: [&str; 0] = [];

#[test]
fn an_undo_puts_back_the_files_that_one_reply_changed() {
    let repository = Repository::new();
    repository.write("dirty.txt", "b2");
    repository.write("이름 '인용'.txt", "k");
    let mut reply = repository.begin_reply();
    assert!(!reply.is_finished());

    repository.write("level.txt", "changed");
    repository.write("dirty.txt", "b3");
    repository.write("new.txt", "n");
    repository.write("src/added.rs", "const VALUE: i32 = 1;");
    std::fs::remove_file(repository.folder().join("gone.txt")).unwrap();
    reply.finish().unwrap();
    assert!(reply.is_finished() && reply.has_changes());
    let changed: Vec<_> = reply
        .changed()
        .iter()
        .map(|file| (file.path.as_str(), file.before))
        .collect();
    assert_eq!(
        changed,
        [
            ("dirty.txt", FileBefore::Saved),
            ("gone.txt", FileBefore::Committed),
            ("level.txt", FileBefore::Committed),
            ("new.txt", FileBefore::Missing),
            ("src/added.rs", FileBefore::Missing),
        ]
    );

    let storage = repository.storage();
    write_checkpoints(&storage, std::slice::from_ref(&reply)).unwrap();
    assert_eq!(read_checkpoints(&storage).unwrap(), [reply.clone()]);

    repository.write("new.txt", "n, edited by the person");
    let undo = reply.undo();
    assert_eq!(undo.problems, NONE);
    assert_eq!(undo.skipped, ["new.txt"]);
    assert_eq!(undo.restored.len(), 4);
    assert!(undo.needs_rebuild);
    assert_eq!(repository.read("level.txt"), "before the reply");
    assert_eq!(repository.read("dirty.txt"), "b2");
    assert_eq!(repository.read("gone.txt"), "g");
    assert_eq!(repository.read("new.txt"), "n, edited by the person");
    assert_eq!(repository.read("이름 '인용'.txt"), "k");
    assert!(!repository.folder().join("src/added.rs").exists());
}

#[test]
fn a_reply_that_committed_is_not_undone() {
    let repository = Repository::new();
    let mut reply = repository.begin_reply();
    repository.write("level.txt", "committed by the reply");
    repository.git(&["commit", "-q", "-am", "second"]);
    reply.finish().unwrap();
    assert!(reply.has_changes());
    assert_eq!(reply.undo().problems.len(), 1);
    assert_eq!(repository.read("level.txt"), "committed by the reply");
}

#[test]
fn a_change_of_gitignore_does_not_endanger_what_it_ignored() {
    let repository = Repository::new();
    repository.write("local/model.vrm", "a bought model");
    let mut reply = repository.begin_reply();
    repository.write(".gitignore", "/build/\n");
    repository.write("made_by_the_reply.txt", "new");
    reply.finish().unwrap();
    assert_eq!(reply.undo().problems, NONE);
    assert_eq!(repository.read("local/model.vrm"), "a bought model");
    assert_eq!(repository.read(".gitignore"), "/local/\n");
    assert_eq!(repository.read("made_by_the_reply.txt"), "");
}

#[test]
fn a_folder_that_git_sees_as_one_entry_is_no_change() {
    let repository = Repository::new();
    let other = repository.folder().join("other");
    std::fs::create_dir(&other).unwrap();
    git(&other, &["init", "-q"]);
    #[cfg(unix)]
    {
        let shared = repository.root.path().join("shared");
        std::fs::create_dir(&shared).unwrap();
        std::os::unix::fs::symlink(&shared, repository.folder().join("linked")).unwrap();
    }
    let mut reply = repository.begin_reply();
    reply.finish().unwrap();
    assert!(!reply.has_changes());
    assert_eq!(reply.undo().problems, NONE);
    assert!(other.join(".git").exists());
}

#[test]
fn a_file_that_the_reply_only_took_out_of_git_stays() {
    let repository = Repository::new();
    let mut reply = repository.begin_reply();
    repository.git(&["rm", "-q", "--cached", "level.txt"]);
    reply.finish().unwrap();
    assert_eq!(reply.undo().problems, NONE);
    assert_eq!(repository.read("level.txt"), "before the reply");
}

#[test]
fn an_undo_goes_back_over_a_later_commit() {
    let repository = Repository::new();
    let mut reply = repository.begin_reply();
    repository.write("level.txt", "the AI's change");
    reply.finish().unwrap();
    repository.git(&["commit", "-q", "-am", "the person keeps it for now"]);
    let undo = reply.undo();
    assert_eq!(undo.problems, NONE);
    assert_eq!(undo.restored, ["level.txt"]);
    assert_eq!(repository.read("level.txt"), "before the reply");
}

#[test]
fn an_undo_keeps_what_the_person_saved_meanwhile() {
    for reply_changes_it_again in [false, true] {
        let repository = Repository::new();
        let mut reply = repository.begin_reply();
        repository.write("made_by_the_reply.txt", "new");
        for name in ["level.txt", "yard.txt"] {
            repository.write(name, "saved by the person");
            let file = repository.folder().join(name);
            reply.keep_persons_file(&file).unwrap();
        }
        let outside = repository.root.path().join("elsewhere.txt");
        reply.keep_persons_file(&outside).unwrap();
        if reply_changes_it_again {
            repository.write("level.txt", "changed by the reply");
            repository.write("yard.txt", "changed by the reply");
        }
        reply.finish().unwrap();
        assert_eq!(reply.undo().problems, NONE);
        assert_eq!(repository.read("level.txt"), "saved by the person");
        assert_eq!(repository.read("yard.txt"), "saved by the person");
        assert_eq!(repository.read("made_by_the_reply.txt"), "");
    }
}

#[test]
fn failures_say_what_went_wrong() {
    let repository = Repository::new();
    let plain = repository.root.path().join("plain");
    std::fs::create_dir(&plain).unwrap();
    let error = CodeCheckpoint::begin(&plain, &repository.storage()).unwrap_err();
    assert_eq!(error.code, ErrorCode::IoFailed);
    assert!(error.message.starts_with("git status failed"), "{error}");

    assert_eq!(read_checkpoints(&plain).unwrap(), []);
    std::fs::write(plain.join("checkpoints.json"), r#"{"checkpoints": [{}]}"#).unwrap();
    let error = read_checkpoints(&plain).unwrap_err();
    assert!(error.message.contains("checkpoints.json"), "{error}");
    let occupied = repository.folder().join("level.txt");
    let error = write_checkpoints(&occupied, &[]).unwrap_err();
    assert_eq!(error.code, ErrorCode::IoFailed);
}

/// Nobody can read the file, not even root, until `make_readable`.
struct UnreadableFile {
    #[cfg(windows)]
    held: std::fs::File,
    #[cfg(unix)]
    file: PathBuf,
}

impl UnreadableFile {
    #[cfg(windows)]
    fn new(file: PathBuf) -> Self {
        use std::os::windows::fs::OpenOptionsExt as _;
        let mut alone = std::fs::OpenOptions::new();
        let held = alone.read(true).share_mode(0).open(file).unwrap();
        Self { held }
    }
    #[cfg(windows)]
    fn make_readable(self) {
        drop(self.held);
    }

    /// A link to itself takes the file's place.
    #[cfg(unix)]
    fn new(file: PathBuf) -> Self {
        std::fs::rename(&file, Self::place_outside(&file)).unwrap();
        std::os::unix::fs::symlink(&file, &file).unwrap();
        Self { file }
    }
    #[cfg(unix)]
    fn make_readable(self) {
        std::fs::rename(Self::place_outside(&self.file), &self.file).unwrap();
    }
    /// Beside the repository, in whose folder the file is.
    #[cfg(unix)]
    fn place_outside(file: &Path) -> PathBuf {
        file.ancestors().nth(2).unwrap().join("held_file")
    }
}

#[test]
fn a_file_that_cannot_be_read_is_left_as_it_is() {
    let repository = Repository::new();
    let mut reply = repository.begin_reply();
    repository.write("new.txt", "n");
    reply.finish().unwrap();
    let unreadable = UnreadableFile::new(repository.folder().join("new.txt"));
    let undo = reply.undo();
    assert!(undo.restored.is_empty() && undo.skipped.is_empty());
    assert_eq!(undo.problems.len(), 1);

    reply.finish().unwrap();
    let storage = repository.storage();
    write_checkpoints(&storage, std::slice::from_ref(&reply)).unwrap();
    assert_eq!(read_checkpoints(&storage).unwrap(), [reply.clone()]);
    assert_eq!(reply.undo().problems.len(), 1);
    unreadable.make_readable();
    let undo = reply.undo();
    assert!(undo.restored.is_empty() && undo.skipped.is_empty());
    assert_eq!(undo.problems.len(), 1);
    assert_eq!(repository.read("new.txt"), "n");
}

#[test]
fn source_files_need_a_build() {
    for (path, needs_build) in [
        ("engine/core/src/log.rs", true),
        ("engine/core/Cargo.toml", true),
        ("Cargo.lock", true),
        ("content/tuning/render.json", false),
    ] {
        assert_eq!(is_built_file(path), needs_build, "{path}");
    }
}

#[test]
fn only_what_a_persons_command_wrote_is_the_persons_file() {
    let mut engine = TestEngine::new();
    let mut save = |path: &str, source: &EditSource| {
        let params = json_object! {"path": path};
        engine
            .commands
            .invoke("scene_save", &params, source)
            .unwrap();
        let written = engine.commands.take_files_written_by_person();
        assert!(engine.commands.take_files_written_by_person().is_empty());
        written.len()
    };
    let by_agent = save(
        "engine://scenes/yard.scene.json",
        &EditSource::agent("chat"),
    );
    assert_eq!(by_agent, 0);
    let by_person = save("engine://scenes/park.scene.json", &EditSource::Person);
    assert_eq!(by_person, 1);
}
