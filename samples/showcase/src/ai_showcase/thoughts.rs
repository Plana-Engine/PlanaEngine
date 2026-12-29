//! Tells the goals when a chaser starts something else, and the HUD what to show over its head.

use plana_ai::behavior::BehaviorRuntime;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::Sender;
use plana_world::{Component, Reflect};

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

pub fn register_types(types: &mut GameTypes) {
    types.component::<ShownThoughts>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .during_state(PlayState::Playing)
        .add(SystemStage::Gameplay, notice_thoughts);
}
