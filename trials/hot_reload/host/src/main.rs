//! Runs the game, changes its source as a person would, and goes on with the new code.

mod build;
mod source_edit;

use std::path::PathBuf;
use std::time::{Duration, Instant};

use build::{Built, EngineFiles, build_game, game_library_name};
use plana_core::error::{Result, ResultContext};
use plana_core::json::Json;
use source_edit::SourceEdit;
use trial_engine::GameModule;
use trial_engine::game_library::load_copy;
use trial_engine::session::Session;

struct Host {
    folder: PathBuf,
    engine: EngineFiles,
    loaded: u32,
}

struct Swap {
    session: Session,
    dropped: Vec<String>,
    build: Duration,
    load: Duration,
    restore: Duration,
}

impl Host {
    fn load_game(&mut self) -> Result<Box<dyn GameModule>> {
        self.loaded += 1;
        let copies = self.folder.join("game_libraries").join(format!(
            "{}_{}",
            std::process::id(),
            self.loaded
        ));
        load_copy(
            &self.folder.join(game_library_name()),
            &copies.join(game_library_name()),
        )
    }

    /// From a saved source file to the game going on. `None` when the engine itself changed: only a restart takes that.
    fn swap(&mut self, running: &Session) -> Result<Option<Swap>> {
        let start = Instant::now();
        if build_game(&self.engine)? == Built::EngineChanged {
            return Ok(None);
        }
        let build = start.elapsed();
        let start = Instant::now();
        let game = self.load_game()?;
        let load = start.elapsed();
        let start = Instant::now();
        let (session, dropped) = Session::restore(&*game, &running.save())?;
        Ok(Some(Swap {
            session,
            dropped,
            build,
            load,
            restore: start.elapsed(),
        }))
    }
}

fn tell(what: &str, swap: &Swap) {
    let total = swap.build + swap.load + swap.restore;
    println!(
        "{what}: {:.2} s from save to swapped (build {:.2}, load {:.3}, world {:.3})",
        total.as_secs_f64(),
        swap.build.as_secs_f64(),
        swap.load.as_secs_f64(),
        swap.restore.as_secs_f64()
    );
}

fn expect_swap(host: &mut Host, running: &Session, what: &str) -> Swap {
    let swap = host
        .swap(running)
        .unwrap_or_else(|error| panic!("{what}: {error}"));
    let swap = swap.unwrap_or_else(|| panic!("{what}: the engine was built again"));
    tell(what, &swap);
    swap
}

fn alarm_turns(session: &Session) -> u64 {
    session
        .world()
        .game_resources_to_json(plana_core::reflect::FieldFilter::All)
        .get("AlarmResource")
        .get("Turns")
        .as_u64()
        .unwrap_or(0)
}

/// Like C++, a swap may give entities other places in memory, so entities are compared by UUID.
fn state_of(session: &Session) -> String {
    let mut saved = session.save();
    let mut entities = saved.get("Entities").elements().to_vec();
    entities.sort_by(|a, b| a.str_or("Uuid", "").cmp(b.str_or("Uuid", "")));
    saved.set("Entities", Json::Array(entities));
    saved.to_canonical_text()
}

fn run() -> Result<()> {
    plana_core::logging::start();
    let folder = std::env::current_exe()
        .ok()
        .and_then(|exe| exe.parent().map(PathBuf::from))
        .expect("the program's folder");
    let engine = EngineFiles::make_room(&folder).context("engine files")?;
    let mut host = Host {
        folder,
        engine,
        loaded: 0,
    };
    let patrol = "game/src/patrol.rs";

    build_game(&host.engine)?;
    let start = Instant::now();
    build_game(&host.engine)?;
    println!("nothing changed: {:.2} s", start.elapsed().as_secs_f64());
    let game = host.load_game()?;
    let mut running = Session::start(&*game)?;
    let mut never_swapped = Session::start(&*game)?;
    running.run(200)?;
    never_swapped.run(200)?;

    // The same code: nothing may change.
    let comment = SourceEdit::make(patrol, "/// Walks to and fro\n", "/// Walks to and fro.\n");
    let swap = expect_swap(&mut host, &running, "comment changed");
    running = swap.session;
    assert_eq!(
        state_of(&running),
        state_of(&never_swapped),
        "right after a swap"
    );
    running.run(200)?;
    never_swapped.run(200)?;
    assert_eq!(
        state_of(&running),
        state_of(&never_swapped),
        "200 ticks after a swap"
    );
    assert!(alarm_turns(&running) > 0 && running.world().entities().count() < 300);
    drop(comment);

    // Other rules: guards turn back sooner.
    let turns = alarm_turns(&running);
    let rule = SourceEdit::make(patrol, "TURN_AT_M: f64 = 5.0", "TURN_AT_M: f64 = 0.1");
    running = expect_swap(&mut host, &running, "number changed").session;
    assert_eq!(alarm_turns(&running), turns, "the counter came along");
    assert_eq!(running.tick(), 400);
    running.run(200)?;
    never_swapped.run(200)?;
    let (new_turns, old_turns) = (
        alarm_turns(&running) - turns,
        alarm_turns(&never_swapped) - turns,
    );
    println!(
        "  turns in the next 200 ticks: {new_turns} with the new code, {old_turns} with the old"
    );
    assert!(new_turns > old_turns);
    drop(rule);

    // Another layout: a field in front of the ones that are there.
    let layout = SourceEdit::make(
        patrol,
        "    // trial: a new field goes here\n",
        "    #[field(default = 3)]\n    pub mood: u64,\n",
    );
    running = expect_swap(&mut host, &running, "field added").session;
    let guard = running
        .save()
        .get("Entities")
        .at(0)
        .get("Components")
        .get("Patrol")
        .clone();
    println!("  a guard now: {}", guard.to_compact_text());
    assert_eq!(guard.get("Mood").as_u64(), Some(3));
    assert!(guard.get("SpeedMps").as_f64() > Some(1.0));
    running.run(200)?;
    drop(layout);
    let swap = expect_swap(&mut host, &running, "field removed");
    println!("  dropped: {:?}", swap.dropped);
    assert_eq!(swap.dropped, ["Patrol.Mood"]);
    running = swap.session;

    // Code that does not compile: the game goes on with what it has.
    let broken = SourceEdit::make(patrol, "guard.turns += 1;", "guard.turns += true;");
    let Err(error) = host.swap(&running) else {
        panic!("broken code was swapped in")
    };
    let text = error.to_string();
    println!(
        "broken code is refused: {}",
        text.lines().next().unwrap_or_default()
    );
    assert!(text.contains("patrol.rs"), "{text}");
    running.run(50)?;
    drop(broken);

    for round in 1..=5 {
        let edit = SourceEdit::make(
            patrol,
            "TURN_AT_M: f64 = 5.0",
            &format!("TURN_AT_M: f64 = {round}.5"),
        );
        running = expect_swap(&mut host, &running, "number changed").session;
        running.run(20)?;
        drop(edit);
    }

    // The engine changed: this program cannot take the game that was built for the new one.
    let engine_edit = SourceEdit::make(
        "engine/src/session.rs",
        "const SEED: u64 = 7;",
        "const SEED: u64 = 8;",
    );
    let start = Instant::now();
    assert!(
        host.swap(&running)?.is_none(),
        "a game for another engine was swapped in"
    );
    println!(
        "engine changed: {:.2} s to build, asks for a restart",
        start.elapsed().as_secs_f64()
    );
    drop(engine_edit);
    build_game(&host.engine)?;
    host.engine.clean_up();
    println!("all good after {} loaded games", host.loaded);
    Ok(())
}

fn main() {
    if let Err(error) = run() {
        eprintln!("{error}");
        std::process::exit(1);
    }
}
