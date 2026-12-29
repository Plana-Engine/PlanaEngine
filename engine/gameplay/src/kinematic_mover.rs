use log::warn;
use plana_core::math::{DVec3, Quat, Vec3, WorldPosition, normalize_or_identity};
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

/// Where a mover stands, in its parent's axes
#[derive(Clone, Copy, Debug, PartialEq, Reflect)]
pub struct MoverPose {
    pub position: WorldPosition,
    pub rotation: Quat,
}

impl MoverPose {
    fn of(place: &Transform) -> Self {
        Self {
            position: place.position,
            rotation: place.rotation,
        }
    }
    fn shift(&mut self, moved_m: DVec3, turned: Quat) {
        self.position = self.position + moved_m;
        self.rotation = (turned * self.rotation).normalize();
    }
}

/// Where a mover rests and where it stands now
#[derive(Clone, Copy, Debug, Reflect)]
pub struct MoverStand {
    pub rest: MoverPose,
    /// Where the mover last left the entity: standing elsewhere, someone else moved it, and its rest goes along.
    pub left: MoverPose,
}

/// A move under way
#[derive(Clone, Copy, Debug, Reflect)]
pub struct MoverMove {
    pub from: MoverPose,
    pub to: MoverPose,
    pub progress_fraction: f32,
}

/// Where a kinematic mover rests and the move under way (runtime only)
#[derive(Clone, Debug, Reflect, Component)]
#[component(key = GameplayKey, runtime_of = KinematicMover, saved_in_game)]
pub struct KinematicMoverRuntime {
    /// Unset until the mover's first tick
    pub stand: Option<MoverStand>,
    pub under_way: Option<MoverMove>,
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
    fn follow_placing(&mut self, place: &Transform) -> &mut MoverStand {
        let now = MoverPose::of(place);
        let stand = self.stand.get_or_insert(MoverStand {
            rest: now,
            left: now,
        });
        if now != stand.left {
            let moved_m = now.position.offset_from(stand.left.position);
            let turned = now.rotation * stand.left.rotation.inverse();
            stand.rest.shift(moved_m, turned);
            if let Some(under_way) = &mut self.under_way {
                under_way.from.shift(moved_m, turned);
                under_way.to.shift(moved_m, turned);
            }
        }
        stand.left = now;
        stand
    }
}

impl MoverMove {
    fn start(from: MoverPose, rest: MoverPose, request: &MoverMoveRequest) -> Self {
        Self {
            from,
            to: MoverPose {
                position: rest.position.translated(request.offset_m),
                rotation: normalize_or_identity(rest.rotation * request.rotation_offset),
            },
            progress_fraction: 0.0,
        }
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
        let stand = *mover.follow_placing(&place);
        for (_, request) in moves.iter().filter(|(target, _)| *target == Some(entity)) {
            let asked = MoverMove::start(stand.left, stand.rest, request);
            // Asked again on its way there, it goes on.
            if mover.under_way.is_none_or(|now| now.to != asked.to) {
                mover.under_way = Some(asked);
            }
        }
        if steering.is_elsewhere(entity) {
            mover.under_way = None;
        }
        let Some(under_way) = &mut mover.under_way else {
            continue;
        };
        let step = if authored.move_duration_sec > 0.0 {
            time.delta_sec / authored.move_duration_sec
        } else {
            1.0
        };
        under_way.progress_fraction = (under_way.progress_fraction + step).min(1.0);
        let MoverMove {
            from,
            to,
            progress_fraction: alpha,
        } = *under_way;
        let way = to.position.offset_from(from.position);
        place.edit(|place| {
            place.position = from.position + way * f64::from(alpha);
            place.rotation = from.rotation.slerp(to.rotation, alpha);
        });
        mover.stand = Some(MoverStand {
            left: MoverPose::of(&place),
            ..stand
        });
        if alpha >= 1.0 {
            mover.under_way = None;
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
