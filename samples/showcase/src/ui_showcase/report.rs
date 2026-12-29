//! The Model of the results screen: the `Report` lies in the scene, and a game fills it when its round ends.

use plana_core::string_id::StringId;
use plana_gameplay::game::GameTypes;
use plana_world::{Component, Reflect};

/// UI showcase: a line of the results
#[derive(Clone, Debug, Reflect)]
pub struct ReportLine {
    /// Its text is the key report.<Name>
    pub name: StringId,
    pub amount: u32,
    pub record: bool,
}

/// UI showcase: the results of a round
#[derive(Clone, Debug, Reflect, Component)]
pub struct Report {
    pub lines: Vec<ReportLine>,
    pub score: u32,
    /// Its text is the key grade.<Grade>
    pub grade: StringId,
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<Report>();
}
