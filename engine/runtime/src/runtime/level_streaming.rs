//! Brings the parts of a large level into the world and parks them as the game goes, and loads their files ahead.

use plana_core::json::Json;
use plana_world::entity::EntityId;
use plana_world::world::{ParkedEntities, World};
use rustc_hash::FxHashSet;

use super::Runtime;
use super::frame::FrameSpan;
use crate::scene_assets::SceneAssets;
use crate::streaming::{DividedLevel, FileNeed};

/// What is loaded for the units of the divided level, by their place in it.
#[derive(Default)]
pub(super) struct UnitAssets(Vec<Option<SceneAssets>>);

impl UnitAssets {
    pub fn clear(&mut self) {
        self.0.clear();
    }
    pub fn iter(&self) -> impl Iterator<Item = &SceneAssets> {
        self.0.iter().flatten()
    }
}

impl Runtime {
    fn divided_level(&self) -> &DividedLevel {
        let level = self.world.resource::<DividedLevel>();
        level.expect("the world was made with it")
    }

    /// The level out of the world, to change both.
    fn change_level<R>(&mut self, change: impl FnOnce(&mut DividedLevel, &mut World) -> R) -> R {
        let level = self.world.resource_mut::<DividedLevel>();
        let mut level = std::mem::take(level.expect("the world was made with it"));
        let changed = change(&mut level, &mut self.world);
        self.world.set_resource(level);
        changed
    }

    fn has_play_begun_in_scene(&self) -> bool {
        self.played_time().scene_started
    }

    /// Until the first tick is played the level can still be edited, so it is divided once more then.
    pub(super) fn divide_level(&mut self) {
        // Every machine of a multiplayer game has the whole level.
        let level = if self.is_in_multiplayer_game() {
            DividedLevel::default()
        } else {
            self.world.sync_transforms();
            DividedLevel::divide(&self.world, &self.assets)
        };
        self.world.set_resource(level);
    }

    /// At the start of each tick in which time passes.
    pub(super) fn stream_level(&mut self) {
        let play_began = self.has_play_begun_in_scene();
        if !play_began {
            self.divide_level();
        }
        if !self.divided_level().is_whole() {
            self.change_level(|level, world| level.follow_viewers(world, play_began));
        }
    }

    pub(super) fn list_level_entities(&self) -> FxHashSet<EntityId> {
        self.divided_level().list_entities(&self.world)
    }

    /// Until the next scene.
    pub(super) fn keep_level_whole(&mut self) {
        self.with_whole_level(|runtime| runtime.world.set_resource(DividedLevel::default()));
    }

    /// As `entity_to_json` writes them with all fields.
    pub(super) fn list_parked_entities(&self) -> Vec<Json> {
        let parked = self.divided_level().parked();
        parked
            .flat_map(|parked| self.world.parked_to_json(parked))
            .collect()
    }

    /// For what a game does with the entities of the whole level at once. What was parked is parked again after it.
    pub fn with_whole_level<R>(&mut self, act: impl FnOnce(&mut Self) -> R) -> R {
        self.with_level_where(|_, _| true, act)
    }

    pub(super) fn with_level_where<R>(
        &mut self,
        is_wanted: impl Fn(&World, &ParkedEntities) -> bool,
        act: impl FnOnce(&mut Self) -> R,
    ) -> R {
        let generation = self.scene.generation;
        let units = self.change_level(|level, world| level.bring_in_where(world, is_wanted));
        let done = act(self);
        if !units.is_empty() && self.scene.generation == generation {
            self.change_level(|level, world| level.park_again(world, units));
        }
        done
    }

    /// Whether the files of all that the next tick has in the world are loaded.
    pub(super) fn load_level_ahead(&mut self) -> bool {
        if self.divided_level().is_whole() {
            return true;
        }
        let play_began = self.has_play_begun_in_scene();
        let needs = self
            .divided_level()
            .list_needed_files(&self.world, play_began);
        let units = &mut self.loading.units.0;
        units.resize_with(needs.len().max(units.len()), || None);
        let mut is_ready = true;
        let mut has_unloaded = false;
        for (assets, need) in units.iter_mut().zip(needs) {
            let (files, is_needed_now) = match need {
                FileNeed::Now(files) => (Some(files), true),
                FileNeed::Soon(files) => (Some(files), false),
                FileNeed::Kept => (None, false),
                FileNeed::None => {
                    has_unloaded |= assets.take().is_some();
                    continue;
                }
            };
            if let (None, Some(files)) = (&assets, files) {
                let mut new = self.loading.assets.new_beside();
                new.add_files(&*files);
                *assets = Some(new);
            }
            let is_loaded = assets.as_mut().is_none_or(SceneAssets::update);
            is_ready &= is_loaded || !is_needed_now;
        }
        if has_unloaded {
            self.assets.unload_unused();
        }
        is_ready
    }

    /// No tick runs before the files of what comes near are there: a slow disk makes the game wait, not play otherwise.
    pub(super) fn waits_for_level(&mut self, span: FrameSpan) -> bool {
        self.waits_for_assets(span) && !self.load_level_ahead()
    }
}
