//! Cooks the source files of a content folder that change while the engine runs, or changed since its last run.

use std::collections::BTreeMap;
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

use log::warn;
use plana_core::error::{Error, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_platform::disk::normalize;
use plana_platform::folder_watcher::{FolderChanges, FolderWatcher};

use crate::asset_cooking::CookProcess;

/// What the cooker writes for itself: which files each cook read.
const RECORD_FILE: &str = "cooked/cooked_sources.json";
/// A program that saves may take the file away for a moment.
const SAVING_TIME: Duration = Duration::from_secs(1);

/// One content folder, the game's or the engine's. The cooker knows what a change concerns.
pub struct AssetRecooker {
    cooker: PathBuf,
    folder: PathBuf,
    /// "engine://" or "game://", how keys name the folder.
    key_start: &'static str,
    watcher: FolderWatcher,
    has_changes: bool,
    cooking: Option<CookProcess>,
    /// The error of each source, or of the whole run under `key_start`.
    failed: BTreeMap<String, String>,
    /// Since when; `None` once a warning told of it.
    deleted: BTreeMap<String, Option<Instant>>,
    cooked_count: u64,
}

pub struct CookedSource {
    pub key: String,
    pub outcome: CookOutcome,
}

pub enum CookOutcome {
    Cooked,
    Failed(Error),
    /// It failed before, and is no source any more.
    Gone,
}

impl AssetRecooker {
    pub fn new(cooker: &Path, folder: &Path, key_start: &'static str) -> Self {
        let folder = normalize(folder);
        // Watched first: a write that comes in between then still shows up as a change.
        let mut watcher = FolderWatcher::default();
        watcher.watch(&folder);
        Self {
            // Without a record the assets came cooked, as those of an installed engine do.
            has_changes: folder.join(RECORD_FILE).is_file(),
            cooker: cooker.to_owned(),
            folder,
            key_start,
            watcher,
            cooking: None,
            failed: BTreeMap::new(),
            deleted: BTreeMap::new(),
            cooked_count: 0,
        }
    }

    /// Cooks what changed and returns what became of it once all of it is done.
    pub fn update(&mut self) -> Vec<CookedSource> {
        let changes = self.watcher.take_changes();
        self.has_changes |= self.has_sources(&changes);
        self.warn_of_deleted_sources();
        let report = match &mut self.cooking {
            Some(process) => process.take_report(),
            None if self.has_changes => {
                self.has_changes = false;
                match CookProcess::start_changed(&self.cooker, &self.folder, self.key_start) {
                    Ok(process) => {
                        self.cooking = Some(process);
                        None
                    }
                    Err(error) => Some(Err(error)),
                }
            }
            None => None,
        };
        report.map_or_else(Vec::new, |report| {
            self.cooking = None;
            self.take_in(report)
        })
    }

    /// Cooks the files again whose last cook failed: what was wrong may be outside them.
    pub fn retry_failed(&mut self) {
        self.has_changes |= !self.failed.is_empty();
    }

    fn has_sources(&self, changes: &FolderChanges) -> bool {
        let is_source = |file: &PathBuf| {
            let inside = file.strip_prefix(&self.folder);
            inside.is_ok_and(|file| !file.starts_with("cooked") && !file.starts_with("local"))
        };
        changes.any_file || changes.files.iter().any(is_source)
    }

    /// An error that was told before is not told again.
    fn take_in(&mut self, report: Result<Json>) -> Vec<CookedSource> {
        let whole_run = self.key_start.to_owned();
        let report = match report {
            Ok(report) => report,
            Err(error) => {
                let known = self.failed.insert(whole_run.clone(), error.message.clone());
                let is_new = known.as_ref() != Some(&error.message);
                let failed = CookedSource {
                    key: whole_run,
                    outcome: CookOutcome::Failed(error),
                };
                return is_new.then_some(failed).into_iter().collect();
            }
        };

        let mut cooked: Vec<_> = report["cooked"].texts().map(str::to_owned).collect();
        self.cooked_count += cooked.len() as u64;
        if self.failed.contains_key(&whole_run) {
            cooked.push(whole_run);
        }
        let cooked = cooked.into_iter().map(|key| CookedSource {
            key,
            outcome: CookOutcome::Cooked,
        });
        let mut sources: Vec<CookedSource> = cooked.collect();

        let failed = report["failed"].members().iter();
        let failed = failed.map(|(key, error)| {
            let error = error.as_str().unwrap_or_default();
            (key.clone(), error.to_owned())
        });
        let failed = failed.collect();
        let known = std::mem::replace(&mut self.failed, failed);
        for (key, error) in &self.failed {
            if known.get(key) != Some(error) {
                sources.push(CookedSource {
                    key: key.clone(),
                    outcome: CookOutcome::Failed(Error::invalid(error)),
                });
            }
        }
        for key in known.into_keys() {
            let is_told = |source: &CookedSource| source.key == key;
            if !self.failed.contains_key(&key) && !sources.iter().any(is_told) {
                let outcome = CookOutcome::Gone;
                sources.push(CookedSource { key, outcome });
            }
        }

        let now = Some(Instant::now());
        let deleted = report["deleted"].texts().map(str::to_owned);
        let deleted = deleted.map(|key| {
            let since = self.deleted.get(&key).copied().unwrap_or(now);
            (key, since)
        });
        self.deleted = deleted.collect();
        sources
    }

    fn warn_of_deleted_sources(&mut self) {
        for (key, since) in &mut self.deleted {
            if since.is_some_and(|since| since.elapsed() >= SAVING_TIME) {
                *since = None;
                if !self.folder.join(&key[self.key_start.len()..]).exists() {
                    warn!(
                        "'{key}' was deleted: this computer still shows its cooked copy, and another one has none"
                    );
                }
            }
        }
    }

    pub fn key_start(&self) -> &'static str {
        self.key_start
    }
    pub fn inspect(&self) -> Json {
        json_object! {
            "is_cooking": self.cooking.is_some(),
            "cooked": self.cooked_count,
        }
    }
}
