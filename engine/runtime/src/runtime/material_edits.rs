//! Changes the look of materials live, over what is cooked.

use std::collections::BTreeMap;
use std::sync::Arc;

use plana_asset::material::Material;
use plana_asset::material_rule::{apply_material_rule, describe_material};
use plana_core::error::{Error, ErrorCode, Result, ResultContext as _};
use plana_core::json::Json;
use plana_render::scene::MaterialOverrides;

use super::Runtime;

/// By material path.
#[derive(Default)]
pub(super) struct MaterialEdits {
    /// Shared with the scene that is drawn.
    overrides: Arc<MaterialOverrides>,
    /// The fields as last saved to a source file, until that is cooked.
    saved_looks: BTreeMap<String, Json>,
}

impl Runtime {
    pub fn material_overrides(&self) -> &Arc<MaterialOverrides> {
        &self.material_edits.overrides
    }

    fn cooked_material(&self, path: &str) -> Result<Arc<Material>> {
        let lease = self.assets.load_now::<Material>(path);
        lease.get().cloned().ok_or_else(|| {
            let message = format!("material '{path}' not found");
            Error::new(ErrorCode::NotFound, message)
        })
    }

    /// Every field of the material as it is drawn now, in the words of a `cook.json` rule.
    pub fn material_look(&self, path: &str) -> Result<Json> {
        match self.material_edits.overrides.get(path) {
            Some(edited) => Ok(describe_material(&edited.record)),
            None => Ok(describe_material(&self.cooked_material(path)?.record)),
        }
    }

    /// Sets these fields and keeps the others. A field that is null takes the cooked value again.
    pub fn change_material_look(&mut self, path: &str, fields: &Json) -> Result<()> {
        let cooked = self.cooked_material(path)?;
        let mut look = self.material_look(path)?;
        for (field, value) in fields.members() {
            if value.is_null() {
                look.remove(field);
            } else {
                look.set(field, value.clone());
            }
        }
        // Until the last save is cooked, the file holds that and not what is cooked.
        let is_as_in_file =
            look == describe_material(&cooked.record) && self.saved_material_look(path).is_none();
        if is_as_in_file {
            self.reset_material_look(path);
            return Ok(());
        }
        let mut edited = (*cooked).clone();
        edited.record = apply_material_rule(&look, &cooked.record, "").context(path)?;
        let overrides = Arc::make_mut(&mut self.material_edits.overrides);
        overrides.insert(path.to_owned(), edited);
        Ok(())
    }

    /// Whether the material was changed.
    pub fn reset_material_look(&mut self, path: &str) -> bool {
        self.material_edits.overrides.contains_key(path)
            && Arc::make_mut(&mut self.material_edits.overrides)
                .remove(path)
                .is_some()
    }
    /// Returns how many materials were changed.
    pub fn reset_material_looks(&mut self) -> usize {
        std::mem::take(&mut self.material_edits.overrides).len()
    }

    /// The fields of every changed material by its path, also of those that are saved and wait for a cook.
    pub fn changed_material_looks(&self) -> BTreeMap<String, Json> {
        let overrides = self.material_edits.overrides.iter();
        let looks =
            overrides.map(|(path, edited)| (path.clone(), describe_material(&edited.record)));
        looks.collect()
    }
    pub fn unsaved_material_looks(&self) -> BTreeMap<String, Json> {
        let mut looks = self.changed_material_looks();
        looks.retain(|path, look| self.saved_material_look(path) != Some(look));
        looks
    }
    /// Takes what `changed_material_looks` gave in place of the changes there are, and returns what cannot be changed
    /// again.
    pub fn restore_material_looks(&mut self, looks: &Json) -> Vec<String> {
        self.reset_material_looks();
        let mut problems = Vec::new();
        for (path, look) in looks.members() {
            if let Err(error) = self.change_material_look(path, look) {
                let problem = error.message;
                problems.push(format!("unsaved changes to material '{path}': {problem}"));
            }
        }
        problems
    }

    /// The source file of the material now holds this look, which stays an override until it is cooked.
    pub fn note_saved_material_look(&mut self, path: &str, look: Json) {
        self.material_edits
            .saved_looks
            .insert(path.to_owned(), look);
    }
    pub fn saved_material_look(&self, path: &str) -> Option<&Json> {
        self.material_edits.saved_looks.get(path)
    }

    pub(super) fn drop_cooked_material_looks(&mut self) {
        let mut saved = std::mem::take(&mut self.material_edits.saved_looks);
        saved.retain(|path, look| {
            let cooked = self.cooked_material(path);
            if cooked.is_ok_and(|cooked| describe_material(&cooked.record) == *look) {
                if self.material_look(path).is_ok_and(|shown| shown == *look) {
                    self.reset_material_look(path);
                }
                return false;
            }
            true
        });
        self.material_edits.saved_looks = saved;
    }
}
