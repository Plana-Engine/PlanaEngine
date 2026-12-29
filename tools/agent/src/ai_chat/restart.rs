//! What the AI reads after a build that it asked for, and after a crash; and what the engine that quits leaves for the
//! one that takes its place.

use std::path::{Path, PathBuf};

use plana_core::error::{ErrorCode, Result};
use plana_core::json_object;
use plana_core::reader::read_object;
use plana_platform::disk::{path_text, read_file, read_json_file, write_file_atomic};

use super::attachments::PersonMessage;

/// `output`: what the compiler wrote.
pub fn build_failed_message(output: &str, build_sec: f64) -> String {
    let tail = tail_of(output);
    let tail = if tail.is_empty() {
        "(no build output)"
    } else {
        tail
    };
    format!(
        "The rebuild FAILED ({build_sec:.0} s). The engine did not stop: the game goes on with the code it had. Fix \
         the errors, then call engine_rebuild_restart again. End of the build output:\n{tail}"
    )
}

/// The last lines, as many as are worth reading.
fn tail_of(output: &str) -> &str {
    const MAX_LINES: usize = 60;
    const MAX_BYTES: usize = 6000;
    let output = output.trim_end();
    let first = output.ceil_char_boundary(output.len().saturating_sub(MAX_BYTES));
    let mut line_starts = output.rmatch_indices('\n').map(|(place, _)| place + 1);
    match line_starts.nth(MAX_LINES - 1) {
        Some(start) if start >= first => &output[start..],
        _ if first == 0 => output,
        _ => {
            let rest = &output[first..];
            rest.split_once('\n').map_or(rest, |(_, lines)| lines)
        }
    }
}

pub fn swap_failed_message(reason: &str) -> String {
    format!(
        "The rebuild succeeded, but the running game could NOT take over the new game code: {reason}. The engine did \
         not stop: the game goes on with the code it had. Fix this, then call engine_rebuild_restart again."
    )
}

/// `dropped`: what the new code could not take over.
pub fn swap_message(build_sec: f64, swap_ms: f64, dropped: &[String]) -> String {
    let kept = if dropped.is_empty() {
        "everything carried over.".to_owned()
    } else {
        format!(
            "it goes on where it was, except what this build could not take back{}",
            describe_dropped(dropped)
        )
    };
    format!(
        "The rebuild succeeded and the running game took over the new game code without a restart; {kept} Check your \
         change in the running game and tell the person the result. Times: build {build_sec:.1} s, swap \
         {swap_ms:.0} ms."
    )
}

fn describe_dropped(dropped: &[String]) -> String {
    format!(
        " (each starts at its default; set it again if it matters):\n- {}\n",
        dropped.join("\n- ")
    )
}

/// `report`: the crash handler's text report, when there is one.
pub fn crash_message(report: Option<&Path>) -> String {
    /// The top of the callstack comes first.
    const MAX_BYTES: usize = 12000;
    let report = match report {
        None => "The crash left no report.".to_owned(),
        Some(path) => {
            let mut text = match read_file(path) {
                Ok(bytes) => String::from_utf8_lossy(&bytes).into_owned(),
                Err(error) => error.message,
            };
            text.truncate(text.floor_char_boundary(MAX_BYTES));
            format!("Crash report '{}':\n{text}", path_text(path))
        }
    };
    format!(
        "The Editor crashed and started again by itself; a reply of yours that was running was cut off. Find the \
         cause in the code, starting from the crash report, fix it, call engine_rebuild_restart and tell the person \
         what was wrong. When you cannot find the cause, say so and change nothing.\n{report}"
    )
}

/// What the engine that quits leaves in a file for the one that takes its place.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct RestartNote {
    /// `None` for a scene without a file.
    pub scene: Option<String>,
    /// Where the game goes on; `None` starts the scene from its file.
    pub fast_restart: Option<PathBuf>,
    pub build_sec: f64,
    pub launched_unix_ms: i64,
    /// Sent by the person and not given to the AI yet.
    pub person_messages: Vec<PersonMessage>,
}

impl RestartNote {
    pub fn write(&self, file: &Path) -> Result<()> {
        let person_messages = self.person_messages.iter().map(|message| {
            let files = message.files.iter().map(|file| path_text(file));
            json_object! {"text": &message.text, "files": files.collect::<Vec<_>>()}
        });
        let json = json_object! {
            "scene_path": self.scene.clone(),
            "fast_restart_path": self.fast_restart.as_deref().map(path_text),
            "build_sec": self.build_sec,
            "launched_unix_ms": self.launched_unix_ms,
            "person_messages": person_messages.collect::<Vec<_>>(),
        };
        write_file_atomic(file, json.to_canonical_text().as_bytes())
    }

    /// `None` without a file. Taken once: removes the file.
    pub fn take(file: &Path) -> Result<Option<Self>> {
        let read = read_json_file(file);
        if matches!(&read, Err(error) if error.code == ErrorCode::NotFound) {
            return Ok(None);
        }
        _ = std::fs::remove_file(file);
        let json = read?;
        let note = read_object(&json, path_text(file), |note| {
            Ok(Self {
                scene: note.get_nullable("scene_path")?,
                fast_restart: note
                    .get_nullable::<String>("fast_restart_path")?
                    .map(PathBuf::from),
                build_sec: note.get_or("build_sec", 0.0)?,
                launched_unix_ms: note.get_or("launched_unix_ms", 0)?,
                person_messages: note.array("person_messages", |message| {
                    let files = message.get_or("files", Vec::<String>::new())?;
                    Ok(PersonMessage {
                        text: message.get_or("text", String::new())?,
                        files: files.into_iter().map(PathBuf::from).collect(),
                    })
                })?,
            })
        })?;
        Ok(Some(note))
    }

    pub fn message(&self, came_back: &CameBack) -> String {
        let scene = self.scene.as_deref().unwrap_or("an empty scene");
        let place = match &came_back.game {
            _ if self.fast_restart.is_none() => {
                format!("in {scene} (the scene starts from its saved file)")
            }
            Err(error) => format!(
                "in {scene}, which started from its saved file: the game could not go on where it was ({error})"
            ),
            Ok(dropped) if dropped.is_empty() => {
                format!("in {scene} where the game was; everything carried over")
            }
            Ok(dropped) => format!(
                "in {scene} where the game was, except what this build could not take back{}",
                describe_dropped(dropped)
            ),
        };
        let stopped = if came_back.old_engine_was_stopped {
            " The engine had not exited a minute after it quit, so the new one stopped it; tell the person, it is a \
             bug to look into."
        } else {
            ""
        };
        format!(
            "The rebuild succeeded and the engine restarted {place}. Check your change in the running game and tell \
             the person the result. Times: build {:.0} s, start {:.1} s, restore {:.0} ms.{stopped}",
            self.build_sec, came_back.start_sec, came_back.restore_ms
        )
    }
}

/// How the engine that took the place came back.
#[derive(Clone, Debug, PartialEq)]
pub struct CameBack {
    pub start_sec: f64,
    pub restore_ms: f64,
    /// What this build could not take back, or why the game starts from the scene's file.
    pub game: std::result::Result<Vec<String>, String>,
    /// The engine before had not ended by itself.
    pub old_engine_was_stopped: bool,
}
