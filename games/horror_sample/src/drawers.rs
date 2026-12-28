//! Drawers the player pulls out and pushes back. A drawer is a `KinematicMover` whose origin sits in the middle of its
//! top face; opening slides it toward its front (local -Z).

use plana_core::asset_path::{PrefabPath, SoundCuePath};
use plana_core::math::{Quat, Vec3};
use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::interaction::{InteractionMessage, Offers};
use plana_gameplay::kinematic_mover::{KinematicMoverRuntime, MoverMoveRequest, MoverStand};
use plana_world::components::SoundPlayRequest;
use plana_world::entity::EntityRef;
use plana_world::prefab::SpawnOptions;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::world::params::{Messages, Sender};
use plana_world::world::{Commands, Entities};
use plana_world::{Component, Reflect};

use crate::doors::{CLOSE, OPEN, use_doors};
use crate::flow::HorrorState;

/// Horror sample drawer (a KinematicMover with its origin in the middle of its top face): open and close affordances
/// slide it; its Contents appear the first time it opens
#[derive(Clone, Debug, Reflect, Component)]
pub struct Drawer {
    #[field(default = 0.4, at_least = 0.0)]
    pub open_distance_m: f32,
    /// Appears where the origin of the open drawer is, as an item like any other
    pub contents: Option<PrefabPath>,
    pub slide_sound: Option<SoundCuePath>,
    #[field(transient, read_only)]
    pub open: bool,
    #[field(transient, read_only)]
    pub opened_before: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum DrawerChange {
    OpenedFirstTime,
    Opened,
    Closed,
}

impl Drawer {
    /// `None` when the action does nothing.
    pub fn apply(&mut self, action: StringId) -> Option<DrawerChange> {
        match (action.text(), self.open) {
            (OPEN, false) => {
                self.open = true;
                if std::mem::replace(&mut self.opened_before, true) {
                    Some(DrawerChange::Opened)
                } else {
                    Some(DrawerChange::OpenedFirstTime)
                }
            }
            (CLOSE, true) => {
                self.open = false;
                Some(DrawerChange::Closed)
            }
            _ => None,
        }
    }

    /// From the rest position to where the drawer is now, for one that rests at this rotation.
    fn offset_m(&self, rest_rotation: Quat) -> Vec3 {
        if self.open {
            rest_rotation * Vec3::NEG_Z * self.open_distance_m
        } else {
            Vec3::ZERO
        }
    }

    /// The move that takes the drawer to its pose.
    pub fn make_move(&self, mover: EntityRef, rest_rotation: Quat) -> MoverMoveRequest {
        MoverMoveRequest {
            mover,
            offset_m: self.offset_m(rest_rotation),
            ..MoverMoveRequest::default()
        }
    }
}

fn offer_drawer_actions(mut offers: Offers<Drawer>) {
    for mut offer in offers.iter_mut() {
        let hidden = if offer.thing.open { OPEN } else { CLOSE };
        if offer.action() == hidden {
            offer.hide();
        }
    }
}

fn use_drawers(
    entities: &Entities,
    interactions: Messages<InteractionMessage>,
    mut drawers: Query<(&mut Drawer, &KinematicMoverRuntime)>,
    mut moves: Sender<MoverMoveRequest>,
    mut sounds: Sender<SoundPlayRequest>,
    commands: Commands,
) {
    for interaction in interactions.iter() {
        let target = interaction.target;
        let drawer = entities.resolve(&target);
        let Some((drawer, mover)) = drawer.and_then(|entity| drawers.get_mut(entity)) else {
            continue;
        };
        let Some(MoverStand { rest, .. }) = mover.stand else {
            continue;
        };
        let Some(change) = drawer.apply(interaction.action) else {
            continue;
        };
        moves.send(drawer.make_move(target, rest.rotation));
        if let Some(cue) = &drawer.slide_sound {
            sounds.send(SoundPlayRequest {
                cue: cue.clone(),
                emitter: Some(target),
                ..SoundPlayRequest::default()
            });
        }
        if change == DrawerChange::OpenedFirstTime
            && let Some(contents) = &drawer.contents
        {
            let place = rest.position.translated(drawer.offset_m(rest.rotation));
            let options = SpawnOptions::at(place).with_rotation(rest.rotation);
            commands.spawn_prefab(contents, options);
        }
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<Drawer>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add_interaction_rule(offer_drawer_actions);
    systems
        .add(SystemStage::Gameplay, use_drawers)
        .after(use_doors)
        .only_in(HorrorState::Playing);
}
