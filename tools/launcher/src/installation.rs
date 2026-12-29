//! What is on this PC: unpacking the packs of a release over it, and taking them away.

use std::collections::{BTreeSet, HashMap};
use std::fs::OpenOptions;
use std::path::{Path, PathBuf};
use std::sync::atomic::AtomicBool;

use plana_core::error::{Error, ErrorCode, Result, ResultContext as _};
use plana_platform::disk::{
    local_time_stamp_for_file_name, path_text, read_file, write_file_atomic,
};
use plana_platform::download::{sha256_hex_of_file, unpack_archive};

use crate::manifest::{ReleaseAsset, ReleaseFile, ReleaseManifest, ReleasePack, ReleaseProduct};
use crate::session::LAUNCHER_FILE_NAME;

pub type ProductNames = BTreeSet<String>;

/// The folders of one installed engine:
/// - `engine/`: the unpacked packs
/// - `kept_changes/`: files the user had changed and an update replaced, by time
/// - `downloads/`: archives being downloaded
/// - `installed.json`: what is unpacked (`ReleaseManifest`)
#[derive(Clone, Debug)]
pub struct Installation {
    root: PathBuf,
    /// What the Editor downloads for its AI chat, outside of `root`.
    ai_agents_folder: Option<PathBuf>,
}

impl Installation {
    pub fn new(root: PathBuf, ai_agents_folder: Option<PathBuf>) -> Self {
        Self {
            root,
            ai_agents_folder,
        }
    }

    pub fn root(&self) -> &Path {
        &self.root
    }
    pub fn engine_folder(&self) -> PathBuf {
        self.root.join("engine")
    }
    pub fn download_folder(&self) -> PathBuf {
        self.root.join("downloads")
    }
    pub fn kept_changes_folder(&self) -> PathBuf {
        self.root.join("kept_changes")
    }
    fn list_file(&self) -> PathBuf {
        self.root.join("installed.json")
    }

    /// Whether the folder has nothing but what an installation puts there, so that no file of the user mixes with it.
    pub fn is_folder_ours(&self) -> bool {
        let ours = ["engine", "kept_changes", "downloads", "installed.json"];
        std::fs::read_dir(&self.root).map_or(true, |entries| {
            entries.flatten().all(|entry| {
                let name = entry.file_name();
                ours.iter().any(|&known| name == known)
                    || name.to_string_lossy().starts_with(LAUNCHER_FILE_NAME)
            })
        })
    }

    /// `None` when nothing is installed here.
    pub fn read_installed(&self) -> Result<Option<ReleaseManifest>> {
        let list = self.list_file();
        if !list.exists() {
            return Ok(None);
        }
        let installed = ReleaseManifest::parse(&read_file(&list)?).context("installed.json")?;
        Ok(Some(installed))
    }

    fn write_installed(&self, installed: &ReleaseManifest) -> Result<()> {
        write_file_atomic(&self.list_file(), installed.to_text().as_bytes())
    }

    /// Unpacks what is missing of a pack of `latest` over the installed files and records the pack. `archives`: where
    /// each of `missing.archives()` lies. Safe to repeat after a crash or a stop.
    /// Returns how many files the user had changed; they are in `kept_changes_folder()`.
    pub fn install_pack(
        &self,
        latest: &ReleaseManifest,
        missing: &MissingPack,
        archives: &[PathBuf],
        stop: &AtomicBool,
    ) -> Result<u32> {
        let mut installed = self.read_installed()?.unwrap_or_else(|| ReleaseManifest {
            version: None,
            packs: Vec::new(),
            ..latest.clone()
        });
        let pack = missing.pack;
        let staging = self.download_folder().join("unpacked");
        let mut replacement = Replacement::new(self);
        // Of every pack: a file may have moved here from another one.
        let old_hashes: HashMap<_, _> = files_of(&installed.packs).collect();
        for (asset, archive) in missing.archives().into_iter().zip(archives) {
            unpack_archive(archive, &staging, stop)?;
            let files = missing.files.iter();
            for file in files.filter(|file| pack.archive_of(file) == asset) {
                // The new hash is known too: an update that stopped halfway already moved some new files in.
                let old_hash = old_hashes.get(file.path.as_str()).copied();
                replacement.keep_if_changed(&file.path, &[Some(&file.sha256), old_hash])?;
                let target = replacement.engine_folder.join(&file.path);
                move_file(&staging.join(&file.path), &target)?;
            }
        }
        let place = installed.packs.iter().position(|old| old.name == pack.name);
        let old = place.map(|place| installed.packs.remove(place));
        installed.packs.push(pack.clone());
        // A file that moves to a pack still to be installed goes too: that pack brings it.
        replacement.remove_old_files(old.as_slice(), &installed.packs)?;
        self.write_installed(&installed)?;
        _ = std::fs::remove_dir_all(staging);
        Ok(replacement.kept_count)
    }

    /// Call after every pack of `release` that `products` need is installed: deletes the other packs and records its
    /// version. Returns how many files the user had changed, like `install_pack`.
    pub fn finish_update(&self, release: &ReleaseManifest, products: &ProductNames) -> Result<u32> {
        let installed = self.read_installed()?;
        let mut needed = release.clone();
        needed
            .packs
            .retain(|pack| is_pack_needed(release, &pack.name, products));
        let mut dropped = installed.map(|old| old.packs).unwrap_or_default();
        dropped.retain(|pack| needed.find_pack(&pack.name).is_none());
        let mut replacement = Replacement::new(self);
        replacement.remove_old_files(&dropped, &needed.packs)?;
        self.write_installed(&needed)?;
        _ = std::fs::remove_dir_all(self.download_folder());
        Ok(replacement.kept_count)
    }

    /// Makes the next update bring every missing or changed file again. Returns their count.
    pub fn mark_damaged_files(&self) -> Result<usize> {
        let Some(mut installed) = self.read_installed()? else {
            return Ok(0);
        };
        let engine_folder = self.engine_folder();
        let mut damaged_count = 0;
        for file in installed.packs.iter_mut().flat_map(|pack| &mut pack.files) {
            let hash = sha256_hex_of_file(&engine_folder.join(&file.path));
            if hash.map_or(true, |hash| hash != file.sha256) {
                // The hash of no file, so this one counts as missing.
                file.sha256 = "0".repeat(64);
                damaged_count += 1;
            }
        }
        if damaged_count > 0 {
            self.write_installed(&installed)?;
        }
        Ok(damaged_count)
    }

    /// Deletes what the launcher installed and the AI programs the Editor downloaded. Files the user added or changed
    /// stay. Returns how many changed files stay.
    pub fn remove_installed_files(&self) -> Result<u32> {
        let mut replacement = Replacement::new(self);
        if let Some(installed) = self.read_installed()? {
            replacement.remove_old_files(&installed.packs, &[])?;
        }
        let engine_folder = self.engine_folder();
        let made_beside = [
            self.download_folder(),
            engine_folder.join("shader_cache"),
            // Where the C++ engine kept the AI programs.
            engine_folder.join("ai_agents"),
        ];
        for folder in made_beside.iter().chain(&self.ai_agents_folder) {
            _ = std::fs::remove_dir_all(folder);
        }
        remove_file(&self.list_file())?;
        remove_empty_folders(&engine_folder, &self.root);
        Ok(replacement.kept_count)
    }

    /// The system does not replace the file of a running program.
    pub fn is_any_product_running(&self, installed: &ReleaseManifest) -> bool {
        installed.products.iter().any(|product| {
            let executable = self.engine_folder().join(&product.executable);
            // Nor does it open that file for writing.
            let opened = OpenOptions::new().read(true).write(true).open(&executable);
            opened.is_err() && executable.exists()
        })
    }
}

/// Of the files of `packs`: path and hash.
fn files_of<'a>(
    packs: impl IntoIterator<Item = &'a ReleasePack>,
) -> impl Iterator<Item = (&'a str, &'a str)> {
    let files = packs.into_iter().flat_map(|pack| &pack.files);
    files.map(|file| (file.path.as_str(), file.sha256.as_str()))
}

/// Takes old files out of the engine folder and keeps those the user changed.
struct Replacement {
    engine_folder: PathBuf,
    kept_folder: PathBuf,
    kept_count: u32,
}

impl Replacement {
    fn new(installation: &Installation) -> Self {
        let time = local_time_stamp_for_file_name();
        Self {
            engine_folder: installation.engine_folder(),
            kept_folder: installation.kept_changes_folder().join(time),
            kept_count: 0,
        }
    }

    /// `untouched`: the hashes the file has when nobody changed it.
    fn keep_if_changed(&mut self, path: &str, untouched: &[Option<&str>]) -> Result<()> {
        let file = self.engine_folder.join(path);
        if file.is_file() && !untouched.contains(&Some(&sha256_hex_of_file(&file)?)) {
            move_file(&file, &self.kept_folder.join(path))?;
            self.kept_count += 1;
        }
        Ok(())
    }

    /// Deletes the files of `packs` that `still_used` does not name.
    fn remove_old_files(
        &mut self,
        packs: &[ReleasePack],
        still_used: &[ReleasePack],
    ) -> Result<()> {
        let still_used: BTreeSet<_> = files_of(still_used).map(|(path, _)| path).collect();
        for (path, hash) in files_of(packs).filter(|(path, _)| !still_used.contains(path)) {
            self.keep_if_changed(path, &[Some(hash)])?;
            let file = self.engine_folder.join(path);
            remove_file(&file)?;
            if let Some(folder) = file.parent() {
                remove_empty_folders(folder, &self.engine_folder);
            }
        }
        Ok(())
    }
}

pub(crate) fn move_file(from: &Path, to: &Path) -> Result<()> {
    let folder = to.parent().unwrap_or(to);
    let moved = std::fs::create_dir_all(folder).and_then(|()| std::fs::rename(from, to));
    moved.map_err(|error| {
        let message = format!("cannot write {}: {error}", path_text(to));
        Error::new(ErrorCode::IoFailed, message)
    })
}

fn remove_file(path: &Path) -> Result<()> {
    match std::fs::remove_file(path) {
        Err(error) if error.kind() != std::io::ErrorKind::NotFound => {
            let message = format!("cannot delete {}: {error}", path_text(path));
            Err(Error::new(ErrorCode::IoFailed, message))
        }
        _ => Ok(()),
    }
}

/// `folder` and those around it, up to `top`, which stays.
fn remove_empty_folders(folder: &Path, top: &Path) {
    let inside = folder.ancestors().take_while(|&folder| folder != top);
    for folder in inside {
        // Refuses a folder that is not empty.
        if std::fs::remove_dir(folder).is_err() {
            return;
        }
    }
}

fn is_pack_needed(release: &ReleaseManifest, pack: &str, products: &ProductNames) -> bool {
    let mut users = release
        .products
        .iter()
        .filter(|product| product.packs.iter().any(|name| name == pack))
        .peekable();
    users.peek().is_none() || users.any(|product| products.contains(&product.name))
}

/// `None` when a pack of the product is not here.
pub fn find_installed_product<'a>(
    installed: Option<&'a ReleaseManifest>,
    name: &str,
) -> Option<&'a ReleaseProduct> {
    let installed = installed?;
    let product = installed.find_product(name)?;
    let mut packs = product.packs.iter();
    packs
        .all(|pack| installed.find_pack(pack).is_some())
        .then_some(product)
}

/// The products of `latest` that an update brings: those that are installed now.
pub fn list_chosen_products(
    installed: Option<&ReleaseManifest>,
    latest: &ReleaseManifest,
) -> ProductNames {
    // Launchers from before products could be chosen installed all of them and recorded no packs of products.
    let has_everything = installed.is_some_and(|installed| {
        let mut products = installed.products.iter();
        products.all(|product| product.packs.is_empty())
    });
    let names = latest.products.iter().map(|product| &product.name);
    names
        .filter(|name| has_everything || find_installed_product(installed, name).is_some())
        .cloned()
        .collect()
}

/// A pack that is not here as its release has it.
pub struct MissingPack<'a> {
    pub pack: &'a ReleasePack,
    /// The new and changed ones. Empty when the pack only lost files.
    files: Vec<&'a ReleaseFile>,
}

impl<'a> MissingPack<'a> {
    /// What to download for `files`.
    pub fn archives(&self) -> Vec<&'a ReleaseAsset> {
        let pack = self.pack;
        let archives = pack.earlier_archives.iter().chain([&pack.archive]);
        let has_missing_file = |archive: &&ReleaseAsset| {
            let mut files = self.files.iter();
            files.any(|file| pack.archive_of(file) == *archive)
        };
        archives.filter(has_missing_file).collect()
    }
}

/// The packs of `latest` that `products` need and `installed` does not have.
pub fn list_missing_packs<'a>(
    installed: Option<&ReleaseManifest>,
    latest: &'a ReleaseManifest,
    products: &ProductNames,
) -> Vec<MissingPack<'a>> {
    let find_missing = |pack: &'a ReleasePack| {
        let present = installed.and_then(|installed| installed.find_pack(&pack.name));
        let present_files: HashMap<_, _> = files_of(present).collect();
        let is_missing = |file: &&ReleaseFile| {
            present_files.get(file.path.as_str()) != Some(&file.sha256.as_str())
        };
        let files: Vec<_> = pack.files.iter().filter(is_missing).collect();
        let is_complete = present.is_some_and(|present| present.files.len() == pack.files.len());
        (!files.is_empty() || !is_complete).then_some(MissingPack { pack, files })
    };
    let needed = latest.packs.iter();
    needed
        .filter(|pack| is_pack_needed(latest, &pack.name, products))
        .filter_map(find_missing)
        .collect()
}
