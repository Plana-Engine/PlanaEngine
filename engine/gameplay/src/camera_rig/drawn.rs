//! Where the active camera is drawn from in a frame: between two ticks, with the look input that no tick used yet.

use plana_core::math::{DVec3, FloatExt, Quat, Vec2, WorldPosition};
use plana_physics::queries::Physics;
use plana_world::components::{
    Camera, CameraRuntime, ChildOf, FollowLagRuntime, FreeFlyCamera, GlobalTransform, Projection,
    RuntimeKey, Transform,
};
use plana_world::draw_pose::{DrawnCamera, TickBlends};
use plana_world::entity::EntityId;
use plana_world::query::{Query, Without};
use plana_world::time::FrameTime;
use plana_world::world::Entities;
use plana_world::world::params::{Res, ResMut};
use plana_world::world_systems::ActiveCamera;
use plana_world::{Resource, SystemParam};

use super::look::{FreeRoom, Look};
use super::{
    CameraRig, FirstPersonCamera, FirstPersonCameraRuntime, ThirdPersonCamera,
    ThirdPersonCameraRuntime,
};
use crate::camera_shake::{CameraShake, CameraShakeRuntime, resolve_camera_shake};
use crate::player::Players;

/// What this frame's input does to the drawn camera before a tick takes it.
#[derive(Clone, Debug, Default, Resource)]
#[resource(key = RuntimeKey)]
pub struct DrawnCameraInput {
    pub pending_look: Vec2,
    pub free_fly_moves_per_frame: bool,
}

struct DrawnView {
    position: WorldPosition,
    rotation: Quat,
}

type ThirdPersonRigs<'w> = Query<
    'w,
    (
        &'static ThirdPersonCamera,
        &'static ThirdPersonCameraRuntime,
        &'static Transform,
        Option<&'static FollowLagRuntime>,
    ),
    Without<ChildOf>,
>;
type FirstPersonRigs<'w> = Query<
    'w,
    (
        &'static FirstPersonCamera,
        &'static FirstPersonCameraRuntime,
        &'static Transform,
    ),
>;

#[derive(SystemParam)]
pub(super) struct DrawnRigs<'w> {
    entities: &'w Entities,
    time: Res<'w, FrameTime>,
    input: Res<'w, DrawnCameraInput>,
    players: Players<'w>,
    physics: Physics<'w>,
    ticks: TickBlends<'w>,
    placed: Query<'w, &'static Transform>,
    globals: Query<'w, &'static GlobalTransform>,
    third_person: ThirdPersonRigs<'w>,
    first_person: FirstPersonRigs<'w>,
    free_fly: Query<'w, &'static FreeFlyCamera>,
    shown: Query<'w, &'static CameraRuntime>,
}

impl DrawnRigs<'_> {
    /// Look input that no tick has used yet turns the drawn view of the camera that follows this machine's player.
    fn pending_look(&self, followed: EntityId) -> Vec2 {
        let is_local = |(_, player): (_, &crate::player::Player)| player.slot == Some(0);
        if self.players.controlling(followed).is_some_and(is_local) {
            self.input.pending_look
        } else {
            Vec2::ZERO
        }
    }

    fn third_person_view(&self, camera: EntityId) -> Option<DrawnView> {
        let (rig, run, transform, lag) = self.third_person.get(camera)?;
        let followed = rig.followed(&self.players).filter(|_| run.has_started)?;
        let pivot = rig.pivot(self.entities, followed, |pivot| self.placed.contains(pivot));
        let pivot_tick = self.globals.get(pivot)?;
        let mut pivot_moved_m =
            (self.ticks.blend(pivot, pivot_tick).position).offset_from(pivot_tick.position);
        if let Some(lag) = lag {
            let since_tick = 1.0 - self.time.interpolation_alpha.max(0.0);
            let trailed_m: DVec3 = (lag.previous_behind_m - lag.behind_m).as_dvec3();
            pivot_moved_m += trailed_m * since_tick;
        }

        let tick_look = Look {
            yaw: run.orbit_yaw_deg,
            pitch: run.orbit_pitch_deg,
        };
        let look = tick_look.turned_by(self.pending_look(followed), rig.into());
        let center = transform
            .position
            .translated(tick_look.forward() * run.current_arm_length_m)
            .translated(-rig.shoulder_at(tick_look) * run.shoulder_fraction)
            + pivot_moved_m;
        let room = FreeRoom {
            physics: &self.physics,
            rig,
            ignore: [followed, pivot],
        };
        let shoulder_fraction = (run.shoulder_fraction).min(room.shoulder_fraction(center, look));
        let shoulder = center.translated(rig.shoulder_at(look) * shoulder_fraction);
        let arm_m = (run.current_arm_length_m).min(room.arm_length_m(shoulder, look));
        Some(DrawnView {
            position: shoulder.translated(-look.forward() * arm_m),
            rotation: look.rotation(),
        })
    }

    fn first_person_rotation(&self, camera: EntityId, tick: &GlobalTransform) -> Option<Quat> {
        let (rig, run, transform) = self.first_person.get(camera)?;
        if !rig.enabled || !run.has_started {
            return None;
        }
        let tick_look = Look {
            yaw: run.yaw_deg,
            pitch: run.pitch_deg,
        };
        let pending = rig
            .followed(&self.players)
            .map_or(Vec2::ZERO, |followed| self.pending_look(followed));
        let look = tick_look.turned_by(pending, rig.into());
        let parent_rotation = tick.rotation * transform.rotation.inverse();
        Some((parent_rotation * look.rotation()).normalize())
    }

    fn pose_of(&self, camera: EntityId, tick: &GlobalTransform) -> GlobalTransform {
        if self.input.free_fly_moves_per_frame && self.free_fly.contains(camera) {
            return tick.clone();
        }
        let mut pose = self.ticks.blend(camera, tick);
        let is_in_sequence =
            (self.shown.get(camera)).is_some_and(|run| run.before_sequence.is_some());
        if self.time.is_between_ticks() && !is_in_sequence {
            if let Some(view) = self.third_person_view(camera) {
                pose.position = view.position;
                pose.rotation = view.rotation;
            } else if let Some(rotation) = self.first_person_rotation(camera, tick) {
                pose.rotation = rotation;
            }
        }
        pose
    }
}

/// Eases from the camera drawn before, or cuts to this one.
fn follow_switch(
    drawn: &mut DrawnCamera,
    previous: &DrawnCamera,
    camera: &Camera,
    time: &FrameTime,
) {
    drawn.view_cut_serial = previous.view_cut_serial;
    drawn.camera_cut_serial = camera.cut_serial;
    let switched = previous.entity != drawn.entity;
    if switched && previous.entity.is_some() && camera.blend_in_sec > 0.0 {
        drawn.blend_from_pose = previous.pose.clone();
        drawn.blend_from_projection = previous.projection.clone();
        drawn.blend_duration_sec = camera.blend_in_sec.into();
    } else if switched || camera.cut_serial != previous.camera_cut_serial {
        drawn.view_cut_serial = previous.view_cut_serial.wrapping_add(1);
    } else if previous.is_blending() {
        drawn.blend_from_pose = previous.blend_from_pose.clone();
        drawn.blend_from_projection = previous.blend_from_projection.clone();
        drawn.blend_duration_sec = previous.blend_duration_sec;
        let is_new_frame = time.frame != previous.frame;
        let advance_sec = if is_new_frame {
            time.game_delta_sec.max(0.0)
        } else {
            0.0
        };
        drawn.blend_elapsed_sec = previous.blend_elapsed_sec + advance_sec;
    }
}

fn apply_blend(drawn: &mut DrawnCamera) {
    if !drawn.is_blending() {
        return;
    }
    let linear = (drawn.blend_elapsed_sec / drawn.blend_duration_sec) as f32;
    let eased = linear.smoothstep(0.0, 1.0);
    let (from, pose) = (&drawn.blend_from_pose, &mut drawn.pose);
    pose.position = from.position + pose.position.offset_from(from.position) * f64::from(eased);
    pose.rotation = from.rotation.slerp(pose.rotation, eased);
    let (from, projection) = (&drawn.blend_from_projection, &mut drawn.projection);
    projection.fov_y_deg = from.fov_y_deg.lerp(projection.fov_y_deg, eased);
    projection.orthographic_height_m = from
        .orthographic_height_m
        .lerp(projection.orthographic_height_m, eased);
}

pub(super) fn place_drawn_camera(
    rigs: DrawnRigs,
    active: Res<ActiveCamera>,
    cameras: Query<(&GlobalTransform, &Camera, Option<&Projection>)>,
    shakes: Query<(&CameraShake, &CameraShakeRuntime)>,
    mut drawn: ResMut<DrawnCamera>,
) {
    let previous = std::mem::take(&mut *drawn);
    drawn.view_cut_serial = previous.view_cut_serial;
    let Some(entity) = active.entity else {
        return;
    };
    let Some((tick, camera, projection)) = cameras.get(entity) else {
        return;
    };
    drawn.entity = Some(entity);
    drawn.frame = rigs.time.frame;
    drawn.pose = rigs.pose_of(entity, tick);
    drawn.projection = projection.cloned().unwrap_or_default();
    follow_switch(&mut drawn, &previous, camera, &rigs.time);
    apply_blend(&mut drawn);
    if let Some((shake, run)) = shakes.get(entity) {
        let added = resolve_camera_shake(shake, run, rigs.time.interpolation_alpha);
        let pose = &mut drawn.pose;
        pose.position = pose.position.translated(pose.rotation * added.offset_m);
        pose.rotation = (pose.rotation * added.turn).normalize();
    }
    let blended = rigs.ticks.blend(entity, tick);
    drawn.ahead_of_ticks =
        drawn.pose.position != blended.position || drawn.pose.rotation != blended.rotation;
}
