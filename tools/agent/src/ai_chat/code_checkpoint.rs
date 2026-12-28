//! Undoes what one reply of the AI changed in the files of the person's git repository, and nothing else.

use std::collections::BTreeSet;
use std::path::{Path, PathBuf};
use std::process::Command;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::{Duration, Instant};

use plana_core::NamedEnum;
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reader::{JsonObjectReader, read_object};
use plana_platform::disk::{path_text, read_json_file, real_path, write_file_atomic};
use plana_platform::download::sha256_hex_of_file;
use plana_platform::process::{find_executable_on_path, run};

const GIT_TIMEOUT: Duration = Duration::from_secs(30);

/// Where the state from before the reply is.
#[derive(Clone, Copy, Debug, PartialEq, Eq, NamedEnum)]
#[named_enum(snake_case)]
pub enum FileBefore {
    Committed,
    /// The storage folder has a copy.
    Saved,
    /// It did not exist.
    Missing,
}

/// A file when the reply ended.
#[derive(Clone, Debug, PartialEq, Eq)]
pub enum FileAfter {
    /// The hash of what it held, or `None` when the reply deleted it.
    Known(Option<String>),
    /// It could not be read, so nobody can tell whether it changed since.
    Unreadable,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct ChangedFile {
    /// From the repository's root, as all paths here.
    pub path: String,
    pub before: FileBefore,
    pub after: FileAfter,
}

/// A file that was not as committed when the reply began. The storage folder has a copy of it, under its number.
#[derive(Clone, Debug, PartialEq, Eq)]
struct KeptFile {
    path: String,
    /// `None` when it did not exist.
    hash: Option<String>,
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct CodeCheckpoint {
    repository: PathBuf,
    storage: PathBuf,
    head_before: String,
    /// The reply made a commit.
    head_moved: bool,
    kept: Vec<KeptFile>,
    /// A folder ends in '/' and stands for all it holds.
    ignored_before: BTreeSet<String>,
    changed: Vec<ChangedFile>,
    is_finished: bool,
}

#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct CodeUndo {
    pub restored: Vec<String>,
    /// Changed again since the reply, so left as they are.
    pub skipped: Vec<String>,
    pub problems: Vec<String>,
    pub needs_rebuild: bool,
}

/// Whether the program has to be built again when this file changes.
pub fn is_built_file(path: &str) -> bool {
    let path = Path::new(path);
    let is = |extension: &str| path.extension().is_some_and(|found| found == extension);
    is("rs") || is("toml") || path.file_name().is_some_and(|name| name == "Cargo.lock")
}

impl CodeCheckpoint {
    /// `storage`: a folder that becomes this checkpoint's own; what it holds is deleted.
    pub fn begin(repository: &Path, storage: &Path) -> Result<Self> {
        let status = GitStatus::read(repository)?;
        let mut checkpoint = Self {
            repository: repository.to_owned(),
            storage: storage.to_owned(),
            head_before: read_head(repository)?,
            ignored_before: status.ignored,
            ..Self::default()
        };
        _ = std::fs::remove_dir_all(storage);
        std::fs::create_dir_all(storage).map_err(|error| {
            let message = format!("cannot create '{}': {error}", path_text(storage));
            Error::new(ErrorCode::IoFailed, message)
        })?;
        for path in status.changed {
            checkpoint.keep(path)?;
        }
        Ok(checkpoint)
    }

    /// The person wrote this file since the reply began: what it holds now is theirs, so an undo goes back to that.
    pub fn keep_persons_file(&mut self, file: &Path) -> Result<()> {
        let file = real_path(file);
        // No undo touches what is not in the repository.
        let Ok(path) = file.strip_prefix(real_path(&self.repository)) else {
            return Ok(());
        };
        let path = path_text(path);
        self.changed.retain(|changed| changed.path != path);
        self.keep(path)
    }

    /// What an undo brings back for this file is what it holds now.
    fn keep(&mut self, path: String) -> Result<()> {
        let file = self.repository.join(&path);
        let hash = hash_of(&file)?;
        let place = self.kept.iter().position(|kept| kept.path == path);
        let place = place.unwrap_or(self.kept.len());
        if hash.is_some() {
            std::fs::copy(&file, self.saved_copy(place)).map_err(|error| {
                let message = format!("cannot keep a copy of '{path}': {error}");
                Error::new(ErrorCode::IoFailed, message)
            })?;
        }
        let kept = KeptFile { path, hash };
        match self.kept.get_mut(place) {
            Some(known) => *known = kept,
            None => self.kept.push(kept),
        }
        Ok(())
    }

    fn saved_copy(&self, place: usize) -> PathBuf {
        self.storage.join(format!("file_{place}"))
    }

    /// The reply is over: finds what it changed.
    pub fn finish(&mut self) -> Result<()> {
        self.changed.clear();
        self.head_moved = read_head(&self.repository)? != self.head_before;
        if !self.head_moved {
            self.find_changes()?;
            self.ignored_before.clear();
        }
        self.is_finished = true;
        Ok(())
    }

    fn find_changes(&mut self) -> Result<()> {
        let after = GitStatus::read(&self.repository)?;
        let committed = ["ls-tree", "-r", "-z", "--full-tree", "--name-only"];
        let committed = git(
            &self.repository,
            &[&committed[..], &[&self.head_before]].concat(),
        )?;
        let committed: BTreeSet<&str> = committed.split('\0').collect();

        let mut candidates: BTreeSet<String> =
            self.kept.iter().map(|kept| kept.path.clone()).collect();
        // A file that was ignored before may have been there already, and no copy of it was kept.
        let is_known = |path: &String| !self.was_ignored(path);
        candidates.extend(after.changed.into_iter().filter(is_known));
        for path in candidates {
            let after = match hash_of(&self.repository.join(&path)) {
                Ok(hash) => FileAfter::Known(hash),
                Err(_) => FileAfter::Unreadable,
            };
            let kept = self.kept.iter().find(|kept| kept.path == path);
            let before = match kept {
                Some(kept) if after == FileAfter::Known(kept.hash.clone()) => continue,
                Some(KeptFile { hash: Some(_), .. }) => FileBefore::Saved,
                None if committed.contains(path.as_str()) => FileBefore::Committed,
                _ => FileBefore::Missing,
            };
            self.changed.push(ChangedFile {
                path,
                before,
                after,
            });
        }
        // The other copies only take disk space.
        for (place, kept) in self.kept.iter().enumerate() {
            if !self.changed.iter().any(|changed| changed.path == kept.path) {
                _ = std::fs::remove_file(self.saved_copy(place));
            }
        }
        Ok(())
    }

    fn was_ignored(&self, path: &str) -> bool {
        let mut ignored = self.ignored_before.iter();
        ignored.any(|entry| path == entry || (entry.ends_with('/') && path.starts_with(entry)))
    }

    pub fn is_finished(&self) -> bool {
        self.is_finished
    }
    pub fn storage(&self) -> &Path {
        &self.storage
    }
    /// Whether there is something that an undo would do or say.
    pub fn has_changes(&self) -> bool {
        self.head_moved || !self.changed.is_empty()
    }
    /// Its files are left as they are then.
    pub fn made_commit(&self) -> bool {
        self.head_moved
    }
    pub fn changed(&self) -> &[ChangedFile] {
        &self.changed
    }

    pub fn undo(&self) -> CodeUndo {
        let mut undo = CodeUndo::default();
        if self.head_moved {
            let problem =
                "The AI made a git commit in that reply, so its file changes were left as they are";
            undo.problems.push(problem.to_owned());
            return undo;
        }
        for changed in &self.changed {
            let path = &changed.path;
            let is_as_the_reply_left_it = match &changed.after {
                FileAfter::Known(after) => {
                    hash_of(&self.repository.join(path)).map(|now| now == *after)
                }
                FileAfter::Unreadable => Err(Error::new(
                    ErrorCode::IoFailed,
                    "it could not be read when the reply ended, so it was left as it is",
                )),
            };
            let restored = match is_as_the_reply_left_it {
                Ok(true) => self.restore(changed),
                Ok(false) => {
                    undo.skipped.push(path.clone());
                    continue;
                }
                Err(error) => Err(error),
            };
            match restored {
                Ok(()) => {
                    undo.restored.push(path.clone());
                    undo.needs_rebuild |= is_built_file(path);
                }
                Err(error) => undo.problems.push(format!("{path}: {error}")),
            }
        }
        undo
    }

    fn restore(&self, changed: &ChangedFile) -> Result<()> {
        let file = self.repository.join(&changed.path);
        let failed = |error: std::io::Error| Error::new(ErrorCode::IoFailed, error.to_string());
        match changed.before {
            FileBefore::Committed => {
                let source = format!("--source={}", self.head_before);
                let restore = ["restore", &source, "--worktree", "--", &changed.path];
                git(&self.repository, &restore)?;
            }
            FileBefore::Saved => {
                let mut kept = self.kept.iter();
                let Some(place) = kept.position(|kept| kept.path == changed.path) else {
                    bail!("its saved copy is missing");
                };
                if let Some(folder) = file.parent() {
                    std::fs::create_dir_all(folder).map_err(failed)?;
                }
                std::fs::copy(self.saved_copy(place), &file).map_err(failed)?;
            }
            FileBefore::Missing => match std::fs::remove_file(&file) {
                Err(error) if error.kind() != std::io::ErrorKind::NotFound => {
                    return Err(failed(error));
                }
                _ => {}
            },
        }
        Ok(())
    }

    fn to_json(&self) -> Json {
        let with_hash = |mut file: Json, hash: &Option<String>| {
            if let Some(hash) = hash {
                file.set("hash", hash);
            }
            file
        };
        let kept = self.kept.iter();
        let kept = kept.map(|kept| with_hash(json_object! {"path": &kept.path}, &kept.hash));
        let changed = self.changed.iter().map(|changed| {
            let file = json_object! {
                "path": &changed.path,
                "before": changed.before.name(),
            };
            match &changed.after {
                FileAfter::Known(hash) => with_hash(file, hash),
                FileAfter::Unreadable => {
                    let mut file = file;
                    file.set("unreadable", true);
                    file
                }
            }
        });
        json_object! {
            "repository": path_text(&self.repository),
            "storage": path_text(&self.storage),
            "head_before": &self.head_before,
            "head_moved": self.head_moved,
            "finished": self.is_finished,
            "ignored_before": self.ignored_before.iter().collect::<Vec<_>>(),
            "kept": kept.collect::<Vec<_>>(),
            "changed": changed.collect::<Vec<_>>(),
        }
    }

    fn from_json(checkpoint: &JsonObjectReader) -> Result<Self> {
        let ignored: Vec<String> = checkpoint.required("ignored_before")?;
        Ok(Self {
            repository: checkpoint.required::<String>("repository")?.into(),
            storage: checkpoint.required::<String>("storage")?.into(),
            head_before: checkpoint.required("head_before")?,
            head_moved: checkpoint.required("head_moved")?,
            is_finished: checkpoint.required("finished")?,
            ignored_before: ignored.into_iter().collect(),
            kept: checkpoint.array("kept", |kept| {
                Ok(KeptFile {
                    path: kept.required("path")?,
                    hash: kept.get("hash")?,
                })
            })?,
            changed: checkpoint.array("changed", |changed| {
                Ok(ChangedFile {
                    path: changed.required("path")?,
                    before: changed.required("before")?,
                    after: if changed.get("unreadable")?.unwrap_or(false) {
                        FileAfter::Unreadable
                    } else {
                        FileAfter::Known(changed.get("hash")?)
                    },
                })
            })?,
        })
    }
}

fn checkpoints_file(folder: &Path) -> PathBuf {
    folder.join("checkpoints.json")
}

/// None when the folder has no list of them.
pub fn read_checkpoints(folder: &Path) -> Result<Vec<CodeCheckpoint>> {
    let file = checkpoints_file(folder);
    match read_json_file(&file) {
        Ok(json) => read_object(&json, path_text(&file), |list| {
            list.array("checkpoints", CodeCheckpoint::from_json)
        }),
        Err(error) if error.code == ErrorCode::NotFound => Ok(Vec::new()),
        Err(error) => Err(error),
    }
}

pub fn write_checkpoints(folder: &Path, checkpoints: &[CodeCheckpoint]) -> Result<()> {
    let list: Vec<Json> = checkpoints.iter().map(CodeCheckpoint::to_json).collect();
    let json = json_object! {"checkpoints": list};
    let text = json.to_canonical_text();
    write_file_atomic(&checkpoints_file(folder), text.as_bytes())
}

/// Returns what git writes. With -z it names files as they are, each followed by a zero.
fn git(repository: &Path, arguments: &[&str]) -> Result<String> {
    let Some(program) = find_executable_on_path("git") else {
        return Err(Error::new(ErrorCode::NotFound, "git is not on PATH"));
    };
    let name = arguments.first().copied().unwrap_or_default();
    let mut command = Command::new(program);
    command.args(arguments).current_dir(repository);
    let deadline = Instant::now() + GIT_TIMEOUT;
    let is_overdue = AtomicBool::new(false);
    let finished = run(command, &is_overdue, || {
        is_overdue.store(Instant::now() > deadline, Ordering::Relaxed);
    });
    let finished = finished.context(format!("git {name}"))?;
    if finished.exit_code != 0 {
        let reason = finished.error_lines.first();
        let reason = reason.map_or(String::new(), |line| format!(": {line}"));
        let message = format!("git {name} failed{reason}");
        return Err(Error::new(ErrorCode::IoFailed, message));
    }
    Ok(finished.output_lines.join("\n"))
}

fn read_head(repository: &Path) -> Result<String> {
    git(repository, &["rev-parse", "HEAD"])
}

struct GitStatus {
    /// Files that differ from the last commit, and files that git does not track.
    changed: BTreeSet<String>,
    ignored: BTreeSet<String>,
}

impl GitStatus {
    fn read(repository: &Path) -> Result<Self> {
        let status = git(
            repository,
            &[
                "status",
                "--porcelain=v1",
                "-z",
                "--untracked-files=all",
                "--ignored=matching",
                "--no-renames",
            ],
        )?;
        let (mut changed, mut ignored) = (BTreeSet::new(), BTreeSet::new());
        // "XY <path>"
        for entry in status.split('\0') {
            if let Some((state, path)) = entry.split_at_checked(3) {
                let paths = if state == "!! " {
                    &mut ignored
                } else {
                    &mut changed
                };
                paths.insert(path.to_owned());
            }
        }
        Ok(Self { changed, ignored })
    }
}

/// `None` for what is not a file: a missing path, a folder, a link to a folder.
fn hash_of(file: &Path) -> Result<Option<String>> {
    match std::fs::metadata(file) {
        Ok(metadata) if metadata.is_file() => sha256_hex_of_file(file).map(Some),
        Ok(_) => Ok(None),
        Err(error) => match error.kind() {
            std::io::ErrorKind::NotFound | std::io::ErrorKind::NotADirectory => Ok(None),
            _ => {
                let message = format!("'{}' cannot be read: {error}", path_text(file));
                Err(Error::new(ErrorCode::IoFailed, message))
            }
        },
    }
}
