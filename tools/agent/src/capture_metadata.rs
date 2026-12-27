//! What the engine wrote into its pictures and videos about how they came about.

use std::collections::{BTreeMap, BTreeSet};
use std::fs::File;
use std::io::{Read as _, Seek as _, SeekFrom};
use std::path::Path;

use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_platform::disk::{append_to_file, path_text};
use plana_runtime::runtime::Runtime;

use crate::commands::paths::find_readable_file;
use plana_pictures::file::{METADATA_KEY, read_png_metadata};

/// Of a capture PNG or a recording; `at_sec` picks a moment of a recording.
pub fn read_capture_metadata(runtime: &Runtime, path: &str, at_sec: Option<f64>) -> Result<Json> {
    let file = find_readable_file(runtime, path)?;
    let is_video = file
        .extension()
        .is_some_and(|extension| extension.eq_ignore_ascii_case("mp4"));
    let text = if is_video {
        read_mp4_metadata(&file)?
    } else {
        read_png_metadata(&file)?
    };
    let Some(text) = text else {
        return Err(Error::new(
            ErrorCode::NotFound,
            format!(
                "'{path}' has no '{METADATA_KEY}' capture metadata; only images and videos the engine saved carry it"
            ),
        ));
    };
    let of_file = || format!("'{path}' capture metadata");
    let metadata = Json::parse(text.as_bytes()).context(of_file())?;
    if !metadata.is_object() {
        bail!("{} is not a JSON object", of_file());
    }
    match at_sec {
        Some(at_sec) => select_moment(metadata, at_sec),
        None => Ok(metadata),
    }
}

/// The metadata of a recording as a capture in the moment nearest to `at_sec` would have it, with where the entities
/// that move at some time were.
fn select_moment(mut metadata: Json, at_sec: f64) -> Result<Json> {
    let moments = metadata.get("Recording").get("Moments").elements();
    let distance =
        |moment: &Json| (moment.get("AtSec").as_f64().unwrap_or_default() - at_sec).abs();
    let nearest =
        (0..moments.len()).min_by(|&a, &b| distance(&moments[a]).total_cmp(&distance(&moments[b])));
    let Some(chosen) = nearest else {
        bail!("AtSec is for recordings; this is a capture of one moment");
    };
    let mut state = moments[chosen].clone();
    let places = places_of_movers(moments, chosen);
    state.set("Entities", places);
    state.remove("EntitiesGone");
    metadata
        .members_mut()
        .extend(std::mem::take(state.members_mut()));
    Ok(metadata)
}

/// A moment names only the entities that moved since the one before, so all up to the chosen one count.
fn places_of_movers(moments: &[Json], chosen: usize) -> Vec<Json> {
    let movers: BTreeSet<_> = moments[1..]
        .iter()
        .flat_map(|moment| moment.get("Entities").elements())
        .map(|entity| entity.str_or("Uuid", ""))
        .collect();
    let mut places = BTreeMap::new();
    for moment in &moments[..=chosen] {
        for entity in moment.get("Entities").elements() {
            let uuid = entity.str_or("Uuid", "");
            if movers.contains(uuid) {
                places.insert(uuid, entity);
            }
        }
        for gone in moment.get("EntitiesGone").elements() {
            places.remove(gone.as_str().unwrap_or_default());
        }
    }
    places.into_values().cloned().collect()
}

/// Leaves out what is too long to read: the moments and the ticks of the replay.
pub fn shorten_recording(metadata: &mut Json) {
    let Some(recording) = metadata.find_mut("Recording") else {
        return;
    };
    let moments = recording.get("Moments").elements().len();
    recording.set("Moments", moments);
    if let Some(replay) = recording.find_mut("Replay") {
        *replay = json_object! {
            "TickCount": replay.get("TickCount").clone(),
            "UnreplayableChanges": replay.get("UnreplayableChanges").clone(),
        };
    }
}

/// An MP4 file is a row of boxes. Each starts with its size (4 bytes, big endian, itself included) and its type; a
/// `uuid` box names its owner next, and players skip one they do not know.
const BOX_HEAD: usize = 8;
const OWNER: usize = 16;
const METADATA_HEAD: usize = BOX_HEAD + OWNER;

/// The box type and the owner of the engine's own box.
fn metadata_box_name() -> [u8; 4 + OWNER] {
    let mut name = [0; 4 + OWNER];
    name[..4].copy_from_slice(b"uuid");
    name[4..4 + METADATA_KEY.len()].copy_from_slice(METADATA_KEY.as_bytes());
    name
}

pub fn append_mp4_metadata(file: &Path, metadata: &Json) -> Result<()> {
    let text = metadata.to_canonical_text();
    let Ok(size) = u32::try_from(METADATA_HEAD + text.len()) else {
        bail!("the capture metadata is over 4 GiB");
    };
    let mut bytes = Vec::with_capacity(size as usize);
    bytes.extend(size.to_be_bytes());
    bytes.extend(metadata_box_name());
    bytes.extend(text.as_bytes());
    append_to_file(file, &bytes).context("the capture metadata")
}

/// `None` in a video that the engine did not save.
fn read_mp4_metadata(path: &Path) -> Result<Option<String>> {
    let cannot_read = |error: std::io::Error| {
        let message = format!("'{}' could not be read: {error}", path_text(path));
        Error::new(ErrorCode::IoFailed, message)
    };
    let mut file = File::open(path).map_err(cannot_read)?;
    let length = file.metadata().map_err(cannot_read)?.len();
    let mut offset = 0;
    while offset + BOX_HEAD as u64 <= length {
        file.seek(SeekFrom::Start(offset)).map_err(cannot_read)?;
        let mut head = [0; METADATA_HEAD];
        // Another box may be shorter than the head of ours.
        let head_length = (length - offset).min(METADATA_HEAD as u64) as usize;
        file.read_exact(&mut head[..head_length])
            .map_err(cannot_read)?;
        let size = match u32::from_be_bytes([head[0], head[1], head[2], head[3]]) {
            // The box goes on to the end of the file.
            0 => return Ok(None),
            // A box over 4 GiB has its size after the type.
            1 => {
                let (_, rest) = head.split_at(BOX_HEAD);
                u64::from_be_bytes(*rest.first_chunk().expect("8 bytes after the type"))
            }
            size => size.into(),
        };
        if size < BOX_HEAD as u64 || size > length - offset {
            bail!("'{}' is not a whole MP4 file", path_text(path));
        }
        if size >= METADATA_HEAD as u64 && head[4..] == metadata_box_name() {
            let mut text = String::new();
            file.take(size - METADATA_HEAD as u64)
                .read_to_string(&mut text)
                .map_err(cannot_read)?;
            return Ok(Some(text));
        }
        offset += size;
    }
    Ok(None)
}
