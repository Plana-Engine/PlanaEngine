//! Games whose rules are Luau scripts: opening one, checking its types and playing its tests.

mod play;

use std::panic::{AssertUnwindSafe, catch_unwind};
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::Mutex;
use std::sync::atomic::{AtomicUsize, Ordering};
use std::time::Instant;

use plana_core::error::{Error, ErrorCode, Result, ResultContext as _};
use plana_gameplay::game::Game;
use plana_platform::disk::{path_text, real_path, write_file_atomic};
use plana_playtest::Playtest;
use plana_playtest::replays::assert_replays_are_equal_at_every_frame_rate;
use plana_playtest::system_order::check_order_does_not_matter;
use plana_runtime::config::RuntimeConfig;
use plana_runtime::game_build::has_own_code;
use plana_runtime::runtime::Runtime;
use plana_script::{EngineTypes, LuauGame, SCRIPT_SUFFIX, scripts_folder, write_type_file};

use crate::game::GameFolder;

/// Tests of a game that play at the same time.
const MOST_AT_ONCE: usize = 4;
const TYPE_FILE: &str = "scratch/luau/plana.d.luau";

pub fn is_luau_game(folder: &Path) -> bool {
    !has_own_code(folder) && scripts_folder(folder).is_dir()
}

fn engine_types() -> Result<EngineTypes> {
    let mut config = RuntimeConfig::default();
    config.platform.mode = plana_platform::platform::PlatformMode::Headless;
    config.hot_reload = false;
    let runtime = Runtime::new(config, None)?;
    Ok(EngineTypes::of(&runtime.world))
}

pub fn open(folder: &GameFolder) -> Result<Box<dyn Game>> {
    let game = LuauGame::load(&folder.project.name, &folder.path, &engine_types()?)?;
    Ok(Box::new(game))
}

fn list_tests(game: &Path) -> Vec<PathBuf> {
    let files = std::fs::read_dir(game.join("tests")).into_iter().flatten();
    let files = files.flatten().map(|file| file.path());
    let mut files: Vec<_> = files
        .filter(|file| path_text(file).ends_with(SCRIPT_SUFFIX))
        .collect();
    files.sort();
    files
}

/// The analyzer answers a wrong name of `plana` with the list of all names.
fn name_unknown(line: &str, engine: &EngineTypes) -> String {
    let split = line.split_once("Key '").and_then(|(place, rest)| {
        let (name, table) = rest.split_once("' not found in table '{ ")?;
        table.starts_with("AiController").then_some((place, name))
    });
    split.map_or_else(
        || line.to_owned(),
        |(place, name)| format!("{place}{}", engine.describe_unknown(name)),
    )
}

/// Compares every use of a name, field and value in the scripts with its type.
pub fn check_scripts(folder: &GameFolder) -> Result<()> {
    let start = Instant::now();
    let engine = engine_types()?;
    let game = real_path(&folder.path);
    let root = game.ancestors().nth(2).unwrap_or(&game);
    let types = root.join(TYPE_FILE);
    write_file_atomic(&types, write_type_file(&engine).as_bytes())?;
    let analyzer = std::env::var_os("PLANA_LUAU_LSP").unwrap_or("luau-lsp".into());
    let mut command = Command::new(analyzer);
    command
        .current_dir(root)
        .arg("analyze")
        .arg(format!("--definitions=@plana={}", path_text(&types)))
        .arg(scripts_folder(&game));
    if !list_tests(&folder.path).is_empty() {
        command.arg(game.join("tests"));
    }
    let done = command.output().map_err(|error| {
        let message = format!("luau-lsp (PLANA_LUAU_LSP) does not start: {error}");
        Error::new(ErrorCode::NotFound, message)
    })?;
    let mut problems = String::from_utf8_lossy(&done.stdout).into_owned();
    problems += &String::from_utf8_lossy(&done.stderr);
    let problems: Vec<_> = problems
        .lines()
        .filter(|line| !line.starts_with("[INFO]") && !line.starts_with("[WARN]"))
        .map(|line| name_unknown(line, &engine))
        .collect();
    if !done.status.success() {
        let message = format!("the scripts have wrong types:\n{}", problems.join("\n"));
        return Err(Error::new(ErrorCode::InvalidData, message));
    }
    LuauGame::load(&folder.project.name, &folder.path, &engine)?;
    let took = start.elapsed().as_secs_f64();
    log::info!("The scripts are right ({took:.1} s); types: {TYPE_FILE}");
    Ok(())
}

enum Body {
    Script { file: PathBuf, place: usize },
    Content,
    Replays,
    Order,
}
struct Test {
    name: String,
    body: Body,
}

struct Tested<'a> {
    folder: &'a GameFolder,
    engine: EngineTypes,
}

impl Tested<'_> {
    fn load(&self) -> Result<LuauGame> {
        LuauGame::load(&self.folder.project.name, &self.folder.path, &self.engine)
    }
    fn game(&self) -> Box<dyn Game> {
        Box::new(self.load().expect("it was loaded before"))
    }

    fn play(&self, test: &Test) -> std::result::Result<(), String> {
        match &test.body {
            Body::Script { file, place } => {
                let game = self.load().map_err(|error| error.message)?;
                return play::run(game, file, *place);
            }
            Body::Content => {
                let wrong = Playtest::new(self.game()).wrong_content();
                if !wrong.is_empty() {
                    return Err(wrong.join("\n"));
                }
            }
            Body::Replays => {
                assert_replays_are_equal_at_every_frame_rate(|| self.game(), None);
            }
            Body::Order => {
                check_order_does_not_matter(|| self.game(), |play| play.ticks(1));
            }
        }
        Ok(())
    }
}

fn panic_text(panic: &(dyn std::any::Any + Send)) -> String {
    let text = panic.downcast_ref::<String>().cloned();
    text.or_else(|| Some((*panic.downcast_ref::<&str>()?).to_owned()))
        .unwrap_or_default()
}

/// Checks the types, then plays the tests in `tests/` and those that every game has. `filter`: a part of their names.
pub fn test_scripts(folder: &GameFolder, filter: &str) -> Result<()> {
    check_scripts(folder)?;
    let tested = Tested {
        folder,
        engine: engine_types()?,
    };
    let mut tests = Vec::new();
    for file in list_tests(&folder.path) {
        let names = play::list_names(&tested.load()?, &file).context(path_text(&file))?;
        for (place, name) in names.into_iter().enumerate() {
            let body = Body::Script {
                file: file.clone(),
                place,
            };
            tests.push(Test { name, body });
        }
    }
    for (name, body) in [
        ("every JSON file is right", Body::Content),
        ("a replay is the same at every frame rate", Body::Replays),
        (
            "a shuffled order of the systems ends in the same state",
            Body::Order,
        ),
    ] {
        let name = name.to_owned();
        tests.push(Test { name, body });
    }
    tests.retain(|test| test.name.contains(filter));

    let next = AtomicUsize::new(0);
    let failed = Mutex::new(Vec::new());
    plana_core::logging::set_level(log::LevelFilter::Error);
    // What the scripts print.
    plana_core::logging::set_category_level("Script", log::LevelFilter::Info);
    std::panic::set_hook(Box::new(|_| {}));
    std::thread::scope(|scope| {
        for _ in 0..MOST_AT_ONCE.min(tests.len()) {
            scope.spawn(|| {
                while let Some(test) = tests.get(next.fetch_add(1, Ordering::Relaxed)) {
                    let start = Instant::now();
                    let done = catch_unwind(AssertUnwindSafe(|| tested.play(test)));
                    let done = done.unwrap_or_else(|panic| Err(panic_text(&*panic)));
                    let took = start.elapsed().as_secs_f64();
                    match done {
                        Ok(()) => println!("ok      {} ({took:.1} s)", test.name),
                        Err(problem) => {
                            println!("FAILED  {} ({took:.1} s)\n  {problem}", test.name);
                            let mut failed = failed.lock().expect("no panic holds it");
                            failed.push(test.name.clone());
                        }
                    }
                }
            });
        }
    });
    let _ = std::panic::take_hook();
    let failed = failed.into_inner().expect("no panic holds it");
    println!(
        "{} passed, {} failed",
        tests.len() - failed.len(),
        failed.len()
    );
    if failed.is_empty() {
        Ok(())
    } else {
        Err(Error::new(ErrorCode::InvalidData, "some tests failed"))
    }
}
