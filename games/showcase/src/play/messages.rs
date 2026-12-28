//! What happens in a round: the system that sees it writes a message, and every system that cares reads it without the
//! writer knowing them.

use plana_core::string_id::StringId;
use plana_gameplay::game::GameTypes;
use plana_world::Reflect;
use plana_world::entity::EntityRef;
use plana_world::world::Message;

/// Showcase: a character picked up a key
#[derive(Clone, Debug, Reflect)]
pub struct KeyPickedUpMessage {
    pub character: EntityRef,
    pub key: StringId,
}
impl Message for KeyPickedUpMessage {}

/// Showcase: the chaser caught a player character
#[derive(Clone, Debug, Reflect)]
pub struct PlayerCaughtMessage {
    pub chaser: EntityRef,
    pub character: EntityRef,
}
impl Message for PlayerCaughtMessage {}

/// Showcase: a player character came into an exit zone
#[derive(Clone, Debug, Reflect)]
pub struct ExitReachedMessage {
    pub character: EntityRef,
}
impl Message for ExitReachedMessage {}

pub fn register_types(types: &mut GameTypes) {
    types.message::<KeyPickedUpMessage>();
    types.message::<PlayerCaughtMessage>();
    types.message::<ExitReachedMessage>();
}
