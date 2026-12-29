//! Shows over the head of a chaser what it is doing, and tells the goals when that changes.

use plana_ai::behavior::{AiController, BehaviorRuntime};
use plana_core::math::{Vec3, WorldPosition};
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_world::components::Transform;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::Entities;
use plana_world::world::params::{ResMut, Sender};
use plana_world::{Component, Reflect, Resource};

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

/// Showcase: what the HUD shows of a chaser
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct ChaserThoughts {
    #[field(transient, read_only)]
    pub patrolling: bool,
    #[field(transient, read_only)]
    pub searching: bool,
    #[field(transient, read_only)]
    pub chasing: bool,
    #[field(transient, read_only)]
    pub position: WorldPosition,
}

fn show_thoughts(
    entities: &Entities,
    mut minds: Query<(&AiController, &BehaviorRuntime, &mut ShownThoughts)>,
    bodies: Query<&Transform>,
    mut shown: ResMut<ChaserThoughts>,
    mut goals: Sender<ReachGoalRequest>,
) {
    *shown = ChaserThoughts::default();
    for (steers, behavior, thoughts) in &mut minds {
        let body = entities.resolve(&steers.controlled);
        let Some(place) = body.and_then(|body| bodies.get(body)) else {
            continue;
        };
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
        *shown = ChaserThoughts {
            patrolling: state == ChaserState::Patrol,
            searching,
            chasing,
            position: place.position.translated(Vec3::Y * thoughts.height_m),
        };
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<ShownThoughts>();
    types.resource::<ChaserThoughts>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .during_state(PlayState::Playing)
        .add(SystemStage::Gameplay, show_thoughts);
}
