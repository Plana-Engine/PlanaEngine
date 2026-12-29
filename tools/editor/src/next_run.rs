//! How the Editor starts itself again: after a build that changed the engine, and after a crash.

use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

use log::warn;
use plana_platform::crash::{Relaunch, set_crash_relaunch};
use plana_platform::disk::{path_text, write_file_atomic};
use plana_platform::known_games::KnownGames;
use plana_platform::process::{stop_process, wait_for_process_exit};

pub const AFTER_RESTART: &str = "--after-restart";
pub const AFTER_CRASH: &str = "--after-crash";
const TAKES_OVER: &str = "--takes-over";
const GAME: &str = "--game";
const GAME_CONTENT_ROOT: &str = "--game-content-root";
const SCENE: &str = "--scene";
const CHAT_FOLDER: &str = "--ai-chat-dir";
const AGENT_PORT: &str = "--agent-port";

/// How the program that runs the Editor was started.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct ProgramStart {
    pub program: PathBuf,
    /// Without the program's name.
    pub arguments: Vec<String>,
    /// Where agents outside the Editor find the engine. The next run has the same.
    pub agent_port: Option<u16>,
    /// Has a folder for each game that the program can open.
    pub samples_folder: Option<PathBuf>,
    /// Finds the games that lie elsewhere.
    pub known_games: Option<KnownGames>,
}

impl ProgramStart {
    /// The next run also keeps the folder of the AI chat, which has the conversation and the unsaved edits.
    fn next(&self, chat_folder: &Path) -> Relaunch {
        let mut next = self.again();
        set_option(
            &mut next.arguments,
            CHAT_FOLDER,
            Some(path_text(chat_folder)),
        );
        next
    }
    fn again(&self) -> Relaunch {
        let mut next = Relaunch {
            program: self.program.clone(),
            arguments: self.arguments.clone(),
        };
        for passed_once in [AFTER_RESTART, AFTER_CRASH, TAKES_OVER] {
            set_option(&mut next.arguments, passed_once, None);
        }
        if let Some(port) = self.agent_port {
            set_option(&mut next.arguments, AGENT_PORT, Some(port.to_string()));
        }
        next
    }

    /// `scene`: the one to start from its file.
    pub fn after_restart(&self, chat_folder: &Path, scene: Option<&str>, process: u32) -> Relaunch {
        let mut next = self.next(chat_folder);
        set_option(&mut next.arguments, SCENE, scene.map(str::to_owned));
        set_option(
            &mut next.arguments,
            AFTER_RESTART,
            Some(process.to_string()),
        );
        next
    }
    pub fn after_crash(&self, chat_folder: &Path, scene: Option<&str>, process: u32) -> Relaunch {
        let mut next = self.next(chat_folder);
        if let Some(scene) = scene {
            set_option(&mut next.arguments, SCENE, Some(scene.to_owned()));
        }
        set_option(&mut next.arguments, AFTER_CRASH, Some(process.to_string()));
        next
    }
    /// What `--game` says: a name in the samples folder, or the folder of a game.
    pub fn opened_game(&self) -> Option<&str> {
        let mut arguments = self.arguments.iter();
        while let Some(argument) = arguments.next() {
            if argument == GAME {
                return arguments.next().map(String::as_str);
            }
            if let Some((GAME, game)) = argument.split_once('=') {
                return Some(game);
            }
        }
        None
    }
    /// The new run takes the place of `process`, and has a conversation of its own.
    pub fn in_other_game(&self, game: &str, scene: &str, process: u32) -> Relaunch {
        let mut next = self.again();
        for of_open_game in [GAME_CONTENT_ROOT, CHAT_FOLDER] {
            set_option(&mut next.arguments, of_open_game, None);
        }
        for (option, value) in [
            (GAME, game.to_owned()),
            (SCENE, scene.to_owned()),
            (TAKES_OVER, process.to_string()),
        ] {
            set_option(&mut next.arguments, option, Some(value));
        }
        next
    }
}

/// Takes the option out of the arguments, and puts it at their end when it has a value.
fn set_option(arguments: &mut Vec<String>, name: &str, value: Option<String>) {
    let mut kept = Vec::new();
    let mut old = std::mem::take(arguments).into_iter();
    while let Some(argument) = old.next() {
        if argument == name {
            old.next();
        } else if argument
            .split_once('=')
            .is_none_or(|(option, _)| option != name)
        {
            kept.push(argument);
        }
    }
    *arguments = kept;
    if let Some(value) = value {
        arguments.extend([name.to_owned(), value]);
    }
}

/// The file that the Editor in process `next` leaves once it is up and takes the place of the one in `process`.
pub fn take_over_mark(process: u32, next: u32) -> PathBuf {
    let marks = std::env::temp_dir().join("plana_take_over");
    marks.join(format!("{process}_{next}.up"))
}

/// Tells the Editor of this process to close, whose agent port this one goes on with, and waits for its end.
pub fn take_over(process: u32) {
    const LONGEST_END: Duration = Duration::from_secs(30);
    let mark = take_over_mark(process, std::process::id());
    if let Err(error) = write_file_atomic(&mark, &[]) {
        warn!(
            "The Editor before this one is not told to close: {}",
            error.message
        );
    }
    if !wait_for_process_exit(process, LONGEST_END) {
        warn!(
            "The Editor before this one (process {process}) still runs; its agent port may be taken"
        );
    }
}

/// Waits for the engine that started this one after a build. Says whether it had to be stopped.
pub fn wait_for_old_engine(process: u32) -> bool {
    const LONGEST_END: Duration = Duration::from_secs(60);
    if wait_for_process_exit(process, LONGEST_END) {
        return false;
    }
    let is_stopped = stop_process(process);
    if !is_stopped {
        warn!("The process before this one ({process}) has not ended; its agent port may be taken");
    }
    is_stopped
}

/// Keeps the crash handler ready to start the Editor again where it is.
pub struct CrashRelaunch {
    start: ProgramStart,
    chat_folder: PathBuf,
    ready_at: Instant,
    is_ready: bool,
    /// The scene that a crash now would open.
    scene: Option<String>,
}

impl CrashRelaunch {
    /// A run that started after a crash has to last this long before another crash starts the Editor again, so that a
    /// crash at every start does not go round forever.
    pub const PROVEN_RUN_TIME: Duration = Duration::from_secs(60);

    pub fn new(
        start: ProgramStart,
        chat_folder: PathBuf,
        is_after_crash: bool,
        now: Instant,
    ) -> Self {
        let waits = if is_after_crash {
            Self::PROVEN_RUN_TIME
        } else {
            Duration::ZERO
        };
        Self {
            start,
            chat_folder,
            ready_at: now + waits,
            is_ready: false,
            scene: None,
        }
    }

    /// In every frame.
    pub fn update(&mut self, scene: Option<&str>, now: Instant) {
        if now < self.ready_at || (self.is_ready && self.scene.as_deref() == scene) {
            return;
        }
        self.is_ready = true;
        self.scene = scene.map(str::to_owned);
        let next = self
            .start
            .after_crash(&self.chat_folder, scene, std::process::id());
        set_crash_relaunch(Some(&next));
    }
    pub fn is_ready(&self) -> bool {
        self.is_ready
    }
}

impl Drop for CrashRelaunch {
    fn drop(&mut self) {
        set_crash_relaunch(None);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn start() -> ProgramStart {
        let arguments = "--editor --scene engine://scenes/a.scene.json --after-crash 11 --after-restart=10 \
                         --takes-over 9 --no-hot-reload";
        ProgramStart {
            program: "plana".into(),
            arguments: arguments.split_whitespace().map(str::to_owned).collect(),
            agent_port: Some(4000),
            samples_folder: None,
            known_games: None,
        }
    }

    #[test]
    fn a_crash_goes_on_in_the_scene_that_was_open() {
        let scene = Some("engine://scenes/b.scene.json");
        let next = start().after_crash(Path::new("ai_chat_2"), scene, 22);
        assert_eq!(
            next.arguments.join(" "),
            "--editor --no-hot-reload --agent-port 4000 --ai-chat-dir ai_chat_2 \
             --scene engine://scenes/b.scene.json --after-crash 22"
        );
        assert_eq!(next.program, Path::new("plana"));
    }

    #[test]
    fn another_game_starts_with_its_own_content_and_chat() {
        let mut start = start();
        let of_open_game = "--game third_person_sample --game-content-root=samples/third_person_sample/content --ai-chat-dir ai_chat";
        let of_open_game = of_open_game.split_whitespace().map(str::to_owned);
        start.arguments.extend(of_open_game);
        let next = start.in_other_game("showcase", "game://scenes/c.scene.json", 22);
        assert_eq!(
            next.arguments.join(" "),
            "--editor --no-hot-reload --agent-port 4000 --game showcase --scene game://scenes/c.scene.json \
             --takes-over 22"
        );
    }

    #[test]
    fn a_run_after_a_crash_has_to_last_before_the_next_crash_starts_another() {
        let start_of_run = Instant::now();
        let make = |is_after_crash| {
            CrashRelaunch::new(start(), "ai_chat".into(), is_after_crash, start_of_run)
        };
        let mut usual = make(false);
        usual.update(None, start_of_run);
        assert!(usual.is_ready());
        drop(usual);

        let mut after_crash = make(true);
        after_crash.update(None, start_of_run);
        assert!(!after_crash.is_ready());
        after_crash.update(None, start_of_run + CrashRelaunch::PROVEN_RUN_TIME);
        assert!(after_crash.is_ready());
    }

    #[test]
    fn a_restart_opens_a_scene_only_when_the_game_does_not_go_on() {
        let next = start().after_restart(Path::new("ai_chat"), None, 22);
        assert_eq!(
            next.arguments.join(" "),
            "--editor --no-hot-reload --agent-port 4000 --ai-chat-dir ai_chat --after-restart 22"
        );
    }
}
