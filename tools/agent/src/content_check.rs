//! Checks the content of the engine and the game, playtests included: they name commands, which only this crate knows.

use plana_platform::files::Files as _;
use plana_runtime::runtime::{ContentCheck, ContentProblem};

use crate::EditorCommands;
use crate::commands::list_commands;
use crate::playtest::{PLAYTEST_SUFFIX, Scenario};

pub fn check_content(commands: &EditorCommands) -> ContentCheck {
    let runtime = commands.runtime();
    let mut check = runtime.check_content();
    let files = runtime.files();
    let known = list_commands(&runtime.world);
    let roots = ["engine://", "game://"].into_iter();
    for path in roots.flat_map(|root| files.list_files(root, PLAYTEST_SUFFIX, true)) {
        check.checked_files += 1;
        let root = files.read_json(&path);
        if let Err(problem) = root.and_then(|root| Scenario::parse(&root, &path, &known)) {
            let message = problem.message;
            check.problems.push(ContentProblem { path, message });
        }
    }
    check
}
