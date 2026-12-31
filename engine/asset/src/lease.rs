//! Assets that are loaded or being loaded, and who uses them.

use std::collections::HashMap;
use std::fmt;
use std::sync::atomic::{AtomicBool, AtomicU32, AtomicU64, Ordering};
use std::sync::{Arc, Mutex, OnceLock, PoisonError};

use plana_core::error::{Error, ErrorCode, Result};
use plana_core::files::Files;
use plana_core::sections;

use crate::asset_manager::LOADERS;

pub type SharedFiles = Arc<dyn Files + Send + Sync>;

/// A kind of asset that the asset manager loads.
pub trait Asset: Sized + Send + Sync + 'static {
    /// As messages call it.
    const NAME: &'static str;
    fn read(logical_path: &str, bytes: &[u8]) -> Result<Self>;
    fn set_logical_path(&mut self, path: String);
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum LoadState {
    Loading,
    Ready,
    Failed,
    /// Its cooked file changed or something else took its key: ask the asset manager for the key again.
    Unloaded,
}

#[derive(Default)]
pub(crate) struct LoadCounts {
    pub completed: AtomicU64,
    pub failed: AtomicU64,
}

/// What a load needs; whoever takes it out of the slot reads the file.
struct Source {
    files: SharedFiles,
    counts: Arc<LoadCounts>,
}

pub(crate) struct Slot<T> {
    key: String,
    /// None for an asset made in memory.
    cooked_path: Option<String>,
    source: Mutex<Option<Source>>,
    loaded: OnceLock<Result<Arc<T>>>,
    is_unloaded: AtomicBool,
    users: AtomicU32,
}

impl<T: Asset> Slot<T> {
    fn new(key: &str, cooked_path: Option<String>, source: Option<Source>) -> Self {
        Self {
            key: key.to_owned(),
            cooked_path,
            source: Mutex::new(source),
            loaded: OnceLock::new(),
            is_unloaded: AtomicBool::new(false),
            users: AtomicU32::new(0),
        }
    }

    fn finished(key: &str, loaded: Result<Arc<T>>) -> Self {
        let slot = Self::new(key, None, None);
        slot.loaded.get_or_init(|| loaded);
        slot
    }

    fn read(&self, files: &dyn Files) -> Result<Arc<T>> {
        let cooked_path = self.cooked_path.as_deref().unwrap_or(&self.key);
        let bytes = files.read(cooked_path).map_err(|error| match error.code {
            ErrorCode::NotFound => Error::not_found("no such cooked file"),
            _ => error,
        })?;
        Ok(Arc::new(T::read(&self.key, &bytes)?))
    }

    /// Reads the file unless another thread does or did.
    pub fn load(&self) {
        let source = self
            .source
            .lock()
            .unwrap_or_else(PoisonError::into_inner)
            .take();
        let Some(source) = source else {
            return;
        };
        let loaded = self.read(source.files.as_ref());
        let count = match &loaded {
            Ok(_) => &source.counts.completed,
            Err(error) => {
                log::warn!(
                    "Failed to load {} '{}' (cooked='{}'): {error}",
                    T::NAME,
                    self.key,
                    self.cooked_path.as_deref().unwrap_or_default()
                );
                &source.counts.failed
            }
        };
        count.fetch_add(1, Ordering::Relaxed);
        self.loaded.get_or_init(|| loaded);
    }

    fn state(&self) -> LoadState {
        if self.is_unloaded.load(Ordering::Acquire) {
            return LoadState::Unloaded;
        }
        match self.loaded.get() {
            None => LoadState::Loading,
            Some(Ok(_)) => LoadState::Ready,
            Some(Err(_)) => LoadState::Failed,
        }
    }

    fn data(&self) -> Option<&Arc<T>> {
        if self.is_unloaded.load(Ordering::Acquire) {
            return None;
        }
        self.loaded.get()?.as_ref().ok()
    }
}

/// Keeps an asset loaded. Two leases are equal when they hold the same one.
pub struct Lease<T: Asset>(Arc<Slot<T>>);

impl<T: Asset> Lease<T> {
    fn new(slot: &Arc<Slot<T>>) -> Self {
        slot.users.fetch_add(1, Ordering::Relaxed);
        Self(slot.clone())
    }

    pub(crate) fn failed(key: &str, error: Error) -> Self {
        Self::new(&Arc::new(Slot::finished(key, Err(error))))
    }

    pub fn state(&self) -> LoadState {
        self.0.state()
    }

    /// None while it loads, when that failed and once it is unloaded.
    pub fn get(&self) -> Option<&Arc<T>> {
        self.0.data()
    }

    /// Why it could not be loaded.
    pub fn error(&self) -> Option<&Error> {
        self.0.loaded.get()?.as_ref().err()
    }

    /// Until the load succeeded or failed. The calling thread reads the file itself when no other has begun.
    pub fn wait(&self) {
        self.0.load();
        if self.0.loaded.get().is_none() {
            sections::wait_for("asset.wait_for_load", &["asset.load"], || {
                self.0.loaded.wait()
            });
        }
    }

    /// How many leases hold the asset.
    pub fn user_count(&self) -> u32 {
        self.0.users.load(Ordering::Relaxed)
    }
}

impl<T: Asset> Clone for Lease<T> {
    fn clone(&self) -> Self {
        Self::new(&self.0)
    }
}

impl<T: Asset> Drop for Lease<T> {
    fn drop(&mut self) {
        self.0.users.fetch_sub(1, Ordering::Relaxed);
    }
}

impl<T: Asset> PartialEq for Lease<T> {
    fn eq(&self, other: &Self) -> bool {
        Arc::ptr_eq(&self.0, &other.0)
    }
}
impl<T: Asset> Eq for Lease<T> {}

impl<T: Asset> fmt::Debug for Lease<T> {
    fn fmt(&self, formatter: &mut fmt::Formatter) -> fmt::Result {
        write!(
            formatter,
            "{} '{}' ({:?})",
            T::NAME,
            self.0.key,
            self.state()
        )
    }
}

/// A key that now stands for another cooked file, or for none.
pub(crate) struct MovedAsset {
    pub key: String,
    pub old_cooked_path: String,
}

/// The assets of one kind by key and by cooked path: keys with the same file share one.
#[doc(hidden)]
pub struct Table<T>(HashMap<String, Arc<Slot<T>>>);

impl<T> Default for Table<T> {
    fn default() -> Self {
        Self(HashMap::new())
    }
}

impl<T: Asset> Table<T> {
    pub(crate) fn find(&self, key: &str) -> Option<Lease<T>> {
        self.0.get(key).map(Lease::new)
    }

    pub(crate) fn find_ready(&self, path: &str) -> Option<Arc<T>> {
        self.0.get(path)?.data().cloned()
    }

    /// Returns the asset and, when it is new, what loads it.
    pub(crate) fn find_or_add(
        &mut self,
        key: &str,
        cooked_path: &str,
        files: &SharedFiles,
        counts: &Arc<LoadCounts>,
    ) -> (Lease<T>, Option<Arc<Slot<T>>>) {
        if let Some(lease) = self.find(key) {
            return (lease, None);
        }
        if let Some(slot) = self.0.get(cooked_path).cloned() {
            self.0.insert(key.to_owned(), slot.clone());
            return (Lease::new(&slot), None);
        }
        let source = Source {
            files: files.clone(),
            counts: counts.clone(),
        };
        let slot = Arc::new(Slot::new(key, Some(cooked_path.to_owned()), Some(source)));
        self.0.insert(key.to_owned(), slot.clone());
        self.0.insert(cooked_path.to_owned(), slot.clone());
        (Lease::new(&slot), Some(slot))
    }

    pub(crate) fn add_made(&mut self, key: &str, mut data: T) -> Lease<T> {
        if let Some(replaced) = self.0.get(key).cloned() {
            self.unload(&replaced);
        }
        data.set_logical_path(key.to_owned());
        let slot = Arc::new(Slot::finished(key, Ok(Arc::new(data))));
        self.0.insert(key.to_owned(), slot.clone());
        Lease::new(&slot)
    }

    fn unload(&mut self, slot: &Arc<Slot<T>>) {
        slot.is_unloaded.store(true, Ordering::Release);
        self.0.retain(|_, other| !Arc::ptr_eq(slot, other));
    }

    /// Another thread frees the memory, as that of a whole level takes longer than a frame has.
    fn unload_where(&mut self, mut chosen: impl FnMut(&Slot<T>) -> bool) -> usize {
        let count = self.count();
        let unloaded: Vec<_> = self.0.extract_if(|_, slot| chosen(slot)).collect();
        for (_, slot) in &unloaded {
            slot.is_unloaded.store(true, Ordering::Release);
        }
        if !unloaded.is_empty() {
            LOADERS.spawn("asset.unload", move || drop(unloaded));
        }
        count - self.count()
    }

    pub(crate) fn unload_failed(&mut self) {
        self.unload_where(|slot| slot.state() == LoadState::Failed);
    }

    pub(crate) fn unload_unused(&mut self) -> usize {
        self.unload_where(|slot| {
            slot.users.load(Ordering::Relaxed) == 0 && slot.loaded.get().is_some()
        })
    }

    /// Unloads what came from the old files and returns the keys that are in use.
    pub(crate) fn unload_moved(&mut self, moved: &[MovedAsset]) -> Vec<String> {
        let mut in_use = Vec::new();
        let mut unloaded = Vec::new();
        for asset in moved {
            let Some(slot) = self.0.get(&asset.key) else {
                continue;
            };
            if slot.cooked_path.as_ref() != Some(&asset.old_cooked_path) {
                continue;
            }
            if slot.users.load(Ordering::Relaxed) > 0 {
                in_use.push(asset.key.clone());
            }
            unloaded.push(slot.clone());
        }
        for slot in &unloaded {
            self.unload(slot);
        }
        in_use
    }

    pub(crate) fn count(&self) -> usize {
        let is_first_name = |(name, slot): &(&String, &Arc<Slot<T>>)| **name == slot.key;
        self.0.iter().filter(is_first_name).count()
    }

    pub(crate) fn count_loading(&self) -> usize {
        let is_loading = |(name, slot): &(&String, &Arc<Slot<T>>)| {
            **name == slot.key && slot.loaded.get().is_none()
        };
        self.0.iter().filter(is_loading).count()
    }
}
