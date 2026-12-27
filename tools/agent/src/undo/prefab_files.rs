use std::path::{Path, PathBuf};

use plana_core::asset_path::PrefabPath;
use plana_core::error::{Error, ErrorCode, Result};
use plana_platform::file_system::FileSystem;
use plana_platform::files::Files;
use plana_runtime::runtime::Runtime;

/// The bytes of a file; `None` where there was no file.
type Content = Result<Option<Vec<u8>>>;

/// A prefab file that a step wrote. It cannot be put back when it could not be read then.
#[derive(Clone)]
pub(super) struct PrefabFileEdit {
    before: Content,
    after: Content,
    /// The folders the write had to make, the deepest first.
    new_folders: Vec<PathBuf>,
}

/// The folders a write of the file would have to make, the deepest first.
pub(crate) fn list_missing_folders(file: &Path) -> Vec<PathBuf> {
    let folders = file.ancestors().skip(1);
    folders
        .take_while(|folder| !folder.as_os_str().is_empty() && !folder.exists())
        .map(Path::to_owned)
        .collect()
}

fn read_content(files: &FileSystem, path: &str) -> Content {
    let Some(on_disk) = files.resolve_mounted_write_path(path) else {
        return Ok(None);
    };
    match std::fs::read(&on_disk) {
        Ok(bytes) => Ok(Some(bytes)),
        Err(error) if error.kind() == std::io::ErrorKind::NotFound => Ok(None),
        Err(error) => {
            let message = format!("'{}' cannot be read: {error}", on_disk.display());
            Err(Error::new(ErrorCode::IoFailed, message))
        }
    }
}

fn refused(message: &str) -> Error {
    Error::new(ErrorCode::Refused, message)
}

impl PrefabFileEdit {
    /// Made before the file is written.
    pub fn before_write(files: &FileSystem, path: &str) -> Self {
        let on_disk = files.resolve_mounted_write_path(path);
        Self {
            before: read_content(files, path),
            after: Ok(None),
            new_folders: on_disk.map_or_else(Vec::new, |file| list_missing_folders(&file)),
        }
    }
    /// Made after a file was written that did not exist before.
    pub fn of_new_file(files: &FileSystem, path: &str, new_folders: Vec<PathBuf>) -> Self {
        Self {
            before: Ok(None),
            after: read_content(files, path),
            new_folders,
        }
    }
    pub fn note_written(&mut self, files: &FileSystem, path: &str) {
        self.after = read_content(files, path);
    }

    pub fn is_new_file(&self) -> bool {
        self.before == Ok(None)
    }

    pub fn restore(&self, runtime: &mut Runtime, path: &str, saved_since: bool) -> Result<()> {
        let files = runtime.files();
        let before = self.before.clone()?;
        if read_content(files, path)? != self.after.clone()? {
            return Err(refused("it was changed since, so it stays as it is"));
        }
        if before.is_none() && saved_since {
            return Err(refused("it stays, because a scene saved since may use it"));
        }
        match &before {
            Some(bytes) => files.write_bytes(path, bytes)?,
            None if files.find_mounted_loose_file(path).is_some() => files.remove_file(path)?,
            None => {}
        }
        for folder in &self.new_folders {
            // Fails, as it should, when something else is in the folder by now.
            let _ = std::fs::remove_dir(folder);
        }
        let prefab = PrefabPath::from_text(path);
        if before.is_none() {
            runtime.world.prefabs.forget(&prefab);
            return Ok(());
        }
        let file = files.read_json(path)?;
        runtime.reload_prefab(&prefab, &file).map(|_| ())
    }
}
