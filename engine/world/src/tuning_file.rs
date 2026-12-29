//! Tuning files: only the values that differ from the defaults.

use crate::world::tuning::TuningSlot;
use crate::world::{TuningOwner, World};
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reader::read_object;
use plana_core::reflect::FieldFilter;
use plana_core::schema_upgrade::{
    SchemaUpgradeStep, current_schema_version, upgrade_schema_version,
};

const UPGRADE_STEPS: &[SchemaUpgradeStep] = &[];

pub fn tuning_file_path(slot: &TuningSlot) -> String {
    format!(
        "{}://tuning/{}.json",
        match slot.owner {
            TuningOwner::Engine => "engine",
            TuningOwner::Game => "game",
        },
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
    slot.defaults.get(key) == Some(value)
}

/// Of a map field ("contexts"): reading the file adds its entries to the default ones.
fn remove_default_entries(slot: &TuningSlot, key: &str, entries: &mut Json) {
    let merges = slot
        .info
        .find_field(key)
        .is_some_and(|field| field.keeps_unnamed_entries);
    if let (true, Some(defaults)) = (merges, slot.defaults.get(key)) {
        entries
            .members_mut()
            .retain(|name, entry| defaults.get(name) != Some(entry));
    }
}

pub fn tuning_file_json(source: &World, name: &str) -> Json {
    make_tuning_file(
        source,
        name,
        source.tuning_to_json(name, FieldFilter::InFile),
    )
}

/// With the values that the game runs with, which are not those that people set while a replay shows its own.
pub fn tuning_in_play_file_json(source: &World, name: &str) -> Json {
    let values = source.tuning_in_play_to_json(name, FieldFilter::InFile);
    make_tuning_file(source, name, values)
}

fn make_tuning_file(source: &World, name: &str, mut values: Json) -> Json {
    if let (Some(slot), Json::Object(values)) = (source.find_tuning(name), &mut values) {
        values.retain(|key, value| !is_default(slot, key, value));
        for (key, entries) in values {
            remove_default_entries(slot, key, entries);
        }
    }
    json_object! { "schema_version": current_schema_version(UPGRADE_STEPS), "values": values }
}

/// As if there was no file.
pub fn empty_tuning_file() -> Json {
    json_object! { "schema_version": current_schema_version(UPGRADE_STEPS) }
}

fn read_values(name: &str, mut file: Json, steps: &[SchemaUpgradeStep]) -> Result<Json> {
    let context = format!("{name} tuning");
    upgrade_schema_version(&mut file, steps).context(&context)?;
    read_object(&file, context, |reader| {
        reader.skip("schema_version");
        let values = reader.find("values");
        Ok(values.cloned().unwrap_or_else(Json::object))
    })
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
    steps: &[SchemaUpgradeStep],
) -> Result<()> {
    let values = read_values(name, file, steps)?;
    target
        .replace_tuning(name, &values)
        .context(format!("{name} tuning 'values'"))
}

pub fn replace_tuning_from_file(target: &mut World, name: &str, file: Json) -> Result<()> {
    replace_tuning_from_file_upgrading(target, name, file, UPGRADE_STEPS)
}

/// For a replay: people keep the values that they set.
pub fn replace_tuning_in_play_from_file(target: &mut World, name: &str, file: Json) -> Result<()> {
    let values = read_values(name, file, UPGRADE_STEPS)?;
    target
        .replace_tuning_in_play(name, &values)
        .context(format!("{name} tuning 'values'"))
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
        Ok(()) => target.mark_tuning_saved(name),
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
        && let Some(error) = &slot.file_error
        && tuning_file_path(slot) == path
        && files.read(path).is_ok()
    {
        let message = format!(
            "nothing was written, because '{path}' could not be read and a save would lose what it holds; repair \
                 or delete it: {error}"
        );
        return Err(Error::new(ErrorCode::Refused, message));
    }
    files.write(path, &tuning_file_json(source, name).to_canonical_text())?;
    source.mark_tuning_saved(name);
    Ok(())
}

pub fn find_unsaved_tuning_fields(source: &World, slot: &TuningSlot) -> Json {
    let live = source.tuning_to_json(slot.name, FieldFilter::InFile);
    let unsaved = live
        .members()
        .iter()
        .filter(|(key, value)| slot.saved.get(key) != Some(value));
    Json::Object(
        unsaved
            .map(|(key, value)| (key.clone(), value.clone()))
            .collect(),
    )
}

pub fn inspect_tuning(source: &World, name: &str) -> Json {
    json_object! {
        "revision": source.find_tuning(name).map_or(0, |slot| slot.revision),
        "values": source.tuning_to_json(name, FieldFilter::Saved),
    }
}
