use std::path::{Path, PathBuf};
use std::time::{Duration, SystemTime};

use plana_core::error::ErrorCode;
use plana_core::logging::capture;
use plana_platform::disk::path_text;
use plana_platform::file_system::{Access, FileSystem, FileSystemConfig, report_folder};
use tempfile::TempDir;

use crate::{put, temporary_folder};

fn with_content(folder: &Path) -> FileSystem {
    FileSystem::open(&FileSystemConfig {
        content_root: Some(folder.to_owned()),
        ..FileSystemConfig::default()
    })
}

#[test]
fn the_mount_with_the_highest_priority_is_read_and_written() {
    let (content, other) = (temporary_folder(), temporary_folder());
    let mut files = with_content(content.path());
    let path = "engine://tuning/live.json";
    files.write_bytes(path, b"1").unwrap();
    assert_eq!(files.read_bytes(path).unwrap(), b"1");
    let written = files.write_count();
    files.write_bytes(path, b"2").unwrap();
    let place = files.find_loose_file(path).unwrap();
    assert_eq!(files.list_files_written_since(written), [place]);
    assert_eq!(
        files.list_files_written_since(files.write_count()),
        [] as [std::path::PathBuf; 0]
    );

    put(&other.path().join("tuning/live.json"), "other");
    files.mount_folder("engine", other.path(), 10, Access::ReadWrite);
    assert_eq!(files.read_bytes(path).unwrap(), b"2");
    files.mount_folder("engine", other.path(), 200, Access::ReadWrite);
    assert_eq!(files.read_bytes(path).unwrap(), b"other");

    let korean = "engine://scenes/한글_테스트.json";
    files.write_bytes(korean, b"{}").unwrap();
    assert!(other.path().join("scenes/한글_테스트.json").exists());
    assert_eq!(
        files.list_files("engine://scenes", ".json", false),
        [korean]
    );
}

#[test]
fn the_stamp_of_a_folder_tells_every_change_of_its_files() {
    let (content, over_it) = (temporary_folder(), temporary_folder());
    let mut files = with_content(content.path());
    let place = |name: &str| content.path().join("yard").join(name);
    put(&place("Crate.entity.json"), "one");
    put(&place("Post.entity.json"), "one");
    let mut seen = Vec::new();
    let mut note = |files: &FileSystem| {
        let stamp = files.stamp_folder("engine://yard/", ".entity.json");
        assert_eq!(files.stamp_folder("engine://yard/", ".entity.json"), stamp);
        let is_new = !seen.contains(&stamp);
        seen.push(stamp);
        is_new
    };
    assert!(note(&files));
    put(&place("notes.txt"), "not of the stamp");
    assert!(!note(&files));
    put(&place("Crate.entity.json"), "longer");
    assert!(note(&files));
    put(&place("Lamp.entity.json"), "one");
    assert!(note(&files));
    std::fs::rename(place("Lamp.entity.json"), place("Light.entity.json")).unwrap();
    assert!(note(&files));
    let post = std::fs::File::options()
        .write(true)
        .open(place("Post.entity.json"))
        .unwrap();
    let later = SystemTime::now() + Duration::from_secs(100);
    post.set_modified(later).unwrap();
    drop(post);
    assert!(note(&files), "the same size at another time");
    std::fs::remove_file(place("Post.entity.json")).unwrap();
    assert!(note(&files));
    put(&over_it.path().join("yard/Crate.entity.json"), "of the mod");
    files.mount_folder("engine", over_it.path(), 200, Access::ReadOnly);
    assert!(note(&files), "the file that is read is another");
}

#[test]
fn a_content_path_never_leaves_its_mount() {
    let content = temporary_folder();
    let files = with_content(content.path());
    files.write_bytes("engine://live.json", b"{}").unwrap();
    for path in [
        "engine://C:/Windows/win.ini",
        "engine://../outside.json",
        "engine://a/../../outside.json",
        "engine://a\\..\\..\\outside.json",
        // On Windows a second stream of the file.
        "engine://live.json:stream",
        "/engine/C:/Windows/win.ini",
        "/engine/../outside.json",
        "",
    ] {
        assert_eq!(files.find_loose_file(path), None, "{path}");
        assert_eq!(files.resolve_write_path(path), None, "{path}");
    }
}

#[test]
fn a_write_that_names_no_mount_is_refused() {
    let content = temporary_folder();
    let files = with_content(content.path());
    for (path, reason) in [
        ("plana_bare_write.json", "names no mount"),
        ("plana_bare_write/config.json", "names no mount"),
        ("engine/plana_bare_write.json", "names no mount"),
        ("nowhere://plana_bare_write.json", "no writable location"),
    ] {
        let error = files.write_bytes(path, b"{}").unwrap_err();
        assert_eq!(error.code, ErrorCode::Refused);
        assert!(error.message.contains(reason), "{error}");
        assert_eq!(files.resolve_write_path(path), None);
    }
    let ((), logged) = capture(|| {
        assert!(files.read_bytes("plana_bare_write.json").is_err());
        assert!(files.read_bytes("plana_bare_write.json").is_err());
    });
    assert_eq!(
        logged.len(),
        1,
        "a path without a root is told once: {logged:?}"
    );
    assert!(logged[0].1.contains("'engine://plana_bare_write.json'"));

    let on_disk = content.path().join("by_disk.json");
    files.write_bytes(on_disk.to_str().unwrap(), b"{}").unwrap();
    assert!(files.exists("engine://by_disk.json"));
    let folder = path_text(content.path());
    let listed = files.list_files(&folder, "disk.json", true);
    assert_eq!(listed, [path_text(&on_disk)]);
    let strict = FileSystem::open(&FileSystemConfig {
        content_root: Some(content.path().to_owned()),
        allows_disk_paths: false,
        ..FileSystemConfig::default()
    });
    assert!(!strict.exists(on_disk.to_str().unwrap()));
    assert_eq!(strict.list_files(&folder, "", true).len(), 0);
    assert!(
        strict
            .write_bytes(on_disk.to_str().unwrap(), b"{}")
            .is_err()
    );
    assert!(
        files
            .find_mounted_loose_file(on_disk.to_str().unwrap())
            .is_none()
    );
}

#[test]
fn a_failed_read_says_which_file_and_why() {
    let content = temporary_folder();
    put(&content.path().join("empty.txt"), "");
    let files = with_content(content.path());
    assert_eq!(
        files.read_bytes("engine://empty.txt").unwrap(),
        [] as [u8; 0]
    );
    let missing = files.read_bytes("engine://absent.txt").unwrap_err();
    assert_eq!(missing.code, ErrorCode::NotFound);
    assert_eq!(missing.message, "'engine://absent.txt': file not found");
}

#[test]
fn a_file_tells_when_it_was_written_and_can_be_removed() {
    let folder = temporary_folder();
    let mut files = FileSystem::default();
    files.mount_folder("notes", folder.path(), 0, Access::ReadWrite);
    let path = "notes://a.txt";
    assert_eq!(files.find_write_time(path), None);
    files.write_bytes(path, b"text").unwrap();
    let written = files.find_write_time(path).unwrap();
    let age = SystemTime::now()
        .duration_since(written)
        .unwrap_or_default();
    assert!(age < Duration::from_mins(1));

    let writes = files.write_count();
    files.remove_file(path).unwrap();
    assert!(!files.exists(path));
    assert_eq!(files.list_files_written_since(writes).len(), 1);
    assert_eq!(
        files.remove_file(path).unwrap_err().code,
        ErrorCode::NotFound
    );
    assert_eq!(
        files.remove_file("nowhere://a.txt").unwrap_err().code,
        ErrorCode::Refused
    );
}

#[cfg(unix)]
#[test]
fn a_link_to_nothing_does_not_hide_the_other_files_of_a_folder() {
    let folder = temporary_folder();
    for name in ["a.json", "b.json", "c.json", "d.json"] {
        put(&folder.path().join(name), "{}");
        let link = folder.path().join(format!("link_{name}"));
        std::os::unix::fs::symlink(folder.path().join("missing"), link).unwrap();
    }
    let mut files = FileSystem::default();
    files.mount_folder("game", folder.path(), 0, Access::ReadWrite);
    assert_eq!(files.list_files("game://", ".json", true).len(), 4);
    assert_eq!(files.list_files("game://", ".json", false).len(), 4);
}

/// A repository with a game, built into `target/debug`, and what a build copied beside the executable.
struct Checkout(TempDir);

const OLD_SCENE: &str = "game://scenes/old.scene.json";
const COOKED_FILE: &str = "game://cooked/a.passet";

impl Checkout {
    fn new() -> Self {
        let checkout = Self(temporary_folder());
        let root = checkout.0.path();
        put(&root.join("Cargo.toml"), "");
        put(&root.join("engine/content/ui/styles.json"), "{}");
        put(
            &root.join("samples/test/content/scenes/main.scene.json"),
            "{}",
        );
        put(&checkout.copy().join("scenes/old.scene.json"), "{}");
        put(&checkout.copy().join("cooked/a.passet"), "{}");
        checkout
    }
    fn config(&self) -> FileSystemConfig {
        FileSystemConfig {
            game_name: "test".to_owned(),
            executable_folder: self.0.path().join("target/debug"),
            ..FileSystemConfig::default()
        }
    }
    fn copy(&self) -> PathBuf {
        self.0.path().join("target/debug/samples/test/content")
    }
}

#[test]
fn a_file_that_only_the_builds_copy_holds_is_not_there() {
    let checkout = Checkout::new();
    let mut files = FileSystem::open(&checkout.config());
    assert!(files.exists("game://scenes/main.scene.json"));
    assert!(!files.exists(OLD_SCENE));
    assert_eq!(files.list_files("game://scenes", ".json", false).len(), 1);
    assert!(files.exists(COOKED_FILE));
    assert_eq!(
        files.list_files("game://cooked", ".passet", false),
        [COOKED_FILE]
    );

    files.mount_folder("game", &checkout.copy(), 200, Access::ReadWrite);
    assert!(files.exists(OLD_SCENE), "the copy was asked for");
}

#[test]
fn a_chosen_content_folder_replaces_the_projects() {
    let checkout = Checkout::new();
    let chosen = temporary_folder();
    put(&chosen.path().join("scenes/yard.scene.json"), "{}");
    let files = FileSystem::open(&FileSystemConfig {
        game_content_root: Some(chosen.path().to_owned()),
        ..checkout.config()
    });
    assert_eq!(
        files.list_files("game://", ".scene.json", true),
        ["game://scenes/yard.scene.json"]
    );
    assert!(!files.exists("game://scenes/main.scene.json"));
    assert!(files.exists(COOKED_FILE));
    assert!(files.exists("engine://ui/styles.json"));
}

#[test]
fn saves_and_captures_lie_in_the_scratch_folder_of_a_checkout() {
    let checkout = Checkout::new();
    let files = FileSystem::open(&checkout.config());
    files.write_bytes("save://a.json", b"{}").unwrap();
    files.write_bytes("capture://b.png", b"").unwrap();
    let scratch = checkout.0.path().join("scratch");
    assert!(scratch.join("saves/test/a.json").exists());
    assert!(scratch.join("captures/b.png").exists());
}

#[test]
fn reports_lie_in_the_scratch_folder_of_a_checkout_or_beside_the_saves_of_the_game() {
    let folder = temporary_folder();
    let checkout = folder.path().join("checkout");
    put(&checkout.join("Cargo.toml"), "");
    std::fs::create_dir_all(checkout.join("engine/content")).unwrap();
    let built = checkout.join("target/debug");
    assert_eq!(
        report_folder("pond", "crashes", &built),
        checkout.join("scratch/crashes")
    );

    let installed = folder.path().join("installed");
    let files = FileSystem::open(&FileSystemConfig {
        game_name: "pond".to_owned(),
        executable_folder: installed.clone(),
        ..FileSystemConfig::default()
    });
    let save = files.resolve_write_path("save://a.json").unwrap();
    let logs = report_folder("pond", "logs", &installed);
    assert_eq!(save.parent().unwrap().with_file_name("logs"), logs);
}

/// A game's content folder with one scene.
struct GameContent {
    folder: TempDir,
    files: FileSystem,
}

const ARENA: Option<&str> = Some("game://scenes/arena.scene.json");

impl GameContent {
    fn new() -> Self {
        let folder = temporary_folder();
        let content = folder.path().join("a long content folder");
        put(&content.join("scenes/arena.scene.json"), "{}");
        let mut files = FileSystem::default();
        files.mount_folder("game", &content, 0, Access::ReadWrite);
        Self { folder, files }
    }
    fn arena(&self) -> PathBuf {
        self.folder
            .path()
            .join("a long content folder/scenes/arena.scene.json")
    }
    fn find(&self, path: impl AsRef<Path>) -> Option<String> {
        self.files.find_content_path(path.as_ref())
    }
}

#[test]
fn a_file_on_the_disk_has_one_content_path_however_its_folder_is_written() {
    let content = GameContent::new();
    let root = content.folder.path().join("a long content folder");
    assert_eq!(content.find(content.arena()).as_deref(), ARENA);
    let around = root.join("prefabs/../scenes/arena.scene.json");
    assert_eq!(content.find(around).as_deref(), ARENA);
    let new = root.join("scenes/not_there_yet.scene.json");
    assert_eq!(
        content.find(new).as_deref(),
        Some("game://scenes/not_there_yet.scene.json")
    );
    let neighbour = content
        .folder
        .path()
        .join("a long content folder 2/arena.scene.json");
    assert_eq!(content.find(neighbour), None);
    assert_eq!(content.find(root.join("../arena.scene.json")), None);
    assert_eq!(content.find("scenes/arena.scene.json"), None);
    assert_eq!(content.find(""), None);
}

#[cfg(unix)]
#[test]
fn a_file_named_through_a_link_to_the_content_folder_has_its_content_path() {
    let content = GameContent::new();
    let link = content.folder.path().join("link");
    std::os::unix::fs::symlink(content.folder.path().join("a long content folder"), &link).unwrap();
    assert_eq!(
        content
            .find(link.join("scenes/arena.scene.json"))
            .as_deref(),
        ARENA
    );
}

#[cfg(windows)]
#[test]
fn a_file_named_in_other_letter_case_or_by_its_short_name_has_its_content_path() {
    let content = GameContent::new();
    let arena = content.arena();
    assert_eq!(
        content
            .find(arena.to_str().unwrap().to_uppercase())
            .as_deref(),
        ARENA
    );
    let script = format!("for %I in (\"{}\") do @echo %~sI", arena.display());
    let mut command = std::process::Command::new("cmd");
    std::os::windows::process::CommandExt::raw_arg(&mut command, format!("/c {script}"));
    let short = String::from_utf8(command.output().unwrap().stdout).unwrap();
    assert!(Path::new(short.trim()).exists(), "{short}");
    assert_eq!(content.find(short.trim()).as_deref(), ARENA);
}
