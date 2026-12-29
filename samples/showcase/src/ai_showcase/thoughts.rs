//! Tells the goals when a chaser starts something else, and the HUD what to show over its head.

use plana_ai::behavior::{AiController, BehaviorRuntime};
use plana_core::math::{Vec3, WorldPosition};
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_world::components::Transform;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::Entities;
use plana_world::world::params::Sender;
use plana_world::{Component, Reflect, ViewModel};

use crate::ai_showcase::chaser::ChaserState;
use crate::play::PlayState;
use crate::play::goals::ReachGoalRequest;

/// Showcase: shows the state of the behavior over the head of the body it steers
#[derive(Clone, Debug, Reflect, Component)]
pub struct ShownThoughts {
    #[field(default = 2.1)]
    pub height_m: f32,
    #[field(transient, read_only)]
    pub chasing: bool,
    #[field(transient, read_only)]
    pub searching: bool,
}

fn notice_thoughts(
    mut minds: Query<(&BehaviorRuntime, &mut ShownThoughts)>,
    mut goals: Sender<ReachGoalRequest>,
) {
    for (behavior, thoughts) in &mut minds {
        let state = ChaserState::of(behavior.state);
        let (chasing, searching) = (state == ChaserState::Chase, state == ChaserState::Search);
        if chasing && !thoughts.chasing {
            goals.send(ReachGoalRequest::of("be_seen"));
        }
        if searching && !thoughts.searching {
            let goal = if thoughts.chasing {
                "get_away"
            } else {
                "be_heard"
            };
            goals.send(ReachGoalRequest::of(goal));
        }
        (thoughts.chasing, thoughts.searching) = (chasing, searching);
    }
}

/// Showcase: what the HUD shows of a chaser
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct ChaserThoughtsViewModel {
    pub patrolling: bool,
    pub searching: bool,
    pub chasing: bool,
    pub position: WorldPosition,
}

fn view_chaser_thoughts(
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
    types.component::<ShownThoughts>();
    types.view_model(view_chaser_thoughts);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .during_state(PlayState::Playing)
        .add(SystemStage::Gameplay, notice_thoughts);
}
