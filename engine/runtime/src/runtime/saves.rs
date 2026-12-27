use std::collections::BTreeSet;
use std::time::UNIX_EPOCH;

use log::{error, info, warn};
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::person_id::PersonId;
use plana_core::reflect::{FieldFilter, NamedEnum, Reflect};
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_gameplay::game_state::{GameState, GameStateChangeRequest};
use plana_gameplay::save_game::{
    SLOT_FILE_SUFFIX, SaveContents, SaveScope, SaveSlotItem, SaveSlotOperation,
    SaveSlotsUpdateRequest, Saved, SavedEntity, save_game_from_json, save_game_to_json,
    save_slot_path, slot_of_save_file,
};
use plana_platform::files::Files;
use plana_world::components::{Name, RUNTIME_WRITE};
use plana_world::entity::EntityId;
use plana_world::player_settings::{GraphicsSettings, PlayerSettings, SoundSettings};
use plana_world::world::World;

use super::Runtime;
use super::tick::TickEndRequests;
use crate::players::{LocalPersons, restore_players};
use crate::recording::OutsideChange;

const SETTINGS_PATH: &str = "save://settings.json";
const PROFILE_PATH: &str = "save://player_profile.json";

pub(super) struct SaveResult {
    slot: StringId,
    operation: SaveSlotOperation,
    outcome: Result<()>,
}

fn refused(message: &str) -> Result<()> {
    Err(Error::new(ErrorCode::Refused, message))
}

fn report_save_result(result: &SaveResult) {
    let Err(error) = &result.outcome else { return };
    let (operation, slot) = (result.operation.name(), result.slot);
    let problem = &error.message;
    if error.code == ErrorCode::NotFound {
        info!("{operation} of save slot '{slot}': {problem}");
    } else {
        error!("{operation} of save slot '{slot}' failed: {problem}");
    }
}

// Putting a save into the world

/// The entities that a save of this scope speaks for: those it does not hold are gone.
fn covered_entities(world: &World, scope: SaveScope) -> Vec<EntityId> {
    match scope {
        SaveScope::Game => {
            let marked = world.query::<(EntityId, &Saved)>();
            let roots: Vec<_> = marked.iter().map(|(entity, _)| entity).collect();
            world.with_descendants(&roots)
        }
        SaveScope::FastRestart => world.entities().all(),
    }
}

fn restore_entity(world: &mut World, saved: &SavedEntity, scope: SaveScope) -> Result<()> {
    let entity = if let Some(entity) = world.entities().find_by_uuid(saved.uuid) {
        let current = world.entity_to_json(entity, FieldFilter::Saved);
        let is_removable = |name: &&String| {
            let name = std::slice::from_ref(*name);
            world.check_components_removable(name).is_ok()
        };
        let not_saved: Vec<String> = current
            .get("Components")
            .members()
            .keys()
            .filter(|name| !saved.components.contains(name))
            .filter(is_removable)
            .cloned()
            .collect();
        world.remove_components_by_name(entity, &not_saved)?;
        entity
    } else {
        let spawned = if saved.spawned_at_runtime {
            world.spawn_at_runtime(&RUNTIME_WRITE, &saved.name, saved.uuid)
        } else {
            world.spawn_with_uuid(&saved.name, saved.uuid)
        };
        spawned.ok_or_else(|| Error::invalid("its UUID is not valid"))?
    };
    world.patch_components_json(entity, &saved.components, scope.filter())?;
    if scope == SaveScope::FastRestart
        && let Some(name) = world.get_mut::<Name>(entity)
    {
        name.name.clone_from(&saved.name);
    }
    world.restore_engine_state_json(entity, &saved.engine_state)
}

pub(super) fn restore_save(world: &mut World, save: SaveContents, persons: &LocalPersons) {
    for set in save.game_resources {
        set(world);
    }
    let saved: BTreeSet<Uuid> = save.entities.iter().map(|entity| entity.uuid).collect();
    for entity in covered_entities(world, save.scope) {
        let uuid = world.entities().uuid(entity);
        if uuid.is_some_and(|uuid| !saved.contains(&uuid)) {
            world.despawn(entity);
        }
    }
    for entity in &save.entities {
        if let Err(error) = restore_entity(world, entity, save.scope) {
            error!("Save game entity {}: {}", entity.uuid, error.message);
        }
    }
    if !save.entities.is_empty() {
        world.set_uuid_counter(save.uuid_counter);
    }
    restore_players(world, &save.players, persons);
    if save.scope == SaveScope::FastRestart
        && !save.game_state.is_empty()
        && let Some(state) = world.resource_mut::<GameState>()
    {
        state.current = save.game_state;
        state.pause = save.game_pause;
    }
    world.sync_transforms();
}

// Save slots

impl Runtime {
    /// The files of the player are not part of the play: a replay gets the recorded answers.
    pub(super) fn do_save_requests(&mut self, asked: &mut TickEndRequests) -> Vec<SaveResult> {
        let is_replay = self.replay.running().is_some();
        let is_host = self.world.entities().is_host();
        let only_host = || refused("only the host saves and loads a multiplayer game");
        let mut results = Vec::new();
        if !is_replay {
            for &slot in &asked.deletes {
                results.push(SaveResult {
                    slot,
                    operation: SaveSlotOperation::Delete,
                    outcome: self.delete_save(slot),
                });
            }
        }
        if let Some(slot) = asked.save.filter(|_| !is_replay) {
            let outcome = if !is_host {
                only_host()
            } else if asked.load == Some(slot) {
                // Saving would replace the very file the game asked to continue from.
                refused("this tick also loads the slot")
            } else {
                self.write_save(slot)
            };
            results.push(SaveResult {
                slot,
                operation: SaveSlotOperation::Save,
                outcome,
            });
        }
        if let Some(slot) = asked.load {
            if is_host && asked.scene.take().is_some() {
                warn!("LoadGameRequest for slot '{slot}' drops this tick's SceneLoadRequest");
            }
            if !is_replay {
                results.push(SaveResult {
                    slot,
                    operation: SaveSlotOperation::Load,
                    outcome: if is_host {
                        self.load_save(slot)
                    } else {
                        only_host()
                    },
                });
            }
        }
        results
    }

    pub(super) fn answer_save_requests(&mut self, results: &[SaveResult]) {
        if self.replay.running().is_some() {
            self.repeat_save_slot_answers();
            return;
        }
        for result in results {
            report_save_result(result);
            self.send_save_slots(Some(result));
        }
    }

    /// Tells the game which slots there are now, and what became of its last request.
    pub(super) fn send_save_slots(&mut self, answered: Option<&SaveResult>) {
        let mut update = SaveSlotsUpdateRequest {
            slots: self.list_save_slots(),
            ..SaveSlotsUpdateRequest::default()
        };
        if let Some(result) = answered {
            update.answered_slot = result.slot;
            update.operation = result.operation;
            if let Err(error) = &result.outcome {
                update.error.clone_from(&error.message);
            }
        }
        self.record_change(OutsideChange::Request {
            name: SaveSlotsUpdateRequest::NAME.to_owned(),
            fields: update.to_json(FieldFilter::Saved),
        });
        self.world.send_request(update);
    }

    /// Sends a request from outside the game and records it, so that a replay sends it too.
    pub fn send_recorded_request(&mut self, name: &str, fields: &Json) -> Result<()> {
        self.world.send_request_json(name, fields)?;
        self.record_change(OutsideChange::Request {
            name: name.to_owned(),
            fields: fields.clone(),
        });
        Ok(())
    }

    pub(super) fn list_save_slots(&self) -> Vec<SaveSlotItem> {
        let item = |path: &String| {
            let written = self.files.find_write_time(path)?;
            let written = written.duration_since(UNIX_EPOCH).ok()?;
            Some(SaveSlotItem {
                slot: slot_of_save_file(path)?,
                written_unix_sec: written.as_secs() as i64,
            })
        };
        let files = self.files.list_files("save://", SLOT_FILE_SUFFIX, false);
        files.iter().filter_map(item).collect()
    }

    fn delete_save(&self, slot: StringId) -> Result<()> {
        self.files.remove_file(&save_slot_path(slot)?)
    }

    fn write_save(&self, slot: StringId) -> Result<()> {
        let path = save_slot_path(slot)?;
        let Some(scene) = self.scene_path() else {
            return refused("no scene is loaded; a save names the scene to load again");
        };
        let save = save_game_to_json(&self.world, scene)?;
        self.files.write(&path, &save.to_canonical_text())
    }

    fn load_save(&mut self, slot: StringId) -> Result<()> {
        let path = save_slot_path(slot)?;
        let root = self.files.read_json(&path).context("save")?;
        let contents =
            save_game_from_json(root.clone(), &self.world, SaveScope::Game).context(&path)?;
        let scene = contents.scene.as_str().to_owned();
        let game_state = contents.game_state;
        // Not the scene's own code: a missing scene is a broken save, a missing slot is not.
        self.go_to_scene(Some(&scene), Some(contents))
            .map_err(|error| Error::invalid(error.context(&path).message))?;
        self.loaded_save = Some(root);
        if !game_state.is_empty() {
            self.world
                .send_request(GameStateChangeRequest { next: game_state });
        }
        Ok(())
    }

    // The player's own files

    /// Who owns this machine; made up the first time.
    pub(super) fn read_or_make_player_profile(&self) -> PersonId {
        if self.files.exists(PROFILE_PATH) {
            let problem = match self.files.read_json(PROFILE_PATH) {
                Ok(profile) => match PersonId::parse(profile.str_or("Person", "")) {
                    Some(person) => return person,
                    None => format!("'{PROFILE_PATH}' names no person"),
                },
                Err(error) => error.message,
            };
            warn!("This machine's player gets a new id: {problem}");
        }
        let person = PersonId(Uuid::new_random());
        let profile = json_object! { "Person": person.to_string() };
        self.write_player_file(PROFILE_PATH, &profile);
        person
    }

    fn write_player_file(&self, path: &str, root: &Json) {
        if let Err(error) = self.files.write(path, &root.to_canonical_text()) {
            error!("Writing '{path}' failed: {}", error.message);
        }
    }

    pub(super) fn load_player_settings(&mut self) {
        if !self.files.exists(SETTINGS_PATH) {
            return;
        }
        let read = self.files.read_json(SETTINGS_PATH);
        match read.and_then(PlayerSettings::from_json) {
            Ok(settings) => {
                self.settings_in_file = settings;
                self.put_settings_of_file();
            }
            Err(error) => warn!(
                "player settings '{SETTINGS_PATH}': {}; using the defaults",
                error.message
            ),
        }
    }

    fn put_settings_of_file(&mut self) {
        self.world
            .set_resource(self.settings_in_file.graphics.clone());
        self.world.set_resource(self.settings_in_file.sound.clone());
    }

    pub(super) fn write_player_settings_if_changed(&mut self) {
        let world = &self.world;
        let (Some(graphics), Some(sound)) = (
            world.resource::<GraphicsSettings>(),
            world.resource::<SoundSettings>(),
        ) else {
            return;
        };
        let chosen = PlayerSettings {
            graphics: graphics.clone(),
            sound: sound.clone(),
        };
        if chosen == self.settings_in_file {
            return;
        }
        if self.replay.running().is_some() {
            // The settings are the player's choice, not part of the play that a replay or rewind repeats.
            self.put_settings_of_file();
            return;
        }
        self.write_player_file(SETTINGS_PATH, &chosen.to_json());
        self.settings_in_file = chosen;
    }
}
