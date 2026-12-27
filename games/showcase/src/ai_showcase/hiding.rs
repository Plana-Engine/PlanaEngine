//! A wardrobe is a hiding spot: a sensor that fills its inside, with a door. A player inside with the door shut is out
//! of the chaser's sight, and the chaser catches only what it sees, so it walks past. But a chaser that saw the player
//! in there goes back, opens the door and catches them, until nobody is inside.

use plana_ai::behavior::{AiController, BehaviorRuntime};
use plana_ai::perception::{Perceivable, PerceptionRuntime};
use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::interaction::InteractRequest;
use plana_physics::components::SensorRuntime;
use plana_world::components::Transform;
use plana_world::entity::{EntityId, EntityRef};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::Entities;
use plana_world::world::params::Sender;
use plana_world::{Component, Reflect};

use crate::ai_showcase::chaser::{
    Chaser, ChaserState, horizontal_distance_m, open_doors_for_chaser,
};
use crate::interaction_showcase::doors::{Door, OPEN};
use crate::play::PlayState;
use crate::play::goals::ReachGoalRequest;

/// Showcase: a wardrobe's inside (a sensor). A chaser that saw a player in it opens its Door when near.
///
/// It faces out through its door (local -Z).
#[derive(Clone, Debug, Reflect, Component)]
pub struct HidingSpot {
    pub door: EntityRef,
    #[field(default = 2.2, at_least = 0.0)]
    pub open_reach_m: f32,
    /// How far in front of it the chaser waits, out of the door's swing
    #[field(default = 1.8, at_least = 0.0)]
    pub front_m: f32,
    #[field(transient, read_only)]
    pub seen_inside_by: EntityRef,
}

impl HidingSpot {
    pub fn is_opened_by(&self, state: ChaserState, distance_m: f64) -> bool {
        state != ChaserState::Patrol && distance_m <= f64::from(self.open_reach_m)
    }
}

#[allow(clippy::too_many_arguments)]
fn search_hiding_spots(
    entities: &Entities,
    mut spots: Query<(&mut HidingSpot, &SensorRuntime, &Transform)>,
    mut chasers: Query<(EntityId, &AiController, &mut Chaser, &BehaviorRuntime)>,
    bodies: Query<(&Transform, &PerceptionRuntime)>,
    perceivables: Query<&Perceivable>,
    doors: Query<&Door>,
    mut interactions: Sender<InteractRequest>,
    mut goals: Sender<ReachGoalRequest>,
) {
    for (spot, sensor, place) in &mut spots {
        let is_hiding = |character: &EntityRef| {
            let character = entities.resolve(character);
            character.is_some_and(|character| perceivables.get(character).is_some())
        };
        if !sensor.inside.iter().any(is_hiding) {
            spot.seen_inside_by = EntityRef::default();
            continue;
        }
        let spot_door = entities.resolve(&spot.door);
        if spot_door
            .and_then(|door| doors.get(door))
            .is_some_and(|door| !door.open)
        {
            goals.send(ReachGoalRequest::of("hide"));
        }

        let sees_into = |body: &EntityRef| {
            let senses = entities
                .resolve(body)
                .and_then(|body| Some(bodies.get(body)?.1));
            senses.is_some_and(|senses| {
                entities.resolve(&senses.seen).is_some() && sensor.inside.contains(&senses.seen)
            })
        };
        let seeing = chasers
            .iter()
            .find(|(_, steers, ..)| sees_into(&steers.controlled))
            .map(|(controller, ..)| entities.make_ref(controller));
        if let Some(chaser) = seeing {
            spot.seen_inside_by = chaser;
        }

        let hunter = entities.resolve(&spot.seen_inside_by);
        let Some((_, steers, chaser, behavior)) = hunter.and_then(|hunter| chasers.get_mut(hunter))
        else {
            continue;
        };
        let body = entities.resolve(&steers.controlled);
        let door = entities.resolve(&spot.door);
        let (Some((body, _)), Some(door)) = (
            body.and_then(|body| bodies.get(body)),
            door.and_then(|door| doors.get(door)),
        ) else {
            continue;
        };
        if seeing.is_none() {
            // Steps toward the inside only once the door is open.
            let ahead_m = if door.open { 0.0 } else { spot.front_m };
            chaser.last_known_position = place.position.translated(place.forward() * ahead_m);
        }
        let distance_m = horizontal_distance_m(body.position, place.position);
        if !door.open && spot.is_opened_by(ChaserState::of(behavior.state), distance_m) {
            interactions.send(InteractRequest {
                interactor: steers.controlled,
                target: spot.door,
                action: Some(StringId::new(OPEN)),
                ..InteractRequest::default()
            });
        }
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<HidingSpot>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::PrePhysics, search_hiding_spots)
        .after(open_doors_for_chaser)
        .only_in(PlayState::Playing);
}
