//! Hinged doors that the player and the chaser open and close; the chaser hears one used, a locked handle too. A door
//! is a `KinematicMover` whose origin sits on its hinge: opening turns it about its up axis and swings its local -Z
//! side away.

use plana_ai::perception::NoiseRequest;
use plana_core::angle::Degrees;
use plana_core::asset_path::SoundCuePath;
use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::interaction::{
    Interactable, InteractionAvailability, InteractionMessage, InteractionOverrideItem,
    InteractorOverrides, InteractorRuntime,
};
use plana_gameplay::kinematic_mover::{KinematicMoverRuntime, MoverMoveRequest};
use plana_physics::components::Collider;
use plana_world::components::{GlobalTransform, SoundPlayRequest};
use plana_world::entity::EntityRef;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::Entities;
use plana_world::world::params::{Messages, Sender};
use plana_world::{Component, Reflect, SystemParam};

use crate::interaction_showcase::keys::KeyRing;
use crate::play::PlayState;
use crate::play::goals::ReachGoalRequest;

/// The interaction affordances of doors and drawers.
pub const OPEN: &str = "open";
pub const CLOSE: &str = "close";

pub fn offer_open_or_close(interactable: &mut Interactable, is_open: bool) {
    let (offered, hidden) = if is_open {
        (CLOSE, OPEN)
    } else {
        (OPEN, CLOSE)
    };
    let mut set = |action, availability| {
        interactable.set_availability(StringId::new(action), availability);
    };
    set(offered, InteractionAvailability::Available);
    set(hidden, InteractionAvailability::Hidden);
}

/// Showcase: a hinged door (a KinematicMover with its origin on the hinge): open and close affordances swing it;
/// with a RequiredKey it stays shut until the user carries that key
#[derive(Clone, Debug, Reflect, Component)]
pub struct Door {
    /// Opened with it once, the door stays unlocked; empty = no lock
    pub required_key: Option<StringId>,
    #[field(default = Degrees(100.0))]
    pub open_angle_deg: Degrees,
    pub open_sound: Option<SoundCuePath>,
    pub close_sound: Option<SoundCuePath>,
    pub locked_sound: Option<SoundCuePath>,
    #[field(default = 4.5, at_least = 0.0)]
    pub noise_range_m: f32,
    #[field(transient, read_only)]
    pub unlocked: bool,
    #[field(transient, read_only)]
    pub open: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DoorChange {
    Opened,
    Closed,
    Locked,
}

impl Door {
    pub fn can_operate(&self, ring: Option<&KeyRing>) -> bool {
        self.unlocked
            || (self.required_key).is_none_or(|key| ring.is_some_and(|ring| ring.has(key)))
    }

    /// `None` when the action does nothing.
    pub fn apply(&mut self, action: StringId, ring: Option<&KeyRing>) -> Option<DoorChange> {
        match (action.text(), self.open) {
            (OPEN, false) if !self.can_operate(ring) => Some(DoorChange::Locked),
            (OPEN, false) => {
                self.unlocked |= self.required_key.is_some();
                self.open = true;
                Some(DoorChange::Opened)
            }
            (CLOSE, true) => {
                self.open = false;
                Some(DoorChange::Closed)
            }
            _ => None,
        }
    }

    /// The move that takes the door to its pose: turned by `open_angle_deg` while open, at rest otherwise.
    pub fn make_move(&self, mover: EntityRef) -> MoverMoveRequest {
        let angle = if self.open {
            self.open_angle_deg
        } else {
            Degrees(0.0)
        };
        MoverMoveRequest {
            mover,
            rotation_offset: Quat::from_axis_angle(Vec3::Y, angle.0.to_radians()),
            ..MoverMoveRequest::default()
        }
    }
}

/// A character with the key of a locked door reads "unlock" instead of "open".
fn evaluate_door_affordances(
    entities: &Entities,
    doors: Query<&Door>,
    mut users: Query<(&KeyRing, &InteractorRuntime, &mut InteractorOverrides)>,
) {
    for (ring, interactor, affordances) in &mut users {
        affordances.target = interactor.candidate;
        affordances.overrides.clear();
        let door = entities.resolve(&interactor.candidate);
        let Some(door) = door.and_then(|entity| doors.get(entity)) else {
            continue;
        };
        if !door.open && !door.can_operate(None) && door.can_operate(Some(ring)) {
            affordances.overrides.push(InteractionOverrideItem {
                action: StringId::new(OPEN),
                availability: Some(InteractionAvailability::Available),
                prompt: "prompt.unlock_door".into(),
                ..InteractionOverrideItem::default()
            });
        }
    }
}

/// The middle of the doorway that the door fills when shut. Its origin, the hinge, stands against the wall to one side.
fn doorway_center(
    place: &GlobalTransform,
    panel: &Collider,
    mover: &KinematicMoverRuntime,
) -> WorldPosition {
    let to_shut = mover.stand.map_or(Quat::IDENTITY, |stand| {
        stand.left.rotation.inverse() * stand.rest.rotation
    });
    place.transform_point3(to_shut * panel.local_offset_m)
}

#[derive(SystemParam)]
pub(crate) struct DoorRequests<'w> {
    moves: Sender<'w, MoverMoveRequest>,
    sounds: Sender<'w, SoundPlayRequest>,
    noises: Sender<'w, NoiseRequest>,
    goals: Sender<'w, ReachGoalRequest>,
}

pub(crate) fn use_doors(
    entities: &Entities,
    interactions: Messages<InteractionMessage>,
    rings: Query<&KeyRing>,
    mut doors: Query<(
        &mut Door,
        &GlobalTransform,
        &Collider,
        &KinematicMoverRuntime,
        Option<&mut Interactable>,
    )>,
    mut requests: DoorRequests,
) {
    for interaction in interactions.iter() {
        let door = entities.resolve(&interaction.target);
        let door = door.and_then(|entity| doors.get_mut(entity));
        let Some((door, place, panel, mover, interactable)) = door else {
            continue;
        };
        let user = entities.resolve(&interaction.interactor);
        let ring = user.and_then(|user| rings.get(user));
        let Some(change) = door.apply(interaction.action, ring) else {
            continue;
        };

        let sound = match change {
            DoorChange::Opened => &door.open_sound,
            DoorChange::Closed => &door.close_sound,
            DoorChange::Locked => &door.locked_sound,
        };
        if let Some(cue) = sound {
            requests.sounds.send(SoundPlayRequest {
                cue: cue.clone(),
                emitter: Some(interaction.target),
                ..SoundPlayRequest::default()
            });
        }
        requests.noises.send(NoiseRequest {
            source: Some(interaction.interactor),
            position: doorway_center(place, panel, mover),
            range_m: door.noise_range_m,
        });
        if change == DoorChange::Locked {
            continue;
        }
        if door.unlocked {
            requests.goals.send(ReachGoalRequest::of("unlock_door"));
        }
        if let Some(interactable) = interactable {
            offer_open_or_close(interactable, door.open);
        }
        requests.moves.send(door.make_move(interaction.target));
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<Door>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, evaluate_door_affordances)
        .before("gameplay.step_interactions")
        .only_in(PlayState::Playing);
    systems
        .add(SystemStage::Gameplay, use_doors)
        .only_in(PlayState::Playing);
}
