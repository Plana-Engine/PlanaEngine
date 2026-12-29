//! Notes lying in the level. What a memo says is an entry of the string table (content/localization); the HUD shows
//! it.

use plana_core::asset_path::SoundCuePath;
use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::interaction::{InteractionMessage, InteractorRuntime};
use plana_gameplay::player::Players;
use plana_world::components::SoundPlayRequest;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::Entities;
use plana_world::world::params::{Messages, Sender};
use plana_world::{Component, Reflect, SystemParam, ViewModel};

use crate::play::PlayState;
use crate::play::hud::find_character;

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

/// The memo at which the player's character looks and which it has read. It takes the place of the prompt.
#[derive(SystemParam)]
pub struct MemoInHand<'w> {
    entities: &'w Entities,
    players: Players<'w>,
    readers: Query<'w, (&'static InteractorRuntime, &'static MemoLog)>,
    memos: Query<'w, &'static Memo>,
}
impl MemoInHand<'_> {
    pub fn find(&self) -> Option<StringId> {
        let (focus, log) = self.readers.get(find_character(&self.players)?)?;
        let memo = self.memos.get(self.entities.resolve(&focus.focused)?)?.memo;
        log.read.contains(&memo).then_some(memo)
    }
}

/// Showcase: the memo that the player reads
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct MemoViewModel {
    /// While the player keeps looking at a memo they read
    pub shown: bool,
    pub text: String,
}

fn view_memo(memo: MemoInHand) -> MemoViewModel {
    let memo = memo.find();
    MemoViewModel {
        shown: memo.is_some(),
        text: memo.map(memo_text_key).unwrap_or_default(),
    }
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
    types.view_model(view_memo);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .during_state(PlayState::Playing)
        .add(SystemStage::Gameplay, read_memos);
}
