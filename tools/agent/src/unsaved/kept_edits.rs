use std::fs;
use std::mem;
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

use log::{error, warn};
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reader::read_object;
use plana_platform::disk::{ExclusiveFileLock, path_text, read_json_file, write_file_atomic};
use plana_runtime::runtime::Runtime;
use plana_world::scene::edits::SceneEditSet;
use plana_world::tuning_file::tuning_file_json;

use super::{UnsavedWork, WorkLostBy};

pub const WRITE_INTERVAL: Duration = Duration::from_secs(1);

/// "unsaved_edits_engine.json" is put off as "unsaved_edits_engine.put_off_1.json".
const PUT_OFF_MARK: &str = ".put_off_";
/// As "unsaved_edits_engine.not_restored_1.json", which no run offers again: a person can read what is missing in it.
const NOT_RESTORED_MARK: &str = ".not_restored_";

/// A copy on disk of the edits that no content file has yet, so that a crash does not lose them. A run that ends
/// normally deletes it: a file found at the start is what a run left that crashed, or one that started again.
#[derive(Default)]
pub struct KeptEdits {
    /// Without a file nothing is kept.
    file: Option<PathBuf>,
    leftover: Option<Leftover>,
    unreadable: Option<PathBuf>,
    /// To be offered after `leftover`.
    waiting: Vec<PathBuf>,
    /// They keep other Editors off the waiting files until all of them are answered.
    marks: Vec<ExclusiveFileLock>,
    seen: Option<EditState>,
    is_changed: bool,
    next_write: Option<Instant>,
    written: String,
    write_problem: Option<String>,
}

/// The unsaved edits of an earlier run.
pub struct Leftover {
    pub file: PathBuf,
    /// `None` for a scene that was made empty.
    pub scene_path: Option<String>,
    pub scene_edits: Json,
    pub tunings: Json,
    pub materials: Json,
    pub particle_effects: Json,
}

#[derive(PartialEq, Eq)]
struct EditState {
    scene_generation: u64,
    file_revision: u64,
    commands_run: u64,
}

impl Leftover {
    pub fn entity_count(&self) -> usize {
        self.scene_edits["entities"].elements().len()
    }
}

pub fn read_leftover(file: &Path) -> Result<Leftover> {
    let root = read_json_file(file)?;
    read_object(&root, "unsaved edits", |edits| {
        let part = |key| match edits.find(key) {
            None => Ok(Json::object()),
            Some(part) if part.is_object() => Ok(part.clone()),
            Some(_) => bail!("unsaved edits.{key}: expected an object"),
        };
        let scene_path = edits.required::<String>("scene_path")?;
        Ok(Leftover {
            file: file.to_owned(),
            scene_path: Some(scene_path).filter(|path| !path.is_empty()),
            scene_edits: part("scene_edits")?,
            tunings: part("tunings")?,
            materials: part("materials")?,
            particle_effects: part("particle_effects")?,
        })
    })
}

/// The file, where there is one, and those put off from it.
pub fn list_kept_files(file: &Path) -> Vec<PathBuf> {
    let mut kept = Vec::new();
    if file.exists() {
        kept.push(file.to_owned());
    }
    let stem = file.file_stem().unwrap_or_default().to_string_lossy();
    let put_off_start = format!("{stem}{PUT_OFF_MARK}");
    let folder = file.parent().and_then(|folder| fs::read_dir(folder).ok());
    for entry in folder.into_iter().flatten().flatten() {
        let name = entry.file_name();
        let name = name.to_string_lossy();
        // An unreadable one was put aside under a longer name.
        if name.starts_with(&put_off_start) && name.ends_with(".json") {
            kept.push(entry.path());
        }
    }
    kept.sort();
    kept
}

fn describe_unsaved(runtime: &Runtime, work: &UnsavedWork) -> Json {
    let mut tunings = Json::object();
    for name in &work.tunings {
        tunings.set(name, tuning_file_json(&runtime.world, name));
    }
    let scene = work.scenes.first();
    let path = scene.map_or(runtime.scene_path(), |scene| scene.path);
    let edits = scene.map_or_else(
        || SceneEditSet::default().to_json(),
        |scene| scene.edits.to_json(),
    );
    json_object! {
        "scene_path": path.unwrap_or_default(),
        "scene_edits": edits,
        "tunings": tunings,
        "materials": to_object(runtime.unsaved_material_looks()),
        "particle_effects": to_object(runtime.unsaved_effects()),
    }
}

fn to_object(items: impl IntoIterator<Item = (impl Into<String>, Json)>) -> Json {
    let items = items.into_iter().map(|(name, item)| (name.into(), item));
    Json::Object(items.collect())
}

fn remove_if_there(file: &Path) -> std::io::Result<()> {
    match fs::remove_file(file) {
        Err(error) if error.kind() != std::io::ErrorKind::NotFound => Err(error),
        _ => Ok(()),
    }
}

impl KeptEdits {
    /// Keeps the edits in the file from now on.
    pub fn open(&mut self, file: PathBuf) {
        *self = Self {
            waiting: list_kept_files(&file),
            file: Some(file),
            ..Self::default()
        };
        self.offer_next();
    }

    /// Offers these too, one after another.
    pub fn offer_also(&mut self, files: Vec<PathBuf>, marks: Vec<ExclusiveFileLock>) {
        self.waiting.extend(files);
        self.marks.extend(marks);
        if self.leftover.is_none() {
            self.offer_next();
        }
    }

    fn offer_next(&mut self) {
        self.leftover = None;
        while self.leftover.is_none() && !self.waiting.is_empty() {
            let next = self.waiting.remove(0);
            match read_leftover(&next) {
                Ok(leftover) => self.leftover = Some(leftover),
                Err(error) => self.put_unreadable_aside(next, &error),
            }
        }
        if self.leftover.is_none() {
            self.marks.clear();
        }
    }

    /// Under another name, so that this run does not write over what a person may still repair.
    fn put_unreadable_aside(&mut self, file: PathBuf, error: &Error) {
        let mut aside = file.clone().into_os_string();
        aside.push(".unreadable");
        let aside = PathBuf::from(aside);
        let now_at = if fs::rename(&file, &aside).is_ok() {
            aside
        } else {
            file
        };
        warn!(
            "The last run's unsaved edits in '{}' cannot be read: {error}",
            path_text(&now_at)
        );
        self.unreadable = Some(now_at);
    }

    /// The normal end of a run. Leftovers that nobody answered for stay for the next one.
    pub fn close(&mut self) {
        let closed = mem::take(self);
        if let (Some(file), None) = (closed.file, closed.leftover)
            && let Err(error) = remove_if_there(&file)
        {
            warn!("The kept copy of saved edits stays: {error}");
        }
    }

    pub fn file(&self) -> Option<&Path> {
        self.file.as_deref()
    }

    /// The end of a run that failed or starts again: the next one offers the edits as they are now.
    pub fn leave_for_next_run(&mut self, runtime: &Runtime) {
        if self.leftover.is_none()
            && let Some(file) = self.file.take()
            && let Err(error) = self.write_unsaved(&file, runtime)
        {
            error!("The unsaved edits are lost: {error}");
        }
        *self = Self::default();
    }

    /// The run goes on with the edits of the leftover in it already.
    pub fn take_leftover_as_live(&mut self) {
        self.leftover = None;
    }

    /// Writes the file when the edits changed, at most once per `WRITE_INTERVAL`, and never over a leftover.
    /// `commands_run` is that of `EditorCommands`: edits come only from commands.
    pub(crate) fn update(&mut self, runtime: &Runtime, commands_run: u64, now: Instant) {
        if self.leftover.is_some() {
            return;
        }
        let Some(file) = self.file.clone() else {
            return;
        };
        let current = Some(EditState {
            scene_generation: runtime.scene_generation(),
            file_revision: runtime.scene_edits().file_revision(),
            commands_run,
        });
        self.is_changed |= self.seen != current;
        self.seen = current;
        if !self.is_changed || self.next_write.is_some_and(|next| now < next) {
            return;
        }
        self.next_write = Some(now + WRITE_INTERVAL);
        let written = self.write_unsaved(&file, runtime);
        self.is_changed = written.is_err();
        let problem = written.err().map(|error| error.message);
        if let Some(problem) = &problem
            && self.write_problem != Some(problem.clone())
        {
            warn!("A crash would lose the unsaved edits: {problem}");
        }
        self.write_problem = problem;
    }

    fn write_unsaved(&mut self, file: &Path, runtime: &Runtime) -> Result<()> {
        let work = UnsavedWork::find(runtime, WorkLostBy::Quitting);
        let text = if work.is_empty() {
            String::new()
        } else {
            describe_unsaved(runtime, &work).to_canonical_text()
        };
        if text == self.written {
            return Ok(());
        }
        if text.is_empty() {
            remove_if_there(file).map_err(|error| {
                let message = format!("cannot delete '{}': {error}", path_text(file));
                Error::new(ErrorCode::IoFailed, message)
            })?;
        } else {
            write_file_atomic(file, text.as_bytes())?;
        }
        self.written = text;
        Ok(())
    }

    /// The file of the last run that could not be read, once, for the person.
    pub fn take_unreadable(&mut self) -> Option<PathBuf> {
        self.unreadable.take()
    }
    pub fn leftover(&self) -> Option<&Leftover> {
        self.leftover.as_ref()
    }

    /// Opens the scene of the leftover with its edits, still unsaved. A failure keeps the leftover. The others wait
    /// for the next run, which has room for another scene.
    pub(crate) fn restore_leftover(&mut self, runtime: &mut Runtime) -> Result<Json> {
        let (Some(leftover), Some(file)) = (&self.leftover, &self.file) else {
            return Err(nothing_waits());
        };
        let edits = SceneEditSet::from_json(&leftover.scene_edits)?;
        let mut skipped = Vec::new();
        if leftover.scene_path.is_some() || !edits.is_empty() {
            skipped = runtime.open_scene_with_edits(leftover.scene_path.as_deref(), edits)?;
        }
        let mut tunings = Vec::new();
        let mut problems = Vec::new();
        for (name, values) in leftover.tunings.members() {
            match runtime.replace_tuning(name, values) {
                Ok(()) => tunings.push(name.clone()),
                Err(error) => problems.push(error.message),
            }
        }
        problems.extend(runtime.restore_material_looks(&leftover.materials));
        problems.extend(runtime.restore_unsaved_effects(&leftover.particle_effects));
        let effects = runtime.unsaved_effects().into_keys().map(str::to_owned);
        let kept_in = if problems.is_empty() && skipped.is_empty() {
            None
        } else {
            keep_what_is_missing(&leftover.file, file)
        };
        let restored = json_object! {
            "scene_path": leftover.scene_path.as_deref(),
            "edited_entities": runtime.scene_edits().len(),
            "skipped_edit_entities": skipped.iter().map(ToString::to_string).collect::<Vec<_>>(),
            "tunings": tunings,
            "materials": runtime.changed_material_looks().len(),
            "particle_effects": effects.collect::<Vec<_>>(),
            "problems": problems,
            "kept_in": kept_in.as_deref().map(path_text),
            "others_waiting": self.waiting.len(),
        };
        // From here on these are this run's own unsaved edits.
        if let Err(error) = fs::rename(&leftover.file, file) {
            warn!(
                "'{}' stays although its edits are back: {error}",
                path_text(&leftover.file)
            );
        }
        self.written = fs::read_to_string(file).unwrap_or_default();
        self.waiting.clear();
        self.offer_next();
        Ok(restored)
    }

    pub(crate) fn discard_leftover(&mut self) -> Result<()> {
        let leftover = self.leftover.as_ref().ok_or_else(nothing_waits)?;
        if let Err(error) = remove_if_there(&leftover.file) {
            warn!("The last run's unsaved edits will be offered again: {error}");
        }
        self.offer_next();
        Ok(())
    }

    /// Goes on without an answer: the next run offers them again.
    pub(crate) fn put_off_leftover(&mut self) -> Result<()> {
        let leftover = self.leftover.as_ref().ok_or_else(nothing_waits)?;
        if self.file.as_ref() == Some(&leftover.file) {
            let file = &leftover.file;
            if let Err(error) = fs::rename(file, free_name(file, PUT_OFF_MARK)) {
                warn!("The unsaved edits cannot be put off: {error}");
                return Ok(());
            }
        }
        self.offer_next();
        Ok(())
    }
}

/// The first name with a number that no file has yet.
fn free_name(file: &Path, mark: &str) -> PathBuf {
    let stem = file.file_stem().unwrap_or_default().to_string_lossy();
    let numbered = |number| file.with_file_name(format!("{stem}{mark}{number}.json"));
    let free = (1..).map(numbered).find(|name| !name.exists());
    free.expect("there are more numbers than files")
}

/// Copies the leftover, as the file of this run holds only what is in it again.
fn keep_what_is_missing(leftover: &Path, file: &Path) -> Option<PathBuf> {
    let copy = free_name(file, NOT_RESTORED_MARK);
    match fs::copy(leftover, &copy) {
        Ok(_) => Some(copy),
        Err(error) => {
            error!("What could not be restored is lost: {error}");
            None
        }
    }
}

fn nothing_waits() -> Error {
    Error::refused("no unsaved edits of a crashed run are waiting")
}
