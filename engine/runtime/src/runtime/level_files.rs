//! Begins a play from the file of its level, and writes that file when a level was read as a whole.

use std::rc::Rc;
use std::sync::Arc;

use log::{error, info};
use plana_ai::navigation::navigation_state::NavigationState;
use plana_core::asset_path::{PrefabPath, SCENE_SUFFIX};
use plana_core::error::{Error, Result};
use plana_core::hash::mix_bits;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::scene_files::{ENTITY_SUFFIX, entity_folder_of};
use plana_core::uuid::Uuid;
use plana_world::entity::EntityId;
use plana_world::world::{ParkedFiles, World};

use super::Runtime;
use super::cook_levels::folder_of_scene;
use crate::level_file::{LevelDraft, LevelFile, LevelStamp, LevelWriting};
use crate::recording::SceneText;
use crate::streaming::DividedLevel;

/// Beside the cooked assets of the engine or the game.
pub(super) const LEVEL_FOLDER: &str = "levels";

fn level_folder_of(scene: &str) -> Option<String> {
    let (alias, _) = scene
        .split_once("://")
        .filter(|_| scene.ends_with(SCENE_SUFFIX))?;
    let folder = folder_of_scene(scene);
    Some(format!("{alias}://cooked/{LEVEL_FOLDER}/{folder}/"))
}

fn is_far_mesh(key: &str) -> bool {
    key.contains(&format!("{SCENE_SUFFIX}/far/"))
}

/// Spawns what the scene file has, all of it parked but what is always there.
pub(super) fn begin_scene(world: &mut World, level: &LevelFile) -> Result<()> {
    world.clear();
    let index = &*level.index();
    index
        .str_or("scene_name", "")
        .clone_into(&mut world.scene_name);
    world.required_game_module = index["required_game_module"].as_str().map(str::to_owned);
    let pieces = index["ground_pieces"].as_usize().unwrap_or(0);
    let of_scene = read_uuids(&index["entities"])?;
    let count = of_scene.len().saturating_sub(pieces);
    let entities = spawn_parked(world, &of_scene[..count])?;
    let always_there = level.always_there(&entities)?.read();
    let always_there = always_there.ok_or_else(|| Error::invalid("the level file is broken"))?;
    world.unpark(&always_there);
    let uuids_made = index["uuids_made"].as_u64().unwrap_or(0);
    world.set_uuid_counter(world.uuid_counter().wrapping_add(uuids_made));
    world.sync_transforms();
    Ok(())
}

fn read_uuids(json: &Json) -> Result<Vec<Uuid>> {
    let uuids = json.texts().map(Uuid::parse).collect::<Option<_>>();
    uuids.ok_or_else(|| Error::invalid("the level file has a broken UUID"))
}

fn spawn_parked(world: &mut World, uuids: &[Uuid]) -> Result<Vec<(EntityId, Uuid)>> {
    let spawned = uuids
        .iter()
        .map(|&uuid| Some((world.spawn_parked(uuid)?, uuid)));
    let spawned: Option<_> = spawned.collect();
    spawned.ok_or_else(|| Error::invalid("a UUID of the level file is in use"))
}

/// What the index holds beside the units and the far view. Every unit is parked.
pub(super) fn draft_level(
    world: &mut World,
    level: &DividedLevel,
    stamp: LevelStamp,
    scene_text: Arc<String>,
    uuids_made: u64,
    far_meshes: &[String],
) -> Option<LevelDraft> {
    let (mut index, entities) = level.describe(world)?;
    index.set("scene_name", world.scene_name.clone());
    index.set("required_game_module", world.required_game_module.clone());
    index.set("uuids_made", uuids_made);
    let prefabs = world.prefabs.content_hashes();
    let prefabs = prefabs.map(|(path, hash)| json_object! { "path": path, "hash": hash });
    index.set("prefabs", Json::Array(prefabs.collect()));
    index.set("far_meshes", far_meshes.to_vec());
    let mut always_there = world.entities().all();
    always_there.retain(|&entity| !world.is_spawned_at_runtime(entity));
    let always_there = world.park(&always_there);
    world.unpark(&always_there);
    let mut units = level.parked_in_memory()?;
    units.push(Arc::new(always_there));
    Some(LevelDraft {
        stamp,
        index,
        entities,
        units,
        scene_text,
        forms: world.parked_files(),
    })
}

impl Runtime {
    /// Of a scene file and the files of its entities.
    pub(super) fn stamp_scene(&self, scene: &str) -> Option<u64> {
        level_folder_of(scene)?;
        let entities = entity_folder_of(scene)?;
        let entities = self.files.stamp_folder(&entities, ENTITY_SUFFIX);
        Some(mix_bits(self.files.stamp_file(scene) ^ entities))
    }

    pub(super) fn stamp_level(&self, scene: u64, forms: &ParkedFiles) -> LevelStamp {
        LevelStamp {
            scene,
            assets: self.assets.stamp_assets(|key| !is_far_mesh(key)),
            components: LevelStamp::of_components(forms),
        }
    }

    /// The level file of a scene, if a play can begin from it. In a multiplayer game more of the things are shared than
    /// the file knows.
    pub(super) fn open_level_file(&mut self, scene: &str) -> Option<Rc<LevelFile>> {
        if self.simulation.paused {
            return None;
        }
        self.open_level_file_unpaused(scene)
    }

    /// For what lets the game run once the level is loaded, though it may be paused now.
    fn open_level_file_unpaused(&mut self, scene: &str) -> Option<Rc<LevelFile>> {
        let folder = level_folder_of(scene).filter(|_| self.multiplayer.is_none())?;
        let forms = self.world.parked_files();
        let of_forms = forms.clone();
        let stamp = || self.stamp_level(self.stamp_scene(scene).unwrap_or(0), &of_forms);
        let level = LevelFile::open(&self.files, &folder, forms, stamp)?;
        let is_cooked = |mesh| self.assets.cooked_kind(mesh).is_some();
        if self.has_graphics() && !level.index()["far_meshes"].texts().all(is_cooked) {
            return None;
        }
        for prefab in level.index()["prefabs"].elements() {
            let path = PrefabPath::from_text(prefab.str_or("path", ""));
            let read = self.world.load_prefab(&path).ok()?;
            if Some(read.content_hash) != prefab["hash"].as_u64() {
                return None;
            }
        }
        Some(Rc::new(level))
    }

    /// The text of a scene as its files have it now. That of a large level is in one file beside them, if it was played.
    pub(super) fn read_text_to_replay(&mut self, scene: &str) -> Result<SceneText> {
        match self.open_level_file_unpaused(scene) {
            Some(level) => Ok(SceneText::InLevel(level)),
            None => Ok(self.read_scene(scene)?.text),
        }
    }

    /// The units, and far things in place of those that are parked.
    pub(super) fn begin_level_from_file(&mut self, level: &LevelFile) {
        if !self.divided_level().is_empty() || self.played_time().scene_started {
            return;
        }
        if let Some(navigation) = self.world.resource_mut::<NavigationState>() {
            navigation.set_area(None, &[]);
        }
        match self.read_divided_level(level) {
            Ok(divided) => {
                self.world.set_resource(divided);
                let index = level.index();
                let far_meshes = index["far_meshes"].texts();
                self.far_view.ordered = far_meshes.map(str::to_owned).collect();
                drop(index);
                level.forget_index();
            }
            Err(error) => {
                error!("The level file is not used: {}", error.message);
                self.open_whole_level();
                self.divide_level();
            }
        }
    }

    fn read_divided_level(&mut self, level: &LevelFile) -> Result<DividedLevel> {
        let index = &*level.index();
        let uuids = read_uuids(&index["entities"])?;
        let pieces = index["ground_pieces"].as_usize().unwrap_or(0);
        let (of_scene, pieces) = uuids.split_at(uuids.len().saturating_sub(pieces));
        let known = self.world.entities();
        let find = |uuid| known.find_parked(uuid).or_else(|| known.find_by_uuid(uuid));
        let entities = of_scene.iter().map(|&uuid| Some((find(uuid)?, uuid)));
        let entities: Option<Vec<_>> = entities.collect();
        let mut entities =
            entities.ok_or_else(|| Error::invalid("an entity is gone before the first tick"))?;
        entities.extend(spawn_parked(&mut self.world, pieces)?);
        DividedLevel::from_file(level, &entities)
    }

    /// Whoever pauses or edits the level before it is played gets it as its scene files have it.
    pub(super) fn open_whole_level(&mut self) {
        if self.scene.level.is_none() || self.played_time().scene_started {
            return;
        }
        let path = self.scene.path.clone().unwrap_or_default();
        let kept = self.world.copy_resources_kept_across_scenes();
        let commands = self.world.take_commands();
        let edits = self.scene.edits.clone();
        // The commands have taken UUIDs too.
        let uuids_taken = self.world.uuid_counter();
        let counter = self.scene.uuid_counter;
        let read = self.read_scene(&path);
        let opened = read.and_then(|file| self.replace_world(file, edits, None, counter));
        self.world.put_commands_back(commands);
        self.world.set_uuid_counter(uuids_taken);
        for set in kept {
            set(&mut self.world);
        }
        if let Err(error) = opened {
            error!("'{path}' does not open as a whole: {}", error.message);
        }
    }

    /// For the next play of the level. Every unit is parked.
    pub(super) fn write_level_file(&mut self) {
        let (Some(scene), Some(stamp)) = (self.scene.path.as_deref(), self.scene.stamp) else {
            return;
        };
        let folder = level_folder_of(scene);
        let folder = folder.filter(|it| self.files.resolve_mounted_write_path(it).is_some());
        let (Some(folder), SceneText::InMemory(scene_text)) = (folder, &self.scene.text) else {
            return;
        };
        let is_as_in_files = self.scene.edits.is_empty() && self.loaded_save.is_none();
        if !is_as_in_files || self.multiplayer.is_some() {
            return;
        }
        let stamp = self.stamp_level(stamp, &self.world.parked_files());
        let (scene_text, uuids_made) = (scene_text.clone(), self.scene.uuids_made);
        let far_meshes = std::mem::take(&mut self.far_view.ordered);
        let draft = self.change_level(|level, world| {
            draft_level(world, level, stamp, scene_text, uuids_made, &far_meshes)
        });
        self.far_view.ordered = far_meshes;
        let Some(draft) = draft else {
            return;
        };
        let entities = draft.entities.iter();
        let known = self.world.entities();
        let entities = entities.filter_map(|&it| Some((it, known.uuid_with_parked(it)?)));
        self.level_files.entities = entities.collect();
        self.level_files.writing = Some(LevelWriting::start(draft, self.files.clone(), folder));
    }

    /// Leaves in memory only what is not as the file has it.
    pub(super) fn take_level_file(&mut self) {
        let Some(writing) = self.level_files.writing.take() else {
            return;
        };
        let entities = std::mem::take(&mut self.level_files.entities);
        let folder = level_folder_of(self.scene.path_or_empty()).unwrap_or_default();
        let forms = self.world.parked_files();
        let stamp = || writing.stamp.clone();
        let level = LevelFile::open(&self.files, &folder, forms, stamp);
        let Some(units) = level.and_then(|level| level.list_units(&entities).ok()) else {
            return;
        };
        info!("The next play of the level begins with what is near");
        self.change_level(|level, _| level.take_file(units, &writing.units));
    }
}
