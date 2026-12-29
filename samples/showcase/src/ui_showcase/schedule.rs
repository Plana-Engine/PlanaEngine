//! The Model of the schedule: its events.

use plana_core::string_id::StringId;
use plana_gameplay::game::GameTypes;
use plana_world::{Component, Reflect};

/// UI showcase: an event on the board
#[derive(Clone, Debug, Reflect, Component)]
pub struct ScheduledEvent {
    pub order: u32,
    /// Four digits
    pub time: String,
    /// Its text is the key event.<Event>
    pub event: StringId,
    pub channel: u32,
    /// Its text is the key remark.<Remark>
    pub remark: StringId,
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<ScheduledEvent>();
}
