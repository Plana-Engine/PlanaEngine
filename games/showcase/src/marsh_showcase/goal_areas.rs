//! Places that the player has to walk to.

use plana_core::math::Vec3;
use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::player::Players;
use plana_world::components::{GlobalTransform, Transform};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::Sender;
use plana_world::{Component, Reflect};

use crate::play::PlayState;
use crate::play::goals::ReachGoalRequest;

/// Marsh showcase: a player's character inside this box reaches the goal
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct GoalArea {
    pub goal: StringId,
    /// From the middle to the sides of the box
    #[field(default = Vec3::splat(1.0), at_least = 0.0)]
    pub half_extents_m: Vec3,
}

fn reach_goals_by_place(
    players: Players,
    places: Query<&GlobalTransform>,
    areas: Query<(&GoalArea, &GlobalTransform)>,
    mut reached: Sender<ReachGoalRequest>,
) {
    let characters = players
        .iter()
        .filter_map(|(_, player)| places.get(players.controlled_by(player)?));
    for character in characters {
        for (area, place) in &areas {
            let inside = place.inverse_transform_point3(character.position);
            if inside.abs().cmple(area.half_extents_m).all() {
                let goal = area.goal;
                reached.send(ReachGoalRequest { goal });
            }
        }
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<GoalArea>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .during_state(PlayState::Playing)
        .add(SystemStage::Gameplay, reach_goals_by_place);
}
