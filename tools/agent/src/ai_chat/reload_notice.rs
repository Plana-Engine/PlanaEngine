//! When the engine speaks first because changed files failed to load.

use std::collections::BTreeMap;
use std::time::{Duration, Instant};

type Problems = BTreeMap<String, String>;

#[derive(Default)]
pub struct ReloadNotice {
    told: Problems,
    /// Not told yet, and since when they are just these.
    waiting: Option<(Problems, Instant)>,
    sent: u32,
}

impl ReloadNotice {
    /// Long enough for a half-written file to be finished and for failures to come together.
    pub const SETTLE_TIME: Duration = Duration::from_secs(2);
    /// The AI's own fixes can fail too; it is not woken forever while the person is away.
    pub const MAX_NOTICES_PER_PERSON_MESSAGE: u32 = 3;

    /// `problems`: `Runtime::file_problems`. Returns the text to send; each problem is told once.
    pub fn update(
        &mut self,
        problems: &Problems,
        is_agent_idle: bool,
        now: Instant,
    ) -> Option<String> {
        self.told.retain(|path, _| problems.contains_key(path));
        let new: Problems = problems
            .iter()
            .filter(|&(path, problem)| self.told.get(path) != Some(problem))
            .map(|(path, problem)| (path.clone(), problem.clone()))
            .collect();
        if new.is_empty() {
            self.waiting = None;
            return None;
        }
        let since = match &self.waiting {
            Some((waiting, since)) if *waiting == new => *since,
            _ => now,
        };
        self.waiting = Some((new, since));
        if !is_agent_idle
            || now.duration_since(since) < Self::SETTLE_TIME
            || self.sent >= Self::MAX_NOTICES_PER_PERSON_MESSAGE
        {
            return None;
        }
        let (waiting, _) = self.waiting.take()?;
        let text = describe(&waiting);
        self.told.extend(waiting);
        self.sent += 1;
        Some(text)
    }

    pub fn note_person_message(&mut self) {
        self.sent = 0;
    }
}

fn describe(problems: &Problems) -> String {
    const MAX_FILES: usize = 10;
    let mut text = format!(
        "[Plana Editor] {} changed file(s) failed to load; the game keeps the old version:",
        problems.len()
    );
    for (path, problem) in problems.iter().take(MAX_FILES) {
        text += &format!("\n- {path}: {problem}");
    }
    if problems.len() > MAX_FILES {
        text += "\n- more: engine_state hot_reload";
    }
    text += "\nIf your own change broke a file, fix it. Otherwise the person may be editing it: tell them briefly \
             what is wrong and offer to fix it.";
    text
}
