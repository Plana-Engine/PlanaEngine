//! Entities and cameras that trail softly behind what they follow.

use log::warn;
use plana_core::math::{Vec3, WorldPosition, smoothing_blend};
use plana_world::SystemParam;
use plana_world::components::{
    Camera, ChildOf, FollowLag, FollowLagRuntime, GAMEPLAY_WRITE, GlobalTransform, Transform,
};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::scheduler::Scheduler;
use plana_world::system::{SystemStage, WhilePaused};
use plana_world::time::FixedTime;
use plana_world::world::Entities;
use plana_world::world::params::Res;

use crate::camera_rig::{CameraRig, FixedAngleCamera, ThirdPersonCamera};
use crate::player::Players;

struct FollowedPlace {
    entity: EntityId,
    point: WorldPosition,
    teleport_serial: u32,
}

#[derive(SystemParam)]
struct Followed<'w> {
    entities: &'w Entities,
    players: Players<'w>,
    third_person: Query<'w, &'static ThirdPersonCamera>,
    fixed_angle: Query<'w, &'static FixedAngleCamera>,
    parents: Query<'w, &'static ChildOf>,
    places: Query<'w, &'static Transform>,
    globals: Query<'w, &'static GlobalTransform>,
}

impl Followed<'_> {
    fn rig_pivot(&self, pivot: EntityId, offset_m: Vec3) -> Option<FollowedPlace> {
        let place = self.places.get(pivot)?;
        Some(FollowedPlace {
            entity: pivot,
            point: place.position.translated(offset_m),
            teleport_serial: place.teleport_serial,
        })
    }

    fn place_of(&self, entity: EntityId, run: &FollowLagRuntime) -> Option<FollowedPlace> {
        if let Some(rig) = self.third_person.get(entity) {
            let followed = rig.followed(&self.players)?;
            let is_placed = |pivot| self.places.contains(pivot);
            let pivot = rig.pivot(self.entities, followed, is_placed);
            return self.rig_pivot(pivot, rig.pivot_offset_m);
        }
        if let Some(rig) = self.fixed_angle.get(entity) {
            return self.rig_pivot(rig.followed(&self.players)?, rig.pivot_offset_m);
        }
        let parent = self.entities.resolve(&self.parents.get(entity)?.parent)?;
        self.globals.get(parent)?;
        let global = self.globals.get(entity)?;
        Some(FollowedPlace {
            entity: parent,
            point: global.position.translated(-run.behind_m),
            teleport_serial: global.teleport_serial,
        })
    }

    fn can_follow(&self, entity: EntityId) -> bool {
        self.parents
            .get(entity)
            .is_some_and(|child_of| child_of.parent.is_set())
            || self.third_person.contains(entity)
            || self.fixed_angle.contains(entity)
    }
}

fn trail_behind(lag: &FollowLag, behind_m: Vec3, delta_sec: f32) -> Vec3 {
    const ARRIVED_M: f32 = 1.0e-5;
    let left_m = behind_m * (1.0 - smoothing_blend(lag.catch_up_rate_per_sec, delta_sec));
    let distance_m = left_m.length();
    if distance_m < ARRIVED_M {
        Vec3::ZERO
    } else if distance_m > lag.max_distance_m {
        left_m * (lag.max_distance_m / distance_m)
    } else {
        left_m
    }
}

fn step_follow_lags(
    time: Res<FixedTime>,
    followed: Followed,
    cameras: Query<&Camera>,
    mut lags: Query<(EntityId, &FollowLag, &mut FollowLagRuntime)>,
) {
    for (entity, lag, mut run) in &mut lags {
        let mut next = FollowLagRuntime {
            follows_nothing: !followed.can_follow(entity),
            ..FollowLagRuntime::default()
        };
        if next.follows_nothing && !run.follows_nothing {
            let uuid = followed.entities.uuid(entity).unwrap_or_default();
            warn!(
                "FollowLag does nothing on entity {uuid}: it needs a ChildOf parent, a ThirdPersonCamera or a \
                 FixedAngleCamera"
            );
        }
        if let Some(place) = followed.place_of(entity, &run) {
            let camera_cuts = cameras.get(entity).map_or(0, |camera| camera.cut_serial);
            next.followed = followed.entities.make_ref(place.entity);
            next.followed_point = place.point;
            next.cut_serial = place.teleport_serial.wrapping_add(camera_cuts);
            if next.followed == run.followed && next.cut_serial == run.cut_serial {
                let moved_m = place.point.offset_from(run.followed_point).as_vec3();
                next.previous_behind_m = run.behind_m;
                next.behind_m = trail_behind(lag, run.behind_m - moved_m, time.delta_sec);
            }
        }
        run.set(next);
    }
}

pub fn add_follow_lag_systems(systems: &mut Scheduler) {
    // In a pause too: a paused tick makes the previous lag equal the current one, which holds the drawn view.
    systems
        .add_with(&GAMEPLAY_WRITE, SystemStage::PostPhysics, step_follow_lags)
        .in_pause(WhilePaused::RunsInAnyPause);
}
