use log::warn;
use plana_core::math::{Quat, Vec3, WorldPosition, safe_normalize_quat, slerp_shortest};
use plana_world::components::{GAMEPLAY_WRITE, GameplayKey, Transform};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::query::Query;
use plana_world::scheduler::Scheduler;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{MessageWriter, Res, Steering, Taker};
use plana_world::world::{Entities, Message, Request, World};
use plana_world::{Component, Reflect};

/// Moves the entity between poses when the game sends a MoverMoveRequest (doors, lifts, platforms)
#[derive(Clone, Debug, Reflect, Component)]
#[component(moves_entity)]
pub struct KinematicMover {
    /// How long one move takes, whatever its length
    #[field(default = 1.0, at_least = 0.0)]
    pub move_duration_sec: f32,
}

/// Where a kinematic mover rests and the move under way (runtime only)
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = GameplayKey, runtime_of = KinematicMover, saved_in_game)]
pub struct KinematicMoverRuntime {
    pub rest_position: WorldPosition,
    pub rest_rotation: Quat,
    /// Where the mover last left the entity: standing elsewhere, someone else moved it, and its rest goes along.
    pub left_position: WorldPosition,
    pub left_rotation: Quat,
    pub from_position: WorldPosition,
    pub from_rotation: Quat,
    pub to_position: WorldPosition,
    pub to_rotation: Quat,
    pub move_progress_fraction: f32,
    pub moving: bool,
    pub has_rest: bool,
}

/// Moves a kinematic mover to an offset from its rest pose
#[derive(Clone, Debug, Reflect)]
pub struct MoverMoveRequest {
    /// Uuid of the KinematicMover entity
    pub mover: EntityRef,
    /// Shift from the rest position, in the parent's axes
    pub offset_m: Vec3,
    /// Turn from the rest rotation, in the mover's own axes about its origin
    pub rotation_offset: Quat,
}
impl Request for MoverMoveRequest {}

/// A kinematic mover reached the end of its move
#[derive(Clone, Debug, Reflect)]
pub struct MoverReachedMessage {
    /// Uuid of the mover that arrived
    pub mover: EntityRef,
}
impl Message for MoverReachedMessage {}

pub fn register_kinematic_mover_types(world: &mut World) {
    world.register::<KinematicMover>();
    world.register::<KinematicMoverRuntime>();
    world.register_request::<MoverMoveRequest>();
    world.register_message::<MoverReachedMessage>();
}

impl KinematicMoverRuntime {
    /// Moves the rest pose, and a move under way, as far as the entity was moved by anyone else.
    fn follow_placing(&mut self, place: &Transform) {
        if !self.has_rest {
            self.rest_position = place.position;
            self.rest_rotation = place.rotation;
            self.has_rest = true;
        } else if place.position != self.left_position || place.rotation != self.left_rotation {
            let moved_m = place.position.offset_from(self.left_position);
            let turned = place.rotation * self.left_rotation.inverse();
            for position in [
                &mut self.rest_position,
                &mut self.from_position,
                &mut self.to_position,
            ] {
                *position = *position + moved_m;
            }
            for rotation in [
                &mut self.rest_rotation,
                &mut self.from_rotation,
                &mut self.to_rotation,
            ] {
                *rotation = safe_normalize_quat(turned * *rotation);
            }
        }
        self.leave_at(place);
    }

    fn leave_at(&mut self, place: &Transform) {
        self.left_position = place.position;
        self.left_rotation = place.rotation;
    }

    fn start_move(&mut self, place: &Transform, request: &MoverMoveRequest) {
        self.from_position = place.position;
        self.from_rotation = place.rotation;
        self.to_position = self.rest_position.translated(request.offset_m);
        self.to_rotation = safe_normalize_quat(self.rest_rotation * request.rotation_offset);
        self.move_progress_fraction = 0.0;
        self.moving = true;
    }
}

pub(crate) fn step_kinematic_movers(
    entities: &Entities,
    time: Res<FixedTime>,
    steering: Steering,
    mut requests: Taker<MoverMoveRequest>,
    mut reached: MessageWriter<MoverReachedMessage>,
    mut movers: Query<(
        EntityId,
        &KinematicMover,
        &mut Transform,
        &mut KinematicMoverRuntime,
    )>,
) {
    let moves: Vec<_> = requests
        .take()
        .into_iter()
        .map(|request| (entities.resolve(&request.mover), request))
        .collect();
    for (mover, request) in &moves {
        if mover.is_none_or(|mover| movers.get(mover).is_none()) {
            warn!(
                "MoverMoveRequest dropped: entity {} is not a KinematicMover",
                request.mover.id
            );
        }
    }
    for (entity, authored, mut place, mover) in &mut movers {
        mover.follow_placing(&place);
        for (_, request) in moves.iter().filter(|(target, _)| *target == Some(entity)) {
            mover.start_move(&place, request);
        }
        if steering.is_elsewhere(entity) {
            mover.moving = false;
        }
        if !mover.moving {
            continue;
        }
        let step = if authored.move_duration_sec > 0.0 {
            time.delta_sec / authored.move_duration_sec
        } else {
            1.0
        };
        mover.move_progress_fraction = (mover.move_progress_fraction + step).min(1.0);
        let alpha = mover.move_progress_fraction;
        let way = mover.to_position.offset_from(mover.from_position);
        place.edit(|place| {
            place.position = mover.from_position + way * f64::from(alpha);
            place.rotation = slerp_shortest(mover.from_rotation, mover.to_rotation, alpha);
        });
        mover.leave_at(&place);
        if alpha >= 1.0 {
            mover.moving = false;
            reached.write(MoverReachedMessage {
                mover: entities.make_ref(entity),
            });
        }
    }
}

pub fn add_kinematic_mover_systems(systems: &mut Scheduler) {
    systems.add_with(
        &GAMEPLAY_WRITE,
        SystemStage::PrePhysics,
        step_kinematic_movers,
    );
}
