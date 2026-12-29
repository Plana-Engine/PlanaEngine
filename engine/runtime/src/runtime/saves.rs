use std::time::UNIX_EPOCH;

use log::{error, info, warn};
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::reflect::{FieldFilter, NamedEnum, Reflect};
use plana_core::string_id::StringId;
use plana_gameplay::game_state::GameStateChangeRequest;
use plana_gameplay::save_game::{
    SLOT_FILE_SUFFIX, SaveScope, SaveSlotItem, SaveSlotOperation, SaveSlotResultMessage,
    SaveSlotsUpdateRequest, Saved, save_game_from_json, save_game_to_json, save_slot_path,
    slot_of_save_file,
};
use plana_world::world::{ParkedEntities, World};

use super::Runtime;
use super::tick::TickEndRequests;
use crate::recording::OutsideChange;

pub(super) struct SaveResult {
    slot: StringId,
    operation: SaveSlotOperation,
    outcome: Result<()>,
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

impl Runtime {
    /// The files of the player are not part of the play: a replay gets the recorded answers.
    pub(super) fn do_save_requests(&mut self, asked: &mut TickEndRequests) -> Vec<SaveResult> {
        let is_replay = self.replay.running().is_some();
        let is_host = self.world.entities().is_host();
        let only_host = || {
            Err(Error::refused(
                "only the host saves and loads a multiplayer game",
            ))
        };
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
                Err(Error::refused("this tick also loads the slot"))
            } else {
                let is_saved =
                    |world: &World, parked: &ParkedEntities| world.are_any_with::<Saved>(parked);
                self.with_level_where(is_saved, |runtime| runtime.write_save(slot))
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
        let update = SaveSlotsUpdateRequest {
            slots: self.list_save_slots(),
            result: answered.map(|answered| SaveSlotResultMessage {
                slot: answered.slot,
                operation: answered.operation,
                error: answered
                    .outcome
                    .as_ref()
                    .err()
                    .map(|error| error.message.clone()),
            }),
        };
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
            return Err(Error::refused(
                "no scene is loaded; a save names the scene to load again",
            ));
        };
        let save = save_game_to_json(&self.world, scene)?;
        self.files.write(&path, &save.to_canonical_text())
    }

    fn load_save(&mut self, slot: StringId) -> Result<()> {
        let path = save_slot_path(slot)?;
        let root = self.files.read_json(&path).context("save")?;
        let contents =
            save_game_from_json(root.clone(), &self.world, SaveScope::Game).context(&path)?;
        let scene = contents.scene.clone();
        let game_state = contents.game_state;
        // Not the scene's own code: a missing scene is a broken save, a missing slot is not.
        self.go_to_scene(scene.as_deref(), Some(contents), 0)
            .map_err(|error| Error::invalid(error.context(&path).message))?;
        self.loaded_save = Some(root);
        if let Some(next) = game_state {
            self.world.send_request(GameStateChangeRequest { next });
        }
        Ok(())
    }
}
