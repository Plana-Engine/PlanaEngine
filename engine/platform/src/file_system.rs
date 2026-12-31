//! Content paths (`engine://...`, `game://...`) over folders on the disk and `.pak` files.

use std::collections::{BTreeMap, BTreeSet, HashSet};
use std::fs::{DirEntry, File};
use std::io::{Read as _, Seek as _, SeekFrom};
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Arc, Mutex, PoisonError};
use std::time::SystemTime;

use plana_core::error::{Error, ErrorCode, Result, ResultContext as _};
use plana_core::hash::{hash_string64, mix_bits};
use plana_core::json::Json;
use plana_core::json_object;
use rayon::prelude::*;

use crate::disk::{path_text, real_path, write_file_atomic};
use crate::pak::{PACKAGE_DATA_FOLDER_NAME, PakEntry, PakIndex, read_pak_index};
use crate::process::executable_folder;
use plana_core::files::Files;

/// Where several folders hold the same path, the highest priority wins.
mod priority {
    pub const EXECUTABLE_PARENTS: i32 = 20;
    pub const BESIDE_EXECUTABLE: i32 = 50;
    pub const PACKAGE: i32 = 55;
    pub const SOURCE_TREE: i32 = 60;
    pub const CHOSEN_BY_CONFIG: i32 = 100;
}

const COOKED_FOLDER: &str = "cooked/";

#[derive(Clone, Debug)]
pub struct FileSystemConfig {
    /// In place of the engine's own content folder.
    pub content_root: Option<PathBuf>,
    /// The folder of the game in `samples/`.
    pub game_name: String,
    /// The folder of the game when it lies elsewhere.
    pub game_folder: Option<PathBuf>,
    /// In place of the game's own content folder.
    pub game_content_root: Option<PathBuf>,
    pub capture_folder: Option<PathBuf>,
    pub save_folder: Option<PathBuf>,
    /// Whether paths of the operating system are read and written beside content paths.
    pub allows_disk_paths: bool,
    pub executable_folder: PathBuf,
}

impl Default for FileSystemConfig {
    fn default() -> Self {
        Self {
            content_root: None,
            game_name: String::new(),
            game_folder: None,
            game_content_root: None,
            capture_folder: None,
            save_folder: None,
            allows_disk_paths: true,
            executable_folder: executable_folder(),
        }
    }
}

/// What may be done with the files of a mounted folder.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Access {
    ReadOnly,
    ReadWrite,
}

struct Mount {
    alias: String,
    /// The folder, or the `.pak` file.
    root: PathBuf,
    priority: i32,
    writable: bool,
    pak: Option<Arc<PakIndex>>,
    /// A build copies content beside the executable. While the folder it was copied from is mounted too, only what the
    /// cooker wrote into the copy counts: a file deleted at the source is gone, not back as the build left it.
    cooked_only: bool,
}

struct FileLocation {
    disk_path: PathBuf,
    offset_bytes: u64,
    size_bytes: u64,
    /// `None` for a file in a `.pak`.
    written: Option<SystemTime>,
    in_pak: bool,
}

impl FileLocation {
    fn on_disk(path: PathBuf) -> Option<Self> {
        let metadata = std::fs::metadata(&path)
            .ok()
            .filter(|metadata| !metadata.is_dir())?;
        Some(Self {
            disk_path: path,
            offset_bytes: 0,
            size_bytes: metadata.len(),
            written: metadata.modified().ok(),
            in_pak: false,
        })
    }

    fn read(&self, target: &mut [u8]) -> Result<()> {
        let place = SeekFrom::Start(self.offset_bytes);
        File::open(&self.disk_path)
            .and_then(|mut file| {
                file.seek(place)?;
                file.read_exact(target)
            })
            .map_err(|error| {
                let (file, size) = (path_text(&self.disk_path), target.len());
                let message = format!("'{file}': reading {size} bytes failed: {error}");
                Error::new(ErrorCode::IoFailed, message)
            })
    }
}

impl Mount {
    fn find(&self, inside: &str) -> Option<FileLocation> {
        if self.cooked_only && !inside.starts_with(COOKED_FOLDER) {
            return None;
        }
        let Some(pak) = &self.pak else {
            return FileLocation::on_disk(self.root.join(inside));
        };
        let entry = pak.get(&format!("{}://{inside}", self.alias))?;
        Some(FileLocation {
            disk_path: self.root.clone(),
            offset_bytes: entry.offset_bytes,
            size_bytes: entry.size_bytes,
            written: None,
            in_pak: true,
        })
    }
}

/// A file that stays readable, as it was, whatever happens to its path.
pub struct OpenFile {
    file: Mutex<File>,
    offset_bytes: u64,
}

impl OpenFile {
    pub fn read_at(&self, offset_bytes: u64, size_bytes: usize) -> Result<Vec<u8>> {
        let mut bytes = vec![0; size_bytes];
        let mut file = self.file.lock().unwrap_or_else(PoisonError::into_inner);
        file.seek(SeekFrom::Start(self.offset_bytes + offset_bytes))
            .and_then(|_| file.read_exact(&mut bytes))
            .map_err(|error| {
                let message =
                    format!("reading {size_bytes} bytes at {offset_bytes} failed: {error}");
                Error::new(ErrorCode::IoFailed, message)
            })?;
        Ok(bytes)
    }
}

enum ParsedPath {
    Mounted { alias: String, inside: String },
    OnDisk(PathBuf),
    Refused,
}

/// With `/` only, and never more than two of them at the start.
fn normalize_slashes(path: &str) -> String {
    let path = path.replace('\\', "/");
    let extra = path.len() - path.trim_start_matches('/').len();
    path[extra.saturating_sub(2)..].to_owned()
}

fn stays_below_mount(inside: &str) -> bool {
    // A ':' would name a Windows drive or a second stream of a file.
    !inside.is_empty()
        && !inside.contains(':')
        && !inside.starts_with('/')
        && !inside.split('/').any(|part| part == "..")
}

fn mounted_or_refused(alias: &str, inside: &str) -> ParsedPath {
    if alias.is_empty() || !stays_below_mount(inside) {
        return ParsedPath::Refused;
    }
    ParsedPath::Mounted {
        alias: alias.to_owned(),
        inside: inside.to_owned(),
    }
}

fn is_content_root(alias: &str) -> bool {
    alias == "engine" || alias == "game"
}

/// The folder where programs keep the person's data, with a folder of the program's own.
pub fn user_data_folder(program: &str) -> Option<PathBuf> {
    let folder_in = |variable: &str| {
        std::env::var_os(variable)
            .filter(|value| !value.is_empty())
            .map(PathBuf::from)
    };
    let base = if cfg!(windows) {
        folder_in("LOCALAPPDATA")
    } else {
        folder_in("XDG_DATA_HOME").or_else(|| Some(folder_in("HOME")?.join(".local/share")))
    };
    Some(base?.join(program))
}

/// `user_data_folder`, or one beside the program where the system names none.
fn person_folder(program: &str, executable_folder: &Path) -> PathBuf {
    user_data_folder(program).unwrap_or_else(|| executable_folder.join(program))
}

/// For the reports of one kind, such as "logs", that a program leaves about its runs: in the scratch folder of a
/// checkout, else beside the saves of `program`.
pub fn report_folder(program: &str, kind: &str, executable_folder: &Path) -> PathBuf {
    let is_checkout = |folder: &&Path| {
        ["Cargo.toml", "engine/content"]
            .iter()
            .all(|name| folder.join(name).exists())
    };
    match executable_folder.ancestors().find(is_checkout) {
        Some(checkout) => checkout.join("scratch").join(kind),
        None => person_folder(program, executable_folder).join(kind),
    }
}

/// The programs of the AI agents that the Editor downloads, one copy for every engine of this person. The launcher
/// deletes it with the engine.
pub fn ai_agents_folder() -> Option<PathBuf> {
    Some(user_data_folder("plana")?.join("ai_agents"))
}

/// Each file on the disk that was written or deleted, with the number of its newest write.
#[derive(Default)]
struct Writes {
    count: u64,
    files: BTreeMap<PathBuf, u64>,
}

/// Starts empty; `FileSystem::open` mounts what the engine and its game need.
#[derive(Default)]
pub struct FileSystem {
    refuses_disk_paths: bool,
    executable_folder: PathBuf,
    /// The highest priority first.
    mounts: Vec<Mount>,
    read_count: AtomicU64,
    writes: Mutex<Writes>,
    reported_bare_paths: Mutex<HashSet<String>>,
}

impl FileSystem {
    pub fn open(config: &FileSystemConfig) -> Self {
        let executable_folder = &config.executable_folder;
        let mut files = Self {
            refuses_disk_paths: !config.allows_disk_paths,
            executable_folder: executable_folder.clone(),
            ..Self::default()
        };
        files.mount_content_of(
            executable_folder,
            "content",
            priority::BESIDE_EXECUTABLE,
            config,
        );
        files.mount_folder(
            "shader",
            &executable_folder.join("shaders"),
            priority::BESIDE_EXECUTABLE,
            Access::ReadOnly,
        );
        files.mount_packages();
        let repository = files.mount_source_folders(config);

        let chosen = priority::CHOSEN_BY_CONFIG;
        if let Some(content) = &config.content_root {
            files.mount_folder("engine", content, chosen, Access::ReadWrite);
            files.mount_folder("cooked", &content.join("cooked"), chosen, Access::ReadWrite);
        }
        let outside = config.game_folder.as_ref();
        let outside = outside.map(|folder| folder.join("content"));
        if let Some(content) = config.game_content_root.as_ref().or(outside.as_ref()) {
            files.mount_folder("game", content, chosen, Access::ReadWrite);
        }
        files.hide_replaced_content();
        let repository = repository.as_deref();
        files.mount_folder(
            "capture",
            &capture_folder(config, repository),
            chosen,
            Access::ReadWrite,
        );
        files.mount_folder(
            "save",
            &save_folder(config, repository),
            chosen,
            Access::ReadWrite,
        );
        files
    }

    pub fn mount_folder(&mut self, alias: &str, folder: &Path, priority: i32, access: Access) {
        let root = real_path(folder);
        if let Some(mount) = self
            .mounts
            .iter_mut()
            .find(|mount| mount.alias == alias && mount.root == root)
        {
            mount.priority = mount.priority.max(priority);
            mount.writable |= access == Access::ReadWrite;
            mount.cooked_only = false;
        } else {
            self.mounts.push(Mount {
                alias: alias.to_owned(),
                root,
                priority,
                writable: access == Access::ReadWrite,
                pak: None,
                cooked_only: false,
            });
        }
        self.sort_mounts();
    }

    pub fn mount_pak(&mut self, pak: &Path, priority: i32) -> Result<()> {
        let index = Arc::new(read_pak_index(pak)?);
        let aliases: BTreeSet<_> = index
            .keys()
            .filter_map(|path| Some(path.split_once("://")?.0))
            .collect();
        self.mounts.extend(aliases.into_iter().map(|alias| Mount {
            alias: alias.to_owned(),
            root: pak.to_owned(),
            priority,
            writable: false,
            pak: Some(index.clone()),
            cooked_only: false,
        }));
        self.sort_mounts();
        Ok(())
    }

    fn sort_mounts(&mut self) {
        self.mounts
            .sort_by_key(|mount| std::cmp::Reverse(mount.priority));
    }

    fn mount_content_of(
        &mut self,
        root: &Path,
        engine_content: &str,
        priority: i32,
        config: &FileSystemConfig,
    ) {
        let content = root.join(engine_content);
        self.mount_folder("engine", &content, priority, Access::ReadWrite);
        let game = root.join("samples").join(&config.game_name).join("content");
        if !config.game_name.is_empty() && game.is_dir() {
            self.mount_folder("game", &game, priority, Access::ReadWrite);
        }
        self.mount_folder(
            "cooked",
            &content.join("cooked"),
            priority,
            Access::ReadWrite,
        );
    }

    fn mount_packages(&mut self) {
        let folder = self.executable_folder.join(PACKAGE_DATA_FOLDER_NAME);
        let Ok(entries) = std::fs::read_dir(folder) else {
            return;
        };
        let mut paks: Vec<_> = entries.flatten().map(|entry| entry.path()).collect();
        paks.retain(|path| path.extension().is_some_and(|extension| extension == "pak"));
        paks.sort();
        for pak in paks {
            if let Err(error) = self.mount_pak(&pak, priority::PACKAGE) {
                log::error!("{error}");
            }
        }
    }

    /// Mounts what the folders above the executable hold and returns the repository when the game runs from one.
    fn mount_source_folders(&mut self, config: &FileSystemConfig) -> Option<PathBuf> {
        const SEARCHED_LEVELS: usize = 4;
        let mut repository = None;
        for folder in config.executable_folder.ancestors().take(SEARCHED_LEVELS) {
            let is_repository = folder.join("Cargo.toml").exists();
            let priority = if is_repository {
                priority::SOURCE_TREE
            } else {
                priority::EXECUTABLE_PARENTS
            };
            let content = if is_repository {
                "engine/content"
            } else {
                "content"
            };
            if folder.join(content).exists() {
                self.mount_content_of(folder, content, priority, config);
                if is_repository && repository.is_none() {
                    repository = Some(folder.to_owned());
                }
            }
            let shaders = folder.join("engine/render/shaders");
            if shaders.exists() {
                self.mount_folder("shader", &shaders, priority, Access::ReadOnly);
            }
        }
        repository
    }

    /// A content folder that stands in for another hides its files. Its cooked files stay: only a build makes them.
    fn hide_replaced_content(&mut self) {
        let replaces = |source: &Mount, replaced: &Mount| {
            source.alias == replaced.alias
                && match source.priority {
                    priority::CHOSEN_BY_CONFIG => replaced.priority != priority::CHOSEN_BY_CONFIG,
                    priority::SOURCE_TREE => {
                        replaced.priority == priority::BESIDE_EXECUTABLE && replaced.pak.is_none()
                    }
                    _ => false,
                }
        };
        let hidden: Vec<_> = self
            .mounts
            .iter()
            .map(|mount| {
                is_content_root(&mount.alias)
                    && self.mounts.iter().any(|source| replaces(source, mount))
            })
            .collect();
        for (mount, cooked_only) in self.mounts.iter_mut().zip(hidden) {
            mount.cooked_only = cooked_only;
        }
    }

    /// `alias://a/b`, `alias/a/b` and `/alias/a/b` name a mount; content roots are named only by `engine://` and
    /// `game://`. Everything else is a path of the operating system.
    fn parse(&self, path: &str) -> ParsedPath {
        let clean = normalize_slashes(path);
        if let Some((alias, inside)) = clean.split_once("://") {
            return mounted_or_refused(alias, inside.trim_start_matches('/'));
        }
        let names = clean.strip_prefix('/');
        if let Some((alias, inside)) = names.unwrap_or(&clean).split_once('/')
            && self.mounts.iter().any(|mount| mount.alias == alias)
        {
            if !is_content_root(alias) {
                return mounted_or_refused(alias, inside);
            }
            if names.is_some() {
                return ParsedPath::Refused;
            }
        }
        if path.is_empty() {
            ParsedPath::Refused
        } else {
            ParsedPath::OnDisk(path.into())
        }
    }

    fn is_bare_relative_path(&self, path: &str) -> bool {
        matches!(self.parse(path), ParsedPath::OnDisk(path) if !path.has_root())
    }

    fn locate(&self, path: &str, allows_disk_paths: bool) -> Option<FileLocation> {
        match self.parse(path) {
            ParsedPath::Mounted { alias, inside } => {
                let mut mounts = self.mounts.iter().filter(|mount| mount.alias == alias);
                mounts.find_map(|mount| mount.find(&inside))
            }
            ParsedPath::OnDisk(path) if allows_disk_paths => FileLocation::on_disk(path),
            ParsedPath::OnDisk(_) | ParsedPath::Refused => None,
        }
    }

    fn locate_for_read(&self, path: &str) -> Result<FileLocation> {
        self.locate(path, !self.refuses_disk_paths).ok_or_else(|| {
            let is_new = || {
                let mut reported = self.reported_bare_paths.lock().unwrap_or_else(PoisonError::into_inner);
                reported.insert(path.to_owned())
            };
            if self.is_bare_relative_path(path) && is_new() {
                log::error!(
                    "'{path}' has no 'engine://' or 'game://' prefix; content paths must name their root (e.g. \
                     'engine://{path}')"
                );
            }
            Error::not_found( format!("'{path}': file not found"))
        })
    }

    fn path_for_writing(&self, path: &str, allows_disk_paths: bool) -> Option<PathBuf> {
        match self.parse(path) {
            ParsedPath::Mounted { alias, inside } => {
                let mut mounts = self.mounts.iter();
                let target = mounts.find(|mount| mount.alias == alias && mount.writable)?;
                Some(target.root.join(inside))
            }
            ParsedPath::OnDisk(path) if allows_disk_paths && path.has_root() => Some(path),
            ParsedPath::OnDisk(_) | ParsedPath::Refused => None,
        }
    }

    /// The file's place on the disk. A file inside a `.pak` has none, so it is not found.
    pub fn find_loose_file(&self, path: &str) -> Option<PathBuf> {
        let location = self.locate(path, !self.refuses_disk_paths)?;
        (!location.in_pak).then_some(location.disk_path)
    }
    /// As `find_loose_file`, but only for a content path.
    pub fn find_mounted_loose_file(&self, path: &str) -> Option<PathBuf> {
        let location = self.locate(path, false)?;
        (!location.in_pak).then_some(location.disk_path)
    }

    /// The content path of a file named by its place on the disk: `game://scenes/arena.scene.json`. `None` when the
    /// file is in no mounted folder. A path from outside (a dialog, a drop, a tool) is turned here before anything else
    /// sees it.
    pub fn find_content_path(&self, file: &Path) -> Option<String> {
        if !file.is_absolute() {
            return None;
        }
        // Mounts keep the real name of their folder.
        let file = real_path(file);
        let mut folders = self
            .mounts
            .iter()
            .filter(|mount| mount.pak.is_none() && !mount.cooked_only);
        folders.find_map(|mount| {
            let inside = file.strip_prefix(&mount.root).ok()?;
            Some(format!("{}://{}", mount.alias, path_text(inside)))
        })
    }

    /// The folder on the disk that content is written to: `<game>/content` for "game". A package has none.
    pub fn find_mounted_folder(&self, alias: &str) -> Option<&Path> {
        let mut mounts = self.mounts.iter();
        let mount = mounts.find(|mount| mount.alias == alias && mount.writable)?;
        Some(&mount.root)
    }

    /// Where `write_bytes` would put the file.
    pub fn resolve_write_path(&self, path: &str) -> Option<PathBuf> {
        self.path_for_writing(path, !self.refuses_disk_paths)
    }
    pub fn resolve_mounted_write_path(&self, path: &str) -> Option<PathBuf> {
        self.path_for_writing(path, false)
    }

    pub fn exists(&self, path: &str) -> bool {
        self.find_file_size_bytes(path).is_some()
    }
    pub fn find_file_size_bytes(&self, path: &str) -> Option<u64> {
        Some(self.locate(path, !self.refuses_disk_paths)?.size_bytes)
    }
    pub fn find_write_time(&self, path: &str) -> Option<SystemTime> {
        let location = self.locate(path, !self.refuses_disk_paths)?;
        std::fs::metadata(location.disk_path).ok()?.modified().ok()
    }

    /// The paths in a folder that end in `suffix`, sorted.
    pub fn list_files(&self, folder: &str, suffix: &str, recursive: bool) -> Vec<String> {
        let found = self.find_files(folder, suffix, recursive, |_| (), |_| ());
        found.into_keys().collect()
    }

    /// Of a file that more than one mount has, the one that is read.
    fn find_files<T>(
        &self,
        folder: &str,
        suffix: &str,
        recursive: bool,
        in_pak: impl Fn(&PakEntry) -> T,
        on_disk: impl Fn(DirEntry) -> T,
    ) -> BTreeMap<String, T> {
        let mut found = BTreeMap::new();
        if folder.is_empty() {
            return found;
        }
        let folder = normalize_slashes(folder);
        let Some((alias, inside)) = folder
            .split_once("://")
            .filter(|(alias, _)| !alias.is_empty())
        else {
            return self.find_files_on_disk(&folder, suffix, recursive, on_disk);
        };
        let inside = inside.trim_matches('/');
        if !inside.is_empty() && !stays_below_mount(inside) {
            return found;
        }
        let slash = if inside.is_empty() { "" } else { "/" };
        let prefix = format!("{alias}://{inside}{slash}");
        let cooked = format!("{alias}://{COOKED_FOLDER}");
        for mount in self.mounts.iter().filter(|mount| mount.alias == alias) {
            let is_wanted = |path: &str| {
                path.ends_with(suffix) && (!mount.cooked_only || path.starts_with(&cooked))
            };
            if let Some(pak) = &mount.pak {
                pak.range(prefix.clone()..)
                    .take_while(|(path, _)| path.starts_with(&prefix))
                    .filter(|(path, _)| recursive || !path[prefix.len()..].contains('/'))
                    .filter(|(path, _)| is_wanted(path))
                    .for_each(|(path, entry)| {
                        found.entry(path.clone()).or_insert_with(|| in_pak(entry));
                    });
            } else {
                let folder = mount.root.join(inside);
                list_loose_files(&folder, &prefix, recursive, &mut |path, entry| {
                    if is_wanted(&path) {
                        found.entry(path).or_insert_with(|| on_disk(entry));
                    }
                });
            }
        }
        found
    }

    fn find_files_on_disk<T>(
        &self,
        folder: &str,
        suffix: &str,
        recursive: bool,
        on_disk: impl Fn(DirEntry) -> T,
    ) -> BTreeMap<String, T> {
        let mut found = BTreeMap::new();
        if self.refuses_disk_paths || !Path::new(folder).has_root() {
            log::error!(
                "list_files('{folder}') needs an 'alias://' prefix such as 'engine://' or 'game://'"
            );
            return found;
        }
        let prefix = format!("{}/", folder.trim_end_matches('/'));
        list_loose_files(Path::new(folder), &prefix, recursive, &mut |path, entry| {
            if path.ends_with(suffix) {
                found.insert(path, on_disk(entry));
            }
        });
        found
    }

    pub fn read_bytes(&self, path: &str) -> Result<Vec<u8>> {
        self.read_first_bytes(path, usize::MAX)
    }

    fn read_first_bytes(&self, path: &str, most_bytes: usize) -> Result<Vec<u8>> {
        let location = self.locate_for_read(path)?;
        let mut bytes = vec![0; most_bytes.min(location.size_bytes as usize)];
        location.read(&mut bytes)?;
        self.read_count.fetch_add(1, Ordering::Relaxed);
        Ok(bytes)
    }

    pub fn open_file(&self, path: &str) -> Result<OpenFile> {
        let location = self.locate_for_read(path)?;
        let file = File::open(&location.disk_path).map_err(|error| {
            let message = format!("'{path}' does not open: {error}");
            Error::new(ErrorCode::IoFailed, message)
        })?;
        Ok(OpenFile {
            file: Mutex::new(file),
            offset_bytes: location.offset_bytes,
        })
    }

    /// Another number once the file is written or gone. Does not read it.
    pub fn stamp_file(&self, path: &str) -> u64 {
        let place = self.locate(path, false);
        let place = place.map(|it| (it.offset_bytes, it.size_bytes, it.written));
        hash_string64(&format!("{path} {place:?}"))
    }

    /// Another number once one of the files in the folder that end in `suffix` is written, added or gone. Windows tells
    /// size and time of all with the list of the folder; to ask for each file opens it, which takes seconds for a large
    /// level.
    pub fn stamp_folder(&self, folder: &str, suffix: &str) -> u64 {
        enum Found {
            InPak(u64, u64),
            OnDisk(DirEntry),
        }
        let in_pak = |entry: &PakEntry| Found::InPak(entry.offset_bytes, entry.size_bytes);
        let files = self.find_files(folder, suffix, true, in_pak, Found::OnDisk);
        let files: Vec<_> = files.into_iter().collect();
        let stamp = |(path, found): &(String, Found)| match found {
            Found::InPak(offset_bytes, size_bytes) => {
                hash_string64(&format!("{path} {offset_bytes} {size_bytes}"))
            }
            Found::OnDisk(entry) => {
                let is_link = entry.file_type().is_ok_and(|kind| kind.is_symlink());
                let metadata = if is_link {
                    std::fs::metadata(entry.path())
                } else {
                    entry.metadata()
                };
                let place = metadata.ok().map(|it| (it.len(), it.modified().ok()));
                hash_string64(&format!("{path} {place:?}"))
            }
        };
        let stamps: Vec<_> = files.par_iter().map(stamp).collect();
        stamps
            .into_iter()
            .fold(0, |all, stamp| mix_bits(all ^ stamp))
    }

    pub fn write_bytes(&self, path: &str, bytes: &[u8]) -> Result<()> {
        let target = self.resolve_write_path(path).ok_or_else(|| {
            let message = if self.is_bare_relative_path(path) {
                format!(
                    "'{path}' names no mount; write to a mounted root such as 'engine://{path}', never the working \
                     directory"
                )
            } else {
                no_writable_location(path)
            };
            Error::refused( message)
        })?;
        write_file_atomic(&target, bytes)
            .context(format!("atomic write failed for '{}'", path_text(&target)))?;
        self.note_write(target);
        Ok(())
    }
    fn note_write(&self, file: PathBuf) {
        let mut writes = self.writes.lock().unwrap_or_else(PoisonError::into_inner);
        writes.count += 1;
        let number = writes.count;
        writes.files.insert(file, number);
    }

    pub fn remove_file(&self, path: &str) -> Result<()> {
        let target = self
            .resolve_write_path(path)
            .ok_or_else(|| Error::refused(no_writable_location(path)))?;
        if !target.is_file() {
            return Err(Error::not_found(format!("'{path}': file not found")));
        }
        std::fs::remove_file(&target).map_err(|error| {
            let message = format!("'{}' was not deleted: {error}", path_text(&target));
            Error::new(ErrorCode::IoFailed, message)
        })?;
        self.note_write(target);
        Ok(())
    }

    pub fn write_count(&self) -> u64 {
        self.writes
            .lock()
            .unwrap_or_else(PoisonError::into_inner)
            .count
    }
    /// The files on the disk written or deleted since `write_count` gave that number.
    pub fn list_files_written_since(&self, write_count: u64) -> Vec<PathBuf> {
        let writes = self.writes.lock().unwrap_or_else(PoisonError::into_inner);
        let newer = writes
            .files
            .iter()
            .filter(|(_, number)| **number > write_count);
        newer.map(|(file, _)| file.clone()).collect()
    }

    pub fn inspect(&self) -> Json {
        let mounts: Vec<_> = self
            .mounts
            .iter()
            .map(|mount| {
                json_object! {
                    "alias": mount.alias.as_str(),
                    "physical_root": path_text(&mount.root),
                    "priority": mount.priority,
                    "writable": mount.writable,
                    "cooked_only": mount.cooked_only,
                    "pak": mount.pak.is_some(),
                }
            })
            .collect();
        json_object! {
            "executable_dir": path_text(&self.executable_folder),
            "read_count": self.read_count.load(Ordering::Relaxed),
            "write_count": self.write_count(),
            "mounts": Json::from(mounts),
        }
    }
}

impl Files for FileSystem {
    fn read(&self, path: &str) -> Result<Vec<u8>> {
        self.read_bytes(path)
    }
    fn read_all(&self, paths: &[String]) -> Vec<Result<Vec<u8>>> {
        paths.par_iter().map(|path| self.read_bytes(path)).collect()
    }
    fn read_start(&self, path: &str, most_bytes: usize) -> Result<Vec<u8>> {
        self.read_first_bytes(path, most_bytes)
    }
    fn write(&self, path: &str, text: &str) -> Result<()> {
        self.write_bytes(path, text.as_bytes())
    }
    fn remove(&self, path: &str) -> Result<()> {
        self.remove_file(path)
    }
    fn list(&self, folder: &str, suffix: &str) -> Vec<String> {
        self.list_files(folder, suffix, true)
    }
    fn exists(&self, path: &str) -> bool {
        Self::exists(self, path)
    }
}

fn no_writable_location(path: &str) -> String {
    format!("'{path}' resolves to no writable location")
}

fn capture_folder(config: &FileSystemConfig, repository: Option<&Path>) -> PathBuf {
    match (&config.capture_folder, repository) {
        (Some(chosen), _) => chosen.clone(),
        (None, Some(repository)) => repository.join("scratch/captures"),
        (None, None) => config.executable_folder.join("captures"),
    }
}

fn save_folder(config: &FileSystemConfig, repository: Option<&Path>) -> PathBuf {
    if let Some(chosen) = &config.save_folder {
        return chosen.clone();
    }
    let game = if config.game_name.is_empty() {
        "plana"
    } else {
        &config.game_name
    };
    if let Some(repository) = repository {
        return repository.join("scratch/saves").join(game);
    }
    person_folder(game, &config.executable_folder).join("saves")
}

fn list_loose_files(
    folder: &Path,
    prefix: &str,
    recursive: bool,
    keep: &mut impl FnMut(String, DirEntry),
) {
    let entries = match std::fs::read_dir(folder) {
        Ok(entries) => entries,
        Err(error) => {
            if folder.is_dir() && error.kind() != std::io::ErrorKind::PermissionDenied {
                log::warn!("list_files('{prefix}') stopped early: {error}");
            }
            return;
        }
    };
    for entry in entries.flatten() {
        let name = entry.file_name().to_string_lossy().into_owned();
        let Ok(kind) = entry.file_type() else {
            continue;
        };
        // A link to nothing is only left out.
        if kind.is_file() || kind.is_symlink() && entry.path().is_file() {
            keep(format!("{prefix}{name}"), entry);
        } else if recursive && kind.is_dir() {
            list_loose_files(&entry.path(), &format!("{prefix}{name}/"), recursive, keep);
        }
    }
}
