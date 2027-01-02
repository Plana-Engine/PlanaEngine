//! Get the change times and file IDs in one directory listing, without opening every file.
#![allow(unsafe_code)]

use std::collections::BTreeMap;
use std::ffi::OsString;
use std::fs::File;
use std::mem::{offset_of, size_of};
use std::os::windows::ffi::{OsStrExt as _, OsStringExt as _};
use std::os::windows::fs::OpenOptionsExt as _;
use std::os::windows::io::AsRawHandle as _;
use std::path::Path;

use plana_core::blocking;
use windows_sys::Win32::Foundation::ERROR_NO_MORE_FILES;
use windows_sys::Win32::Storage::FileSystem::{
    FILE_ATTRIBUTE_DIRECTORY, FILE_ATTRIBUTE_REPARSE_POINT, FILE_BASIC_INFO,
    FILE_FLAG_BACKUP_SEMANTICS, FILE_ID_EXTD_DIR_INFO as Entry, FILE_ID_INFO, FILE_LIST_DIRECTORY,
    FILE_READ_ATTRIBUTES, FileBasicInfo, FileIdExtdDirectoryInfo, FileIdInfo,
    GetFileInformationByHandleEx,
};

#[derive(Clone, Copy, PartialEq)]
pub struct Version {
    id: [u8; 16],
    changed: i64,
    written: i64,
    size: i64,
}

type Directory = BTreeMap<Vec<u16>, usize>;

pub fn read<'a>(paths: impl ExactSizeIterator<Item = &'a Path>) -> Vec<Option<Version>> {
    let mut versions = vec![None; paths.len()];
    let mut folders = BTreeMap::<&Path, Directory>::new();
    for (index, path) in paths.enumerate() {
        if let (Some(folder), Some(name)) = (path.parent(), path.file_name()) {
            folders
                .entry(folder)
                .or_default()
                .insert(name.encode_wide().collect(), index);
        }
    }
    let entries = blocking::map(folders.into_iter().collect(), |(folder, names)| {
        list(folder, names)
    });
    for (index, version) in entries.into_iter().flatten().flatten() {
        versions[index] = Some(version);
    }
    versions
}

// A single watched file can share its folder with thousands of unrelated assets.
fn single(path: &Path) -> Option<Version> {
    let handle = File::options()
        .access_mode(FILE_READ_ATTRIBUTES)
        .open(path)
        .ok()?;
    let mut basic = FILE_BASIC_INFO::default();
    let mut id = FILE_ID_INFO::default();
    // SAFETY: both queries use a live file handle and the matching writable structure and byte count.
    let ok = unsafe {
        GetFileInformationByHandleEx(
            handle.as_raw_handle(),
            FileBasicInfo,
            (&raw mut basic).cast(),
            size_of::<FILE_BASIC_INFO>() as u32,
        ) != 0
            && GetFileInformationByHandleEx(
                handle.as_raw_handle(),
                FileIdInfo,
                (&raw mut id).cast(),
                size_of::<FILE_ID_INFO>() as u32,
            ) != 0
    };
    if !ok || basic.ChangeTime == 0 || id.FileId.Identifier == [0; 16] {
        return None;
    }
    Some(Version {
        id: id.FileId.Identifier,
        changed: basic.ChangeTime,
        written: basic.LastWriteTime,
        size: handle.metadata().ok()?.len() as i64,
    })
}

fn list(folder: &Path, names: Directory) -> Option<Vec<(usize, Version)>> {
    if names.len() == 1 {
        let (name, &index) = names.first_key_value()?;
        let version = single(&folder.join(OsString::from_wide(name)))?;
        return Some(vec![(index, version)]);
    }
    let handle = File::options()
        .access_mode(FILE_LIST_DIRECTORY)
        .custom_flags(FILE_FLAG_BACKUP_SEMANTICS)
        .open(folder)
        .ok()?;
    let mut files = Vec::with_capacity(names.len());
    let mut storage = vec![0u64; 8192];
    let buffer: &mut [u8] = bytemuck::cast_slice_mut(&mut storage);
    loop {
        // SAFETY: the directory stays open and the aligned buffer is writable for the given byte count.
        let ok = unsafe {
            GetFileInformationByHandleEx(
                handle.as_raw_handle(),
                FileIdExtdDirectoryInfo,
                buffer.as_mut_ptr().cast(),
                buffer.len() as u32,
            )
        };
        if ok == 0 {
            let error = std::io::Error::last_os_error();
            return (error.raw_os_error() == Some(ERROR_NO_MORE_FILES as i32)).then_some(files);
        }
        let mut data = &buffer[..];
        loop {
            let header = data.get(..size_of::<Entry>())?;
            // SAFETY: the initialized bytes cover one header, made entirely of integers and arrays of them.
            let entry = unsafe { header.as_ptr().cast::<Entry>().read_unaligned() };
            let start = offset_of!(Entry, FileName);
            let bytes = data.get(start..start.checked_add(entry.FileNameLength as usize)?)?;
            let name: &[u16] = bytemuck::try_cast_slice(bytes).ok()?;
            if let Some(&index) = names.get(name)
                && entry.FileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)
                    == 0
                && entry.ChangeTime != 0
                && entry.FileId.Identifier != [0; 16]
            {
                files.push((
                    index,
                    Version {
                        id: entry.FileId.Identifier,
                        changed: entry.ChangeTime,
                        written: entry.LastWriteTime,
                        size: entry.EndOfFile,
                    },
                ));
                if files.len() == names.len() {
                    return Some(files);
                }
            }
            if entry.NextEntryOffset == 0 {
                break;
            }
            data = data.get(entry.NextEntryOffset as usize..)?;
        }
    }
}
