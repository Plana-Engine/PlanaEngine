//! Writes the changed look of a material into the file that it is cooked from.

use std::sync::Arc;

use plana_asset::material::Material;
use plana_asset::material_rule::describe_material;
use plana_asset::source_files::MATERIAL_SUFFIX;
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext as _};
use plana_core::json::Json;
use plana_platform::files::Files as _;
use plana_runtime::runtime::Runtime;

use crate::cook_sidecar::{read_object_file, sidecar_path};

const RULES: &str = "Materials";

/// What `material_save` wrote, and where.
pub struct SavedLook {
    pub file: String,
    pub changed: Json,
}

enum Source<'a> {
    /// The material is a file of its own.
    Instance(&'a str),
    /// The material is a part of this model.
    Model(&'a str),
}

pub fn cooked_material(runtime: &Runtime, path: &str) -> Option<Arc<Material>> {
    runtime.assets().load_now::<Material>(path).get().cloned()
}

/// The fields of `look` that differ from `base`.
pub fn changed_fields(base: &Json, look: &Json) -> Json {
    let mut changed = Json::object();
    for (field, value) in look.members() {
        if base.find(field) != Some(value) {
            changed.set(field, value.clone());
        }
    }
    changed
}

fn find_source<'a>(runtime: &Runtime, path: &'a str, source_name: &str) -> Result<Source<'a>> {
    let source = if path.ends_with(MATERIAL_SUFFIX) {
        Source::Instance(path)
    } else {
        Source::Model(path.rsplit_once('/').map_or(path, |(model, _)| model))
    };
    let is_there = match source {
        Source::Instance(file) => runtime.files().exists(file),
        Source::Model(file) => {
            runtime.files().exists(file) && runtime.assets().cooked_model(file).is_some()
        }
    };
    if !is_there {
        let message =
            format!("the file material '{path}' is cooked from is not in the content folders");
        return Err(Error::new(ErrorCode::NotFound, message));
    }
    if matches!(source, Source::Model(_)) && source_name.is_empty() {
        let message = format!("material '{path}' has no glTF name for a .cook.json rule to match");
        return Err(Error::new(ErrorCode::Refused, message));
    }
    Ok(source)
}

pub fn check_material_can_be_saved(runtime: &Runtime, path: &str, source_name: &str) -> Result<()> {
    find_source(runtime, path, source_name).map(|_| ())
}

/// The last rule with the material's name. `None` when a rule without a name comes after it: such a rule can cover this
/// material and others too.
fn find_own_last_rule(rules: &[Json], source_name: &str) -> Option<usize> {
    for (index, rule) in rules.iter().enumerate().rev() {
        if rule.get("Name").as_str()?.eq_ignore_ascii_case(source_name) {
            return Some(index);
        }
    }
    None
}

/// Later rules win, so the values go into this material's own last rule or into a new one at the end. Rules that other
/// materials use stay as they are.
fn set_rule_fields(sidecar: &mut Json, source_name: &str, changed: &Json) -> Result<()> {
    if !sidecar.contains(RULES) {
        sidecar.set(RULES, Json::array());
    }
    let rules = sidecar.entry(RULES);
    if !rules.is_array() {
        bail!("the cook.json \"{RULES}\" must be a list of rules");
    }
    let own = find_own_last_rule(rules.elements(), source_name).unwrap_or_else(|| {
        let mut rule = Json::object();
        rule.set("Name", source_name);
        rules.push(rule);
        rules.elements().len() - 1
    });
    set_fields(rules.at_mut(own), changed);
    Ok(())
}

fn set_fields(target: &mut Json, fields: &Json) {
    for (field, value) in fields.members() {
        target.set(field, value.clone());
    }
}

pub fn save_material(runtime: &mut Runtime, path: &str) -> Result<SavedLook> {
    let Some(shown) = runtime.material_overrides().get(path) else {
        let message =
            format!("material '{path}' has no live changes to save (material_patch it first)");
        return Err(Error::new(ErrorCode::NotFound, message));
    };
    let look = describe_material(&shown.record);
    let cooked = cooked_material(runtime, path).ok_or_else(|| {
        let message = format!("material '{path}' not found");
        Error::new(ErrorCode::NotFound, message)
    })?;
    let source = find_source(runtime, path, &cooked.source_name)?;
    // The rest of the rule may have changed in the file since it was cooked or saved here.
    let changed = match runtime.saved_material_look(path) {
        Some(last_saved) => changed_fields(last_saved, &look),
        None => changed_fields(&describe_material(&cooked.record), &look),
    };
    let files = runtime.files();
    let (file, document) = match source {
        Source::Instance(file) => {
            let mut document = read_object_file(files, file)?;
            set_fields(&mut document, &changed);
            (file.to_owned(), document)
        }
        Source::Model(model) => {
            let file = sidecar_path(model);
            let mut document = read_object_file(files, &file)?;
            set_rule_fields(&mut document, &cooked.source_name, &changed).context(&file)?;
            (file, document)
        }
    };
    files.write(&file, &document.to_canonical_text())?;
    runtime.note_saved_material_look(path, look);
    Ok(SavedLook { file, changed })
}
