//! What no content file has yet: the edits of scenes, tunings, material looks and particle effects.

mod kept_edits;

use plana_runtime::runtime::{Runtime, UnsavedScene};
use plana_world::tuning_file::find_unsaved_tuning_fields;

pub use kept_edits::{KeptEdits, Leftover, WRITE_INTERVAL, list_kept_files, read_leftover};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum WorkLostBy {
    /// The play goes back to the scene it began in.
    LeavingOpenScene,
    OpeningAnotherScene,
    Quitting,
}

pub struct UnsavedWork<'a> {
    pub scenes: Vec<UnsavedScene<'a>>,
    pub particle_effects: Vec<&'a str>,
    pub tunings: Vec<&'static str>,
    pub materials: Vec<String>,
}

impl<'a> UnsavedWork<'a> {
    /// What the step would lose.
    pub fn find(runtime: &'a Runtime, step: WorkLostBy) -> Self {
        let mut scenes = runtime.unsaved_scenes();
        if step == WorkLostBy::LeavingOpenScene {
            scenes.retain(|scene| scene.path == runtime.scene_path());
        }
        let mut work = Self {
            scenes,
            particle_effects: Vec::new(),
            tunings: Vec::new(),
            materials: Vec::new(),
        };
        // Everything else outlives the scene.
        if step == WorkLostBy::Quitting {
            let world = &runtime.world;
            let unsaved = |slot: &&_| !find_unsaved_tuning_fields(world, slot).is_empty();
            let tunings = world.tunings().iter().filter(unsaved);
            work.tunings = tunings.map(|slot| slot.name).collect();
            work.particle_effects = runtime.unsaved_effects().into_keys().collect();
            work.materials = runtime.unsaved_material_looks().into_keys().collect();
        }
        work
    }

    pub fn is_empty(&self) -> bool {
        self.scenes.is_empty()
            && self.particle_effects.is_empty()
            && self.tunings.is_empty()
            && self.materials.is_empty()
    }

    pub fn describe(&self) -> String {
        let scenes = self.scenes.iter().map(|scene| {
            let path = scene.path.unwrap_or("the new scene");
            format!("changes to {} entities of {path}", scene.edits.len())
        });
        let effects = self.particle_effects.iter();
        let effects = effects.map(|path| format!("particle effect '{path}'"));
        let tunings = self.tunings.iter().map(|name| format!("tuning '{name}'"));
        let materials = self
            .materials
            .iter()
            .map(|path| format!("material '{path}'"));
        let all: Vec<_> = scenes
            .chain(effects)
            .chain(tunings)
            .chain(materials)
            .collect();
        all.join("; ")
    }
}
