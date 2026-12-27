//! Packs folders into one .pak file: the files one after another, then their index.

use std::collections::{BTreeMap, BTreeSet};
use std::path::{Path, PathBuf};

use bytemuck::{Pod, Zeroable};

use crate::files::{path_text, read_file, write_file_atomic};
use crate::format::count_u32;
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result};

pub const PACKAGE_DATA_FOLDER: &str = "Data";
const VERSION: u32 = 1;

#[derive(Clone, Copy, Pod, Zeroable)]
#[repr(C)]
struct PakHeader {
    magic: [u8; 8],
    version: u32,
    file_count: u32,
    index_offset_bytes: u64,
}

#[derive(Clone, Copy, Pod, Zeroable)]
#[repr(C)]
#[allow(clippy::struct_field_names)]
struct PakIndexRecord {
    offset_bytes: u64,
    size_bytes: u64,
    path_bytes: u64,
}

#[derive(Clone, Debug, Default)]
pub struct PakSource {
    pub alias: &'static str,
    pub directory: PathBuf,
    pub skip_folders: &'static [&'static str],
    /// Relative to the directory, with '/'.
    pub skip_files: BTreeSet<String>,
}

/// Physical files by logical path ("<alias>://<path>").
pub type PakFileList = BTreeMap<String, PathBuf>;

fn add_files(source: &PakSource, folder: &Path, files: &mut PakFileList) -> std::io::Result<()> {
    for entry in std::fs::read_dir(folder)? {
        let entry = entry?;
        let path = entry.path();
        let relative = path_text(path.strip_prefix(&source.directory).unwrap_or(&path));
        if entry.file_type()?.is_dir() {
            if folder != source.directory || !source.skip_folders.contains(&relative.as_str()) {
                add_files(source, &path, files)?;
            }
        } else if path.is_file() && !source.skip_files.contains(&relative) {
            files.insert(format!("{}://{relative}", source.alias), path);
        }
    }
    Ok(())
}

/// The files that `write_pak_file` packs from the source.
pub fn list_pak_files(source: &PakSource) -> Result<PakFileList> {
    let folder = path_text(&source.directory);
    if !source.directory.is_dir() {
        return Err(Error::new(
            ErrorCode::NotFound,
            format!("'{folder}' is not a folder"),
        ));
    }
    let mut files = PakFileList::new();
    add_files(source, &source.directory, &mut files)
        .map_err(|_| Error::new(ErrorCode::IoFailed, format!("'{folder}' cannot be listed")))?;
    Ok(files)
}

pub fn write_pak_file(pak_path: &Path, sources: &[PakSource]) -> Result<()> {
    let mut files = PakFileList::new();
    for source in sources {
        for (logical_path, file) in list_pak_files(source)? {
            if files.contains_key(&logical_path) {
                bail!("two sources give '{logical_path}'");
            }
            files.insert(logical_path, file);
        }
    }

    let mut pak = vec![0; size_of::<PakHeader>()];
    let mut index = Vec::new();
    for (logical_path, file) in &files {
        let bytes = read_file(file)?;
        index.extend_from_slice(bytemuck::bytes_of(&PakIndexRecord {
            offset_bytes: pak.len() as u64,
            size_bytes: bytes.len() as u64,
            path_bytes: logical_path.len() as u64,
        }));
        index.extend_from_slice(logical_path.as_bytes());
        pak.extend_from_slice(&bytes);
    }
    let header = PakHeader {
        magic: *b"PLANAPAK",
        version: VERSION,
        file_count: count_u32(files.len())?,
        index_offset_bytes: pak.len() as u64,
    };
    pak[..size_of::<PakHeader>()].copy_from_slice(bytemuck::bytes_of(&header));
    pak.extend_from_slice(&index);
    write_file_atomic(pak_path, &pak)
}
