//! Game code that is built again while its game runs: the horror sample as a shared library.

use std::path::{Path, PathBuf};
use std::process::Command;
use std::time::{Duration, SystemTime};

use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::reflect::FieldFilter;
use plana_platform::platform::{PlatformConfig, PlatformMode};
use plana_platform::process::ChildProcess;
use plana_runtime::config::RuntimeConfig;
use plana_runtime::game_library::{GameLibrary, library_file_name};
use plana_runtime::runtime::Runtime;
use tempfile::TempDir;

use crate::arena::wait_until;

const LIBRARY_USER: &str = "game_library::library_user";
const LOADED_BY: &str = "loaded by ";

/// A folder with the libraries that cargo built with this test, as they lie beside a program.
struct ProgramFolder(TempDir);

impl ProgramFolder {
    fn new() -> Self {
        let folder = tempfile::tempdir().unwrap();
        let test = std::env::current_exe().unwrap();
        // The game last, as cargo links it.
        let names = ["plana_dylib", "horror_sample"].map(library_file_name);
        let mut parents = test.ancestors();
        let built = parents.find(|parent| names.iter().all(|name| parent.join(name).is_file()));
        let built = built.expect("cargo builds the libraries with this test");
        for name in names {
            std::fs::copy(built.join(&name), folder.path().join(&name)).unwrap();
        }
        Self(folder)
    }
    fn file(&self, crate_name: &str) -> PathBuf {
        self.0.path().join(library_file_name(crate_name))
    }
    fn open(&self) -> (GameLibrary, Runtime) {
        let (library, game) = GameLibrary::open(&self.file("horror_sample")).unwrap();
        let runtime = Runtime::new(self.config(), Some(game)).unwrap();
        (library, runtime)
    }
    fn config(&self) -> RuntimeConfig {
        let repository = Path::new(env!("CARGO_MANIFEST_DIR")).join("../..");
        let mut config = RuntimeConfig {
            platform: PlatformConfig {
                mode: PlatformMode::Headless,
                ..PlatformConfig::default()
            },
            scene: Some("game://scenes/horror_sample.scene.json".to_owned()),
            hot_reload: false,
            ..RuntimeConfig::default()
        };
        config.files.content_root = Some(repository.join("engine/content"));
        config.files.game_content_root = Some(repository.join("games/horror_sample/content"));
        config.files.save_folder = Some(self.0.path().join("save"));
        config
    }
    fn count_copies_of(&self, process: u32) -> usize {
        let folders = std::fs::read_dir(self.0.path().join("game_libraries")).unwrap();
        let names = folders.map(|folder| folder.unwrap().file_name().into_string().unwrap());
        let own = format!("{process}_");
        names.filter(|name| name.starts_with(&own)).count()
    }
}

fn door(runtime: &Runtime) -> Json {
    let door = runtime.world.find_by_name("LobbyDoor").unwrap();
    let entity = runtime.world.entity_to_json(door, FieldFilter::All);
    entity["Components"]["Door"].clone()
}
fn failure<T>(result: Result<T>) -> String {
    result.err().expect("it fails").message
}

#[test]
fn a_built_game_takes_over_the_running_world() {
    const FRAMES_PAST_A_KEYFRAME: u64 = 150;
    let folder = ProgramFolder::new();
    let (library, mut runtime) = folder.open();
    runtime.step_frames(10).unwrap();
    let lobby_door = runtime.world.find_by_name("LobbyDoor").unwrap();
    let open = Json::parse(br#"{"Door": {"Open": true}}"#).unwrap();
    runtime
        .world
        .patch_components_json(lobby_door, &open, FieldFilter::All)
        .unwrap();
    runtime.step_frames(1).unwrap();

    for _ in 0..3 {
        let before = (door(&runtime), runtime.tick());
        assert_eq!(before.0["Open"].as_bool(), Some(true));
        assert_eq!(library.reload(&mut runtime).unwrap(), [""; 0]);
        assert_eq!((door(&runtime), runtime.tick()), before);
        runtime.step_frames(FRAMES_PAST_A_KEYFRAME).unwrap();
        assert_eq!(runtime.tick(), before.1 + FRAMES_PAST_A_KEYFRAME);
        assert_eq!(door(&runtime)["Open"].as_bool(), Some(true));
    }
    assert_eq!(folder.count_copies_of(std::process::id()), 4);
}

#[test]
fn a_game_that_cannot_take_over_leaves_the_old_one_running() {
    let folder = ProgramFolder::new();
    let (library, mut runtime) = folder.open();
    std::fs::write(folder.file("horror_sample"), "not a library").unwrap();
    assert!(failure(library.reload(&mut runtime)).contains("did not load"));
    std::fs::remove_file(folder.file("horror_sample")).unwrap();
    assert!(failure(library.reload(&mut runtime)).contains("cannot be copied"));
    assert_eq!(runtime.game_name(), Some("horror_sample"));
    runtime.step_frames(5).unwrap();
}

#[test]
fn a_game_for_another_engine_is_not_loaded() {
    let folder = ProgramFolder::new();
    let (library, mut runtime) = folder.open();
    let engine = std::fs::File::options()
        .write(true)
        .open(folder.file("plana_dylib"))
        .unwrap();
    engine
        .set_modified(SystemTime::now() + Duration::from_secs(5))
        .unwrap();
    assert!(failure(library.reload(&mut runtime)).contains("has to restart"));
    runtime.step_frames(5).unwrap();
}

#[test]
fn a_game_that_was_built_before_the_engine_is_not_loaded() {
    let folder = ProgramFolder::new();
    let game = folder.file("horror_sample");
    let file = std::fs::File::options().write(true).open(&game).unwrap();
    let engine = std::fs::metadata(folder.file("plana_dylib")).unwrap();
    let engine_time = engine.modified().unwrap();
    file.set_modified(engine_time - Duration::from_secs(1))
        .unwrap();
    drop(file);
    assert!(failure(GameLibrary::open(&game)).contains("older engine"));
}

#[test]
fn a_library_without_a_game_is_refused() {
    let folder = ProgramFolder::new();
    let opened = GameLibrary::open(&folder.file("plana_dylib"));
    assert!(failure(opened).contains("is no game library"));
}

/// Started as a program of its own by the test below.
#[test]
#[ignore = "another test starts it"]
fn library_user() {
    let folder = std::env::var_os("GAME_FOLDER").expect("the test that starts it sets this");
    let game = Path::new(&folder).join(library_file_name("horror_sample"));
    let _library = GameLibrary::open(&game).unwrap();
    println!("\n{LOADED_BY}{}", std::process::id());
    std::io::stdin().read_line(&mut String::new()).unwrap();
}

#[test]
fn the_copy_of_a_running_program_stays_and_that_of_an_ended_one_goes() {
    let folder = ProgramFolder::new();
    let mut command = Command::new(std::env::current_exe().unwrap());
    command.args([LIBRARY_USER, "--exact", "--ignored", "--nocapture"]);
    command.env("GAME_FOLDER", folder.0.path());
    let mut user = ChildProcess::start(command).unwrap();
    let mut process = None;
    wait_until(|| {
        let lines = user.take_output_lines();
        let mut told = lines.iter().filter_map(|line| line.strip_prefix(LOADED_BY));
        process = told.next().map(|process| process.parse().unwrap());
        process.is_some()
    });
    let process = process.unwrap();
    let open = || GameLibrary::open(&folder.file("horror_sample")).unwrap();
    assert_eq!(folder.count_copies_of(process), 1);
    let _first = open();
    assert_eq!(folder.count_copies_of(process), 1);
    drop(user);
    let _second = open();
    assert_eq!(folder.count_copies_of(process), 0);
}
