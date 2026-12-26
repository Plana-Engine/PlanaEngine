//! `games/horror_sample/src/Doors.cpp` and its header, to compare how the two read.

use plana_ecs::angle::Degrees;
use plana_ecs::asset_path::SoundCuePath;
use plana_ecs::components::{SoundPlayRequest, Transform};
use plana_ecs::entity::EntityRef;
use plana_ecs::math::{Quat, Vec3};
use plana_ecs::scheduler::Scheduler;
use plana_ecs::string_id::StringId;
use plana_ecs::system::{System, SystemStage};
use plana_ecs::view::{Comp, CompMut, each};
use plana_ecs::world::params::{Messages, Sender};
use plana_ecs::world::{Entities, World};
use plana_ecs::{Component, Reflect};

use crate::engine::{
    Availability, Interactable, InteractionMessage, InteractionOverrideItem, InteractorAffordances, InteractorRuntime,
    KeyRing, MoverMoveRequest, NoiseRequest,
};

pub const OPEN_DOOR: &str = "open";
pub const CLOSE_DOOR: &str = "close";

/// Horror sample hinged door (a KinematicMover with its origin on the hinge): open and close affordances swing it;
/// with a RequiredKey it stays shut until the user carries that key.
#[derive(Clone, Debug, Reflect, Component)]
pub struct Door {
    pub required_key: StringId,
    #[field(default = Degrees(100.0))]
    pub open_angle_deg: Degrees,
    pub open_sound: SoundCuePath,
    pub close_sound: SoundCuePath,
    pub locked_sound: SoundCuePath,
    #[field(default = 4.5, at_least = 0.0)]
    pub noise_range_m: f32,
    #[field(read_only)]
    pub unlocked: bool,
    #[field(read_only)]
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
        self.required_key.is_empty() || self.unlocked || ring.is_some_and(|ring| ring.has(self.required_key))
    }

    /// `None` when the action does nothing.
    pub fn apply(&mut self, action: StringId, ring: Option<&KeyRing>) -> Option<DoorChange> {
        match (action.text(), self.open) {
            (OPEN_DOOR, false) if !self.can_operate(ring) => Some(DoorChange::Locked),
            (OPEN_DOOR, false) => {
                self.unlocked |= !self.required_key.is_empty();
                self.open = true;
                Some(DoorChange::Opened)
            }
            (CLOSE_DOOR, true) => {
                self.open = false;
                Some(DoorChange::Closed)
            }
            _ => None,
        }
    }

    pub fn sync_affordances(&self, interactable: &mut Interactable) {
        let shown_if = |shown| {
            if shown { Availability::Available } else { Availability::Hidden }
        };
        interactable.set_availability(OPEN_DOOR, shown_if(!self.open));
        interactable.set_availability(CLOSE_DOOR, shown_if(self.open));
    }

    /// The move that takes the door to its pose: turned by `open_angle_deg` while open, at rest otherwise.
    pub fn make_move(&self, mover: EntityRef) -> MoverMoveRequest {
        let angle = if self.open { self.open_angle_deg } else { Degrees(0.0) };
        MoverMoveRequest {
            mover,
            rotation_offset: Quat::angle_axis(angle.0.to_radians(), Vec3::UP),
            ..Default::default()
        }
    }
}

fn evaluate_door_affordances(
    entities: &Entities,
    doors: Comp<Door>,
    rings: Comp<KeyRing>,
    interactors: Comp<InteractorRuntime>,
    mut affordances: CompMut<InteractorAffordances>,
) {
    each((rings, interactors, &mut affordances), |_, (ring, interactor, affordances)| {
        affordances.target = interactor.candidate;
        affordances.overrides.clear();
        let Some(door) = entities.resolve(&interactor.candidate).and_then(|entity| doors.get(entity)) else {
            return;
        };
        if !door.open && !door.unlocked && !door.required_key.is_empty() && ring.has(door.required_key) {
            affordances.overrides.push(InteractionOverrideItem {
                action: StringId::new(OPEN_DOOR),
                availability: Availability::Available,
                prompt: "prompt.unlock_door".into(),
                ..Default::default()
            });
        }
    });
}

#[allow(clippy::too_many_arguments)]
fn use_doors(
    entities: &Entities,
    interactions: Messages<InteractionMessage>,
    rings: Comp<KeyRing>,
    transforms: Comp<Transform>,
    mut doors: CompMut<Door>,
    mut interactables: CompMut<Interactable>,
    mut moves: Sender<MoverMoveRequest>,
    mut sounds: Sender<SoundPlayRequest>,
    mut noises: Sender<NoiseRequest>,
) {
    for &InteractionMessage { interactor: user, target, action } in interactions.iter() {
        let Some(entity) = entities.resolve(&target) else {
            continue;
        };
        let Some(door) = doors.get_mut(entity) else {
            continue;
        };
        let ring = entities.resolve(&user).and_then(|user| rings.get(user));
        let Some(change) = door.apply(action, ring) else {
            continue;
        };

        let sound = match change {
            DoorChange::Opened => &door.open_sound,
            DoorChange::Closed => &door.close_sound,
            DoorChange::Locked => &door.locked_sound,
        };
        if sound.is_set() {
            sounds.send(SoundPlayRequest { cue: sound.clone(), emitter: target, ..Default::default() });
        }
        if let Some(place) = transforms.get(entity) {
            noises.send(NoiseRequest { source: user, position: place.position, range_m: door.noise_range_m });
        }
        if change == DoorChange::Locked {
            continue;
        }
        if let Some(interactable) = interactables.get_mut(entity) {
            door.sync_affordances(interactable);
        }
        moves.send(door.make_move(target));
    }
}

pub fn register_door_components(world: &mut World) {
    world.register::<Door>();
}

pub fn add_door_systems(systems: &mut Scheduler) -> plana_ecs::error::Result<()> {
    systems.add(
        System::new("horror_sample.evaluate_door_affordances", SystemStage::Gameplay, evaluate_door_affordances)
            .only_in("HorrorState", "Playing")
            .before("gameplay.interaction"),
    )?;
    systems
        .add(System::new("horror_sample.use_doors", SystemStage::Gameplay, use_doors).only_in("HorrorState", "Playing"))
}
