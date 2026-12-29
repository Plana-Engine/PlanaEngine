use plana_core::bail;
use plana_core::error::{Result, ResultContext as _};
use plana_core::files::Files as _;
use plana_core::json::Json;
use plana_core::reflect::Reflect;

use crate::EditorCommands;
use crate::command::EditorCommand;
use crate::playtest::{PLAYTEST_SUFFIX, Scenario, play};

pub fn commands() -> Vec<EditorCommand> {
    vec![EditorCommand::control(
        "playtest_run",
        "Play a .playtest.json scenario inside this call and return its report: the steps (Step, MoveTo, LookAt, \
         WaitUntil, Check, Call) play through sim_step input and the other agent tools as an agent would, fail_if checks \
         end the run early, and 'passed' says whether every goal check held at the end. at_least and at_most of a list \
         compare how many it has. The report also has each step's result, with the value that a Check, \
         a WaitUntil or a Call with a 'path' (a JSON Pointer into its answer) read as 'actual': to follow health or ammo \
         through a fight, put labelled Calls of world_query between the steps. It also has the simulated and wall \
         seconds (sim_sec, wall_sec), frame_budget and perf_inspect. Pass 'runs' > 1 to soak-test consecutive runs in one process (reloads \
         the scene on each run and checks alive_entities stability). 'path' is a logical path such as \
         'game://playtests/<name>.playtest.json'",
        run,
    )]
}

#[derive(Clone, Debug, Reflect)]
struct Run {
    /// Logical path to a .playtest.json scenario, such as game://playtests/escape.playtest.json
    #[field(required)]
    path: String,
    /// Consecutive runs in the same process for soak testing (reloads the scene on each run)
    #[field(default = 1, range(1.0, 10000.0))]
    runs: u32,
}

fn run(commands: &mut EditorCommands, params: Run) -> Result<Json> {
    let path = &params.path;
    if !path.ends_with(PLAYTEST_SUFFIX) {
        bail!("'path' must end in {PLAYTEST_SUFFIX} (got '{path}')");
    }
    let root = commands.runtime().files().read_json(path);
    let root = root.context("playtest")?;
    let scenario = Scenario::parse(&root, path, &commands.list())?;
    let mut report = play(commands, &scenario, params.runs)?;
    report.set("scenario", path.as_str());
    Ok(report)
}
