//! Tuning files: only the values that differ from the defaults.

use crate::world::World;
use crate::world::tuning::TuningSlot;
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reader::JsonObjectReader;
use plana_core::reflect::FieldFilter;
use plana_platform::files::Files;

/// Turns a file of one schema version into one of the next.
pub type UpgradeStep = fn(&mut Json) -> Result<()>;

const UPGRADE_STEPS: &[UpgradeStep] = &[];

pub fn current_schema_version(steps: &[UpgradeStep]) -> i32 {
    i32::try_from(steps.len()).map_or(i32::MAX, |count| count + 1)
}

pub fn upgrade_schema_version(root: &mut Json, steps: &[UpgradeStep]) -> Result<()> {
    if !root.is_object() {
        bail!("expected a JSON object");
    }
    let version = root
        .get("SchemaVersion")
        .as_i32()
        .and_then(|version| usize::try_from(version).ok());
    let Some(version) = version.filter(|&version| version >= 1) else {
        bail!("SchemaVersion: expected a positive integer");
    };
    let current = steps.len() + 1;
    let Some(steps) = steps.get(version - 1..) else {
        let message = format!("SchemaVersion {version} is newer than this build reads ({current})");
        return Err(Error::new(ErrorCode::Unsupported, message));
    };
    let mut upgraded = root.clone();
    for (from, step) in (version..).zip(steps) {
        step(&mut upgraded).context(format!("SchemaVersion {from} -> {}", from + 1))?;
    }
    upgraded.set("SchemaVersion", u64::try_from(current).unwrap_or(u64::MAX));
    *root = upgraded;
    Ok(())
}

pub fn tuning_file_path(slot: &TuningSlot) -> String {
    format!(
        "{}://tuning/{}.json",
        if slot.game_owned { "game" } else { "engine" },
        slot.name
    )
}

pub fn find_tuning_by_file_path<'a>(source: &'a World, path: &str) -> Option<&'a TuningSlot> {
    source
        .tunings()
        .iter()
        .find(|slot| tuning_file_path(slot) == path)
}

fn is_default(slot: &TuningSlot, key: &str, value: &Json) -> bool {
    slot.defaults.find(key) == Some(value)
}

pub fn tuning_file_json(source: &World, name: &str) -> Json {
    let mut values = source.tuning_to_json(name, FieldFilter::InFile);
    if let (Some(slot), Json::Object(values)) = (source.find_tuning(name), &mut values) {
        values.retain(|key, value| !is_default(slot, key, value));
    }
    json_object! { "SchemaVersion": current_schema_version(UPGRADE_STEPS), "Values": values }
}

fn read_values(name: &str, mut file: Json, steps: &[UpgradeStep]) -> Result<Json> {
    let context = format!("{name} tuning");
    upgrade_schema_version(&mut file, steps).context(&context)?;
    let reader = JsonObjectReader::new(&file, context);
    reader.skip("SchemaVersion");
    let values = reader.find("Values");
    reader.finish()?;
    Ok(values.cloned().unwrap_or_else(Json::object))
}

pub fn check_tuning_file(slot: &TuningSlot, file: Json) -> Result<()> {
    let values = read_values(slot.name, file, UPGRADE_STEPS)?;
    (slot.check)(&values)?;
    if let Some((key, _)) = values
        .members()
        .iter()
        .find(|(key, value)| is_default(slot, key, value))
    {
        bail!("'{key}' repeats its default; a tuning file holds only changed values");
    }
    Ok(())
}

pub fn replace_tuning_from_file_upgrading(
    target: &mut World,
    name: &str,
    file: Json,
    steps: &[UpgradeStep],
) -> Result<()> {
    let values = read_values(name, file, steps)?;
    target
        .replace_tuning(name, &values)
        .context(format!("{name} tuning 'values'"))
}

pub fn replace_tuning_from_file(target: &mut World, name: &str, file: Json) -> Result<()> {
    replace_tuning_from_file_upgrading(target, name, file, UPGRADE_STEPS)
}

pub fn load_tuning_file(
    target: &mut World,
    name: &str,
    files: &dyn Files,
    path: &str,
) -> Result<()> {
    let replaced = files
        .read_json(path)
        .context("tuning")
        .and_then(|file| replace_tuning_from_file(target, name, file));
    match &replaced {
        Ok(()) => target.note_tuning_is_as_in_file(name),
        Err(error) => target.note_tuning_file_error(name, error.message.clone()),
    }
    replaced
}

pub fn save_tuning_file(
    source: &mut World,
    name: &str,
    files: &dyn Files,
    path: &str,
) -> Result<()> {
    if let Some(slot) = source.find_tuning(name)
        && !slot.file_error.is_empty()
        && tuning_file_path(slot) == path
        && files.read(path).is_ok()
    {
        let message = format!(
            "nothing was written, because '{path}' could not be read and a save would lose what it holds; repair \
                 or delete it: {}",
            slot.file_error
        );
        return Err(Error::new(ErrorCode::Refused, message));
    }
    files.write(path, &tuning_file_json(source, name).to_canonical_text())?;
    source.note_tuning_is_as_in_file(name);
    Ok(())
}

pub fn find_unsaved_tuning_fields(source: &World, slot: &TuningSlot) -> Json {
    let live = source.tuning_to_json(slot.name, FieldFilter::InFile);
    let unsaved = live
        .members()
        .iter()
        .filter(|(key, value)| slot.saved.find(key) != Some(value));
    Json::Object(
        unsaved
            .map(|(key, value)| (key.clone(), value.clone()))
            .collect(),
    )
}

pub fn inspect_tuning(source: &World, name: &str) -> Json {
    json_object! {
        "Revision": source.find_tuning(name).map_or(0, |slot| slot.revision),
        "Values": source.tuning_to_json(name, FieldFilter::Saved),
    }
}
