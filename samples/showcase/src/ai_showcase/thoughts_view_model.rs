//! What a screen shows of a chaser. The rules are in `thoughts`.

use plana_ai::behavior::{AiController, BehaviorRuntime};
use plana_core::math::{Vec3, WorldPosition};
use plana_gameplay::game::GameTypes;
use plana_world::components::Transform;
use plana_world::query::Query;
use plana_world::world::Entities;
use plana_world::{Reflect, ViewModel};

use crate::ai_showcase::chaser::ChaserState;
use crate::ai_showcase::thoughts::ShownThoughts;

/// Showcase: what the HUD shows of a chaser
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct ChaserThoughtsViewModel {
    pub patrolling: bool,
    pub searching: bool,
    pub chasing: bool,
    pub position: WorldPosition,
}

fn chaser_thoughts_view_model(
    entities: &Entities,
    minds: Query<(&AiController, &BehaviorRuntime, &ShownThoughts)>,
    bodies: Query<&Transform>,
) -> ChaserThoughtsViewModel {
    let shown = minds.iter().find_map(|(steers, behavior, thoughts)| {
        let place = bodies.get(entities.resolve(&steers.controlled)?)?;
        let state = ChaserState::of(behavior.state);
        Some(ChaserThoughtsViewModel {
            patrolling: state == ChaserState::Patrol,
            searching: state == ChaserState::Search,
            chasing: state == ChaserState::Chase,
            position: place.position.translated(Vec3::Y * thoughts.height_m),
        })
    });
    shown.unwrap_or_default()
}

pub fn register_types(types: &mut GameTypes) {
    types.view_model(chaser_thoughts_view_model);
}
