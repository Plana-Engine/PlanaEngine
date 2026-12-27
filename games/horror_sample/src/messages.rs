//! What happens in a round: the system that sees it writes a message, and every system that cares reads it without the
//! writer knowing them.

use plana_core::string_id::StringId;
use plana_gameplay::game::GameTypes;
use plana_world::Reflect;
use plana_world::entity::EntityRef;
use plana_world::world::Message;

/// Horror sample: a character picked up a key
#[derive(Clone, Debug, Reflect)]
pub struct KeyPickedUpMessage {
    pub character: EntityRef,
    pub key: StringId,
}
impl Message for KeyPickedUpMessage {}

/// Horror sample: a character read a memo
#[derive(Clone, Debug, Reflect)]
pub struct MemoReadMessage {
    pub character: EntityRef,
    pub memo: StringId,
    pub first_time: bool,
}
impl Message for MemoReadMessage {}

/// Horror sample: the chaser caught a player character
#[derive(Clone, Debug, Reflect)]
pub struct PlayerCaughtMessage {
    pub chaser: EntityRef,
    pub character: EntityRef,
}
impl Message for PlayerCaughtMessage {}

/// Horror sample: a player character came into an exit zone
#[derive(Clone, Debug, Reflect)]
pub struct PlayerEscapedMessage {
    pub character: EntityRef,
}
impl Message for PlayerEscapedMessage {}

pub fn register_types(types: &mut GameTypes) {
    types.message::<KeyPickedUpMessage>();
    types.message::<MemoReadMessage>();
    types.message::<PlayerCaughtMessage>();
    types.message::<PlayerEscapedMessage>();
}
