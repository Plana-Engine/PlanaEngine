//! A `.pak`: many content files in one, with their content paths.

use std::collections::{BTreeMap, BTreeSet};
use std::fs::File;
use std::io::{Read as _, Seek as _, SeekFrom};
use std::path::{Path, PathBuf};

use bytemuck::{Pod, Zeroable};
use plana_core::bail;
use plana_core::bytes::read_pod;
use plana_core::error::{Error, ErrorCode, Result};

use crate::disk::{path_text, write_file_atomic};

/// Beside the executable of a packaged game.
pub const PACKAGE_DATA_FOLDER_NAME: &str = "Data";

const MAGIC: [u8; 8] = *b"PLANAPAK";
const VERSION: u32 = 1;

#[derive(Clone, Copy, Pod, Zeroable)]
#[repr(C)]
struct Header {
    magic: [u8; 8],
    version: u32,
    file_count: u32,
    index_offset_bytes: u64,
}

/// In the index, before the path itself.
#[derive(Clone, Copy, Pod, Zeroable)]
#[repr(C)]
struct IndexRecord {
    offset_bytes: u64,
    size_bytes: u64,
    path_length: u64,
}

#[derive(Clone, Debug, Default)]
pub struct PakSource {
    pub alias: String,
    pub folder: PathBuf,
    /// Names directly in `folder`.
    pub skip_folders: Vec<String>,
    /// Relative to `folder`, with `/`.
    pub skip_files: BTreeSet<String>,
    /// The content path that gives a file its place among the others, for a file that is named after its content:
    /// what changed between two versions of a game then lies together, and an update of the `.pak` stays small.
    pub placed_as: BTreeMap<String, String>,
}

/// Files on the disk by content path (`<alias>://<path>`).
pub type PakFileList = BTreeMap<String, PathBuf>;

impl PakSource {
    /// The files that `write_pak` packs.
    pub fn list_files(&self) -> Result<PakFileList> {
        if self.alias.is_empty() || self.alias.contains([':', '/', '\\']) {
            bail!("'{}' is not a mount alias", self.alias);
        }
        if !self.folder.is_dir() {
            let message = format!("'{}' is not a folder", path_text(&self.folder));
            return Err(Error::new(ErrorCode::NotFound, message));
        }
        let mut files = PakFileList::new();
        self.add_files_below(&self.folder, "", &mut files)
            .map_err(|error| {
                let message = format!("'{}' cannot be listed: {error}", path_text(&self.folder));
                Error::new(ErrorCode::IoFailed, message)
            })?;
        Ok(files)
    }

    fn add_files_below(
        &self,
        folder: &Path,
        prefix: &str,
        files: &mut PakFileList,
    ) -> std::io::Result<()> {
        for entry in std::fs::read_dir(folder)? {
            let entry = entry?;
            let relative = format!("{prefix}{}", entry.file_name().to_string_lossy());
            let is_link = entry.file_type()?.is_symlink();
            if entry.path().is_dir() {
                let is_skipped =
                    is_link || prefix.is_empty() && self.skip_folders.contains(&relative);
                if !is_skipped {
                    self.add_files_below(&entry.path(), &format!("{relative}/"), files)?;
                }
            } else if entry.path().is_file() && !self.skip_files.contains(&relative) {
                files.insert(format!("{}://{relative}", self.alias), entry.path());
            }
        }
        Ok(())
    }
}

pub fn write_pak(target: &Path, sources: &[PakSource]) -> Result<()> {
    let mut packed = BTreeSet::new();
    let mut files = BTreeMap::new();
    for source in sources {
        for (path, file) in source.list_files()? {
            if !packed.insert(path.clone()) {
                bail!("two sources give '{path}'");
            }
            let inside = &path[source.alias.len() + "://".len()..];
            let place = source.placed_as.get(inside).unwrap_or(&path).clone();
            files.insert((place, path), file);
        }
    }

    let mut pak = vec![0; size_of::<Header>()];
    let mut index: Vec<u8> = Vec::new();
    for ((_, path), source_file) in &files {
        let offset = pak.len();
        File::open(source_file)
            .and_then(|mut file| file.read_to_end(&mut pak))
            .map_err(|error| {
                Error::new(
                    ErrorCode::IoFailed,
                    format!("'{}' cannot be read: {error}", path_text(source_file)),
                )
            })?;
        let record = IndexRecord {
            offset_bytes: offset as u64,
            size_bytes: (pak.len() - offset) as u64,
            path_length: path.len() as u64,
        };
        index.extend(bytemuck::bytes_of(&record));
        index.extend(path.as_bytes());
    }
    let header = Header {
        magic: MAGIC,
        version: VERSION,
        file_count: files.len() as u32,
        index_offset_bytes: pak.len() as u64,
    };
    pak[..size_of::<Header>()].copy_from_slice(bytemuck::bytes_of(&header));
    pak.extend(index);
    write_file_atomic(target, &pak)
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct PakEntry {
    pub offset_bytes: u64,
    pub size_bytes: u64,
}

/// Where each content path lies in the `.pak`.
pub type PakIndex = BTreeMap<String, PakEntry>;

pub fn read_pak_index(pak: &Path) -> Result<PakIndex> {
    let malformed =
        |what: &str| Error::invalid(format!("'{}' is not a .pak: {what}", path_text(pak)));
    let mut file = File::open(pak).map_err(|error| {
        Error::new(
            ErrorCode::NotFound,
            format!("'{}' cannot be opened: {error}", path_text(pak)),
        )
    })?;
    let mut header = [0; size_of::<Header>()];
    file.read_exact(&mut header)
        .map_err(|error| malformed(&format!("the header cannot be read: {error}")))?;
    let header: Header = bytemuck::pod_read_unaligned(&header);
    if header.magic != MAGIC {
        return Err(malformed("wrong magic"));
    }
    if header.version != VERSION {
        let what = format!("version {} (this build reads {VERSION})", header.version);
        return Err(malformed(&what));
    }
    let data_start = size_of::<Header>() as u64;
    let data_end = header.index_offset_bytes;
    if data_end < data_start
        || !file
            .metadata()
            .is_ok_and(|metadata| data_end <= metadata.len())
    {
        return Err(malformed("index offset outside the file"));
    }
    let mut bytes = Vec::new();
    file.seek(SeekFrom::Start(data_end))
        .and_then(|_| file.read_to_end(&mut bytes))
        .map_err(|error| malformed(&format!("the index cannot be read: {error}")))?;

    let mut index = PakIndex::new();
    let mut cursor = 0;
    for _ in 0..header.file_count {
        let ends_early = || malformed("index ends early");
        let record: IndexRecord = read_pod(&bytes, cursor).ok_or_else(ends_early)?;
        cursor += size_of::<IndexRecord>();
        let path = usize::try_from(record.path_length)
            .ok()
            .and_then(|length| bytes[cursor..].get(..length))
            .ok_or_else(ends_early)?;
        cursor += path.len();
        let end = record.offset_bytes.checked_add(record.size_bytes);
        if record.offset_bytes < data_start || end.is_none_or(|end| end > data_end) {
            return Err(malformed("a file lies outside the data area"));
        }
        let path = String::from_utf8_lossy(path).into_owned();
        if !path.contains("://") {
            return Err(malformed(&format!("'{path}' names no alias")));
        }
        let entry = PakEntry {
            offset_bytes: record.offset_bytes,
            size_bytes: record.size_bytes,
        };
        if index.insert(path, entry).is_some() {
            return Err(malformed("a path is listed twice"));
        }
    }
    Ok(index)
}
