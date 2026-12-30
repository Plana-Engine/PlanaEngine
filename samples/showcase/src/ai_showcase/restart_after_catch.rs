//! What follows a catch: after a short pause the last checkpoint loads, or the level starts again.

use plana_gameplay::game::GameSystems;
use plana_gameplay::game_state::{SceneLoadRequest, state_name};
use plana_gameplay::save_game::{LoadGameRequest, SaveSlotOperation, SaveSlotResultMessage};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Messages, Res, Sender};

use crate::ai_showcase::chaser::Chaser;
use crate::play::PlayState;
use crate::play::checkpoints::{Checkpoint, checkpoint_slot};

fn restart_after_catch(
    time: Res<FixedTime>,
    checkpoint: Res<Checkpoint>,
    save_results: Messages<SaveSlotResultMessage>,
    mut chasers: Query<&mut Chaser>,
    mut scenes: Sender<SceneLoadRequest>,
    mut saves: Sender<LoadGameRequest>,
) {
    let has_load_failed = save_results.iter().any(|result| {
        result.operation == SaveSlotOperation::Load
            && result.slot == checkpoint_slot()
            && !result.succeeded()
    });
    let mut is_time = has_load_failed;
    for chaser in &mut chasers {
        is_time |= chaser.restart_timer.tick(time.delta_sec);
    }
    if !is_time {
        return;
    }
    if checkpoint.reached && !has_load_failed {
        saves.send(LoadGameRequest {
            slot: checkpoint_slot(),
        });
    } else {
        scenes.send(SceneLoadRequest {
            next_state: Some(state_name(PlayState::Playing)),
            ..SceneLoadRequest::default()
        });
    }
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .during_state(PlayState::Caught)
        .add(SystemStage::Gameplay, restart_after_catch);
}
