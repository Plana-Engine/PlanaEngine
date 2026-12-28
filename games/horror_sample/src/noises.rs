use plana_ai::perception::NoiseRequest;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_physics::character::CharacterControllerRuntime;
use plana_world::components::Transform;
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::Entities;
use plana_world::world::params::Sender;
use plana_world::{Component, Reflect};

use crate::flow::HorrorState;

/// Horror sample: the character is heard (NoiseRequest) while it moves at MinSpeedMps or faster
#[derive(Clone, Debug, Reflect, Component)]
pub struct RunningNoise {
    #[field(default = 3.0, at_least = 0.0)]
    pub min_speed_mps: f32,
    #[field(default = 10.5, at_least = 0.0)]
    pub range_m: f32,
}

fn make_running_noise(
    entities: &Entities,
    characters: Query<(
        EntityId,
        &RunningNoise,
        &CharacterControllerRuntime,
        &Transform,
    )>,
    mut noises: Sender<NoiseRequest>,
) {
    for (entity, noise, character, place) in &characters {
        if character.speed_over_ground_mps >= noise.min_speed_mps {
            noises.send(NoiseRequest {
                source: entities.find_ref(entity),
                position: place.position,
                range_m: noise.range_m,
            });
        }
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<RunningNoise>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, make_running_noise)
        .only_in(HorrorState::Playing);
}
