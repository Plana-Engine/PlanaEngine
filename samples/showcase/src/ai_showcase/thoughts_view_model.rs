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
    let mut shown = ChaserThoughtsViewModel::default();
    for (steers, behavior, thoughts) in &minds {
        let body = entities.resolve(&steers.controlled);
        let Some(place) = body.and_then(|body| bodies.get(body)) else {
            continue;
        };
        let state = ChaserState::of(behavior.state);
        shown = ChaserThoughtsViewModel {
            patrolling: state == ChaserState::Patrol,
            searching: state == ChaserState::Search,
            chasing: state == ChaserState::Chase,
            position: place.position.translated(Vec3::Y * thoughts.height_m),
        };
    }
    shown
}

pub fn register_types(types: &mut GameTypes) {
    types.view_model(chaser_thoughts_view_model);
}
