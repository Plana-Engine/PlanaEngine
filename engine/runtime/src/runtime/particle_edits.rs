//! Changes a particle effect file live: every place that plays it shows the change at once, and only a save writes it.

use std::collections::{BTreeMap, BTreeSet};

use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext as _};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::json_library::JsonDocument as _;
use plana_particles::effect::EffectLibrary;
use plana_particles::simulation::{Instances, Simulation};
use plana_particles::{Effect, patch};
use plana_render_extract::{ParticleEngine, ParticleInstances};

use super::Runtime;
use crate::preview_stage::update_particle_stage;

pub(super) const EFFECT_SUFFIX: &str = ".particle.json";

/// A particle effect file as it plays now, with the changes that are not saved yet.
#[derive(Clone, Debug, PartialEq)]
pub struct EditedEffect {
    pub root: Json,
    pub is_unsaved: bool,
    pub hidden_emitters: Vec<String>,
}

/// An effect file open for editing: how it plays now, and the file it is saved over.
struct OpenEffect {
    root: Json,
    file_root: Json,
    file_text: String,
    hidden_emitters: BTreeSet<String>,
}

impl OpenEffect {
    fn is_unsaved(&self) -> bool {
        self.root != self.file_root
    }
    fn shown(&self) -> Json {
        let mut shown = self.root.clone();
        let emitters = self.root["emitters"].elements().iter();
        let emitters = emitters.filter(|emitter| !self.hidden_emitters.contains(name_of(emitter)));
        shown.set("emitters", emitters.cloned().collect::<Vec<_>>());
        shown
    }
}

#[derive(Default)]
pub(super) struct ParticleEdits(BTreeMap<String, OpenEffect>);

pub(super) fn is_effect_file(path: &str) -> bool {
    path.ends_with(EFFECT_SUFFIX)
}
/// The content of a file that holds an effect which can be played.
pub(super) fn parse_effect(path: &str, text: &[u8]) -> Result<Json> {
    let root = Json::parse(text).context(format!("'{path}' is not valid JSON"))?;
    Effect::parse(&root, path).context(format!("particle effect '{path}'"))?;
    Ok(root)
}

fn name_of(emitter: &Json) -> &str {
    emitter.str_or("name", "")
}
fn has_emitter(root: &Json, name: &str) -> bool {
    let mut emitters = root["emitters"].elements().iter();
    emitters.any(|emitter| name_of(emitter) == name)
}

impl Runtime {
    /// The particle effect that is open by itself.
    pub fn find_open_effect(&self) -> Option<&str> {
        self.scene_path().filter(|path| is_effect_file(path))
    }

    pub(super) fn effect_library(&mut self) -> &mut EffectLibrary {
        let engine = self.world.service_mut::<ParticleEngine>();
        let engine = engine.expect("make_world adds the particle engine");
        &mut engine.simulation.effects
    }

    fn read_effect_file(&self, path: &str) -> Result<(String, Json)> {
        let text = self.files.read(path).context("particle effect")?;
        let root = parse_effect(path, &text)?;
        Ok((String::from_utf8_lossy(&text).into_owned(), root))
    }

    fn open_effect(&mut self, path: &str) -> Result<&mut OpenEffect> {
        if !self.particle_edits.0.contains_key(path) {
            if !is_effect_file(path) {
                bail!("'{path}' is not a particle effect: they end in {EFFECT_SUFFIX}");
            }
            let (file_text, root) = self.read_effect_file(path)?;
            // The first read is what makes hot reload watch the file.
            let files = self.files.clone();
            if self.effect_library().get_or_load(path, &*files).is_none() {
                bail!("'{path}' cannot be played");
            }
            let opened = OpenEffect {
                file_root: root.clone(),
                root,
                file_text,
                hidden_emitters: BTreeSet::new(),
            };
            self.particle_edits.0.insert(path.to_owned(), opened);
        }
        let opened = self.particle_edits.0.get_mut(path);
        Ok(opened.expect("it was just opened"))
    }

    fn show_open_effect(&mut self, path: &str) -> Result<()> {
        let Some(shown) = self.particle_edits.0.get(path).map(OpenEffect::shown) else {
            return Ok(());
        };
        self.with_playing_effects(|simulation, instances| {
            simulation.edit_effect(instances, path, &shown)
        })?;
        self.play_open_effect_as_it_ends(path);
        Ok(())
    }

    pub(super) fn take_effect_file(&mut self, path: &str, root: &Json) -> Result<()> {
        self.effect_library().set_json(path, root)?;
        self.play_open_effect_as_it_ends(path);
        Ok(())
    }

    fn play_open_effect_as_it_ends(&mut self, path: &str) {
        if self.scene_path() == Some(path)
            && let Some(effect) = self.effect_library().find(path)
        {
            update_particle_stage(&mut self.world, &effect);
        }
    }

    /// The file changed on the disk. Refused while it has other unsaved changes here.
    pub(super) fn reload_effect_file(&mut self, path: &str, root: &Json) -> Result<()> {
        let open = self.particle_edits.0.get(path);
        if open.is_some_and(|open| open.is_unsaved() && open.root != *root) {
            return Err(Error::new(
                ErrorCode::Refused,
                "it has unsaved changes here; particle_reset drops them and takes the file",
            ));
        }
        self.take_effect_file(path, root)?;
        self.forget_effect_edits(path);
        Ok(())
    }

    /// Drops the unsaved changes without reading the file.
    pub(super) fn forget_effect_edits(&mut self, path: &str) {
        self.particle_edits.0.remove(path);
    }

    pub fn read_effect(&self, path: &str) -> Result<EditedEffect> {
        if let Some(open) = self.particle_edits.0.get(path) {
            return Ok(EditedEffect {
                root: open.root.clone(),
                is_unsaved: open.is_unsaved(),
                hidden_emitters: open.hidden_emitters.iter().cloned().collect(),
            });
        }
        let (_, root) = self.read_effect_file(path)?;
        Ok(EditedEffect {
            root,
            is_unsaved: false,
            hidden_emitters: Vec::new(),
        })
    }

    pub fn edit_effect(&mut self, path: &str, root: &Json) -> Result<()> {
        Effect::parse(root, path)?;
        let open = self.open_effect(path)?;
        open.root = root.clone();
        open.hidden_emitters.retain(|name| has_emitter(root, name));
        if open.hidden_emitters.len() == root["emitters"].elements().len() {
            open.hidden_emitters.clear();
        }
        self.show_open_effect(path)
    }

    /// The patch is keyed by emitter name and module type, as `plana_particles::patch::to_keyed` gives it.
    pub fn patch_effect(&mut self, path: &str, changes: &Json) -> Result<()> {
        let current = self.read_effect(path)?.root;
        self.edit_effect(path, &patch::patch(&current, changes)?)
    }

    /// Takes back the edit that turned `before` into `after`, and keeps what was changed since.
    pub fn revert_effect_edit(&mut self, path: &str, before: &Json, after: &Json) -> Result<()> {
        let current = self.read_effect(path)?.root;
        self.edit_effect(path, &patch::revert(before, after, &current))
    }

    /// The files that a new effect can be copied from, those of the game first.
    pub fn list_effects(&self) -> Vec<String> {
        let folders = ["game://particles", "engine://particles"].into_iter();
        folders
            .flat_map(|folder| self.files.list_files(folder, EFFECT_SUFFIX, true))
            .collect()
    }

    /// Writes a new effect file that starts as a copy of a finished one.
    pub fn create_effect(&mut self, path: &str, copy_of: &str) -> Result<()> {
        if !is_effect_file(path) {
            bail!("a particle effect's file ends in {EFFECT_SUFFIX}");
        }
        if self.files.exists(path) {
            let message = format!("'{path}' already exists; pick another name");
            return Err(Error::new(ErrorCode::Refused, message));
        }
        if !is_effect_file(copy_of) || !self.files.exists(copy_of) {
            let effects = self.list_effects().join(", ");
            let message = format!("no effect '{copy_of}' to copy; there are: {effects}");
            return Err(Error::new(ErrorCode::NotFound, message));
        }
        let finished = self.read_effect(copy_of)?.root;
        self.files.write(path, &finished.to_canonical_text())
    }

    pub fn save_effect(&mut self, path: &str, target: &str) -> Result<()> {
        self.open_effect(path)?;
        let open = &self.particle_edits.0[path];
        if !is_effect_file(target) {
            bail!("an effect is saved to a file ending in {EFFECT_SUFFIX}");
        }
        let is_own_file = target == path;
        let on_disk = self.files.read(path);
        if is_own_file && on_disk.is_ok_and(|on_disk| on_disk != open.file_text.as_bytes()) {
            let message = format!(
                "'{path}' changed on disk since it was opened here, so nothing was written; save to another path to \
                 keep these changes, or particle_reset to take the file"
            );
            return Err(Error::new(ErrorCode::Refused, message));
        }
        let text = open.root.to_canonical_text();
        self.files.write(target, &text).context("particle effect")?;
        if is_own_file {
            let open = self.open_effect(path)?;
            open.file_text = text;
            open.file_root = open.root.clone();
            self.content.watch(&self.files, path);
        }
        Ok(())
    }

    /// Drops the unsaved changes and plays the file again.
    pub fn reset_effect(&mut self, path: &str) -> Result<()> {
        if !self.particle_edits.0.contains_key(path) {
            return Ok(());
        }
        let (_, root) = self.read_effect_file(path)?;
        self.forget_effect_edits(path);
        self.take_effect_file(path, &root)
    }

    /// The effects with unsaved changes as edited, by file path.
    pub fn unsaved_effects(&self) -> BTreeMap<&str, Json> {
        let open = self.particle_edits.0.iter();
        let unsaved = open.filter(|(_, effect)| effect.is_unsaved());
        unsaved
            .map(|(path, effect)| (path.as_str(), effect.root.clone()))
            .collect()
    }
    /// Takes what `unsaved_effects` gave, and returns what cannot be edited again.
    pub fn restore_unsaved_effects(&mut self, effects: &Json) -> Vec<String> {
        let mut problems = Vec::new();
        for (path, root) in effects.members() {
            if let Err(error) = self.edit_effect(path, root) {
                problems.push(format!("unsaved changes to '{path}': {}", error.message));
            }
        }
        problems
    }

    /// Shows the others alone; no name shows all again.
    pub fn hide_emitters(&mut self, path: &str, names: &[String]) -> Result<()> {
        let open = self.open_effect(path)?;
        if let Some(unknown) = names.iter().find(|name| !has_emitter(&open.root, name)) {
            let message = format!("no emitter '{unknown}' in '{path}'");
            return Err(Error::new(ErrorCode::NotFound, message));
        }
        let hidden: BTreeSet<String> = names.iter().cloned().collect();
        if !hidden.is_empty() && hidden.len() == open.root["emitters"].elements().len() {
            bail!("at least one emitter has to stay shown");
        }
        open.hidden_emitters = hidden;
        self.show_open_effect(path)
    }

    /// Every effect in the world plays from its start again.
    pub fn restart_effects(&mut self) {
        if let Some(instances) = self.world.resource_mut::<ParticleInstances>() {
            instances.clear();
        }
    }
    /// The instances are from a snapshot of another moment.
    pub(super) fn drop_drawn_particles(&mut self) {
        self.with_playing_effects(|simulation, instances| {
            simulation.drop_drawn_particles(instances);
        });
    }

    fn with_playing_effects<R>(
        &mut self,
        change: impl FnOnce(&mut Simulation, &mut Instances) -> R,
    ) -> R {
        let instances = self.world.resource_mut::<ParticleInstances>();
        let mut instances = instances.map(std::mem::take).unwrap_or_default();
        let engine = self.world.service_mut::<ParticleEngine>();
        let engine = engine.expect("make_world adds the particle engine");
        let changed = change(&mut engine.simulation, &mut instances);
        self.world.set_resource(instances);
        changed
    }
}
