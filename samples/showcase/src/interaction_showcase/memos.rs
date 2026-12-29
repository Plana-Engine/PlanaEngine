//! Notes lying in the level. What a memo says is an entry of the string table (content/localization); the HUD shows
//! it.

use plana_core::asset_path::SoundCuePath;
use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::interaction::InteractionMessage;
use plana_world::components::SoundPlayRequest;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::Entities;
use plana_world::world::params::{Messages, Sender};
use plana_world::{Component, Reflect};

use crate::play::PlayState;

/// Showcase: a note that the character using its read affordance reads
pub const READ: &str = "read";

#[derive(Clone, Debug, Reflect, Component)]
pub struct Memo {
    pub memo: StringId,
    pub read_sound: Option<SoundCuePath>,
}

/// Showcase: memos a character has read, in reading order
#[derive(Clone, Debug, Reflect, Component)]
pub struct MemoLog {
    pub read: Vec<StringId>,
}

impl MemoLog {
    pub fn add(&mut self, memo: StringId) {
        if !self.read.contains(&memo) {
            self.read.push(memo);
        }
    }
}

/// The key of the memo's text in the string table.
pub fn memo_text_key(memo: StringId) -> String {
    format!("memo.{memo}")
}

fn read_memos(
    entities: &Entities,
    interactions: Messages<InteractionMessage>,
    memos: Query<&Memo>,
    mut logs: Query<&mut MemoLog>,
    mut sounds: Sender<SoundPlayRequest>,
) {
    for interaction in interactions.iter() {
        if interaction.action.text() != READ {
            continue;
        }
        let memo = entities.resolve(&interaction.target);
        let memo = memo.and_then(|entity| memos.get(entity));
        let log = entities.resolve(&interaction.interactor);
        let log = log.and_then(|character| logs.get_mut(character));
        let (Some(memo), Some(log)) = (memo, log) else {
            continue;
        };
        log.add(memo.memo);
        if let Some(cue) = &memo.read_sound {
            sounds.send(SoundPlayRequest {
                cue: cue.clone(),
                emitter: Some(interaction.target),
                ..SoundPlayRequest::default()
            });
        }
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<Memo>();
    types.interaction_action(READ);
    types.component::<MemoLog>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .during_state(PlayState::Playing)
        .add(SystemStage::Gameplay, read_memos);
}
