//! Debug lines of characters: skeletons, movement and the places where players start.

use plana_anim::components::{FootPlacementRuntime, SkinnedMesh};
use plana_anim::locomotion_adjustment::{FootPhase, LocomotionAdjustmentState};
use plana_anim::motion::MotionMatchingState;
use plana_anim::runtime::{AnimationCacheRuntime, AnimatorRuntime};
use plana_anim::shown_pose::ShownPoses;
use plana_core::math::{DVec2, Mat3, Mat4, Quat, Vec2, Vec3, Vec4, WorldPosition};
use plana_physics::character::{CharacterMoveInput, CharacterMovement};
use plana_physics::queries::{Physics, Raycast};
use plana_world::components::{GlobalTransform, GlobalVisibility, Transform};
use plana_world::debug_draw::{DebugDraw, DebugDrawParams, DebugMesh, LineStyle};
use plana_world::entity::EntityId;
use plana_world::query::{Query, With};
use plana_world::scheduler::Scheduler;
use plana_world::system::SystemStage;
use plana_world::time::FrameTime;
use plana_world::world::params::{Res, SrvMut};

use crate::player_spawn::PlayerStart;

pub fn add_debug_line_systems(systems: &mut Scheduler) {
    systems
        .add(SystemStage::Extract, draw_skeletons)
        .named("gameplay.skeleton_debug_draw")
        .after(plana_physics::systems::debug_draw);
    systems
        .add(SystemStage::Extract, draw_locomotion)
        .named("gameplay.locomotion_debug_draw")
        .after(draw_skeletons);
    systems
        .add(SystemStage::Extract, draw_player_starts)
        .named("gameplay.player_start_debug_draw")
        .after(draw_locomotion)
        // By its name: this crate does not know that one.
        .before("render_extract.extract");
}

fn in_front(red: f32, green: f32, blue: f32) -> LineStyle {
    LineStyle::color(Vec4::new(red, green, blue, 1.0)).over_everything()
}

fn draw_skeletons(
    params: Res<DebugDrawParams>,
    mut lines: SrvMut<DebugDraw>,
    poses: ShownPoses,
    caches: Query<&AnimationCacheRuntime>,
    characters: Query<
        (
            EntityId,
            &GlobalTransform,
            Option<&GlobalVisibility>,
            Option<&FootPlacementRuntime>,
        ),
        With<SkinnedMesh>,
    >,
) {
    if !params.humanoid_skeleton {
        return;
    }
    for (entity, transform, visibility, feet) in &characters {
        let joints = poses.model_matrices(entity);
        let bound = caches
            .get(poses.owner(entity))
            .and_then(|cache| cache.bound.as_ref());
        let Some(bound) = bound.filter(|_| visibility.is_none_or(|global| global.visible)) else {
            continue;
        };
        let place =
            |joint: &Mat4, offset: Vec3| transform.transform_point3(joint.transform_point3(offset));
        for (matrix, joint) in joints.iter().zip(&bound.skeleton.joints) {
            let position = place(matrix, Vec3::ZERO);
            lines.wire_sphere(position, 0.022, in_front(0.20, 0.95, 1.0));
            if let Some(parent) = joint.parent.and_then(|parent| joints.get(parent as usize)) {
                lines.line(
                    place(parent, Vec3::ZERO),
                    position,
                    in_front(0.95, 0.85, 0.25),
                );
            }
        }
        if let Some(avatar) = poses.avatar(entity) {
            for socket in &avatar.sockets {
                let joint = socket
                    .joint_index
                    .or_else(|| avatar.joint_index(socket.parent_bone?));
                if let Some(matrix) = joint.and_then(|joint| joints.get(joint as usize)) {
                    let position = place(matrix, socket.local_offset);
                    lines.wire_sphere(position, 0.04, in_front(1.0, 0.30, 0.85));
                }
            }
        }
        if let Some(feet) = feet.filter(|feet| feet.active && feet.weight > 1e-3) {
            for (ground_m, normal) in [
                (feet.left_foot_ground_model_m, feet.left_foot_model_normal),
                (feet.right_foot_ground_model_m, feet.right_foot_model_normal),
            ] {
                let position = transform.transform_point3(ground_m);
                let tip = position.translated(transform.rotation * normal * 0.22);
                lines.wire_sphere(position, 0.035, in_front(0.15, 1.0, 0.45));
                lines.line(position, tip, in_front(0.35, 1.0, 0.65));
            }
        }
    }
}

const DOT_RADIUS_M: f32 = 0.05;

/// Draws on a floor, whose places have an x and a z.
struct FloorPen<'a> {
    lines: &'a mut DebugDraw,
    height_m: f64,
}

impl FloorPen<'_> {
    fn line(&mut self, from: DVec2, to: DVec2, style: LineStyle) {
        let [from, to] =
            [from, to].map(|point| WorldPosition::new(point.x, self.height_m, point.y));
        self.lines.line(from, to, style);
    }

    fn move_input(&mut self, capsule: DVec2, input: &CharacterMoveInput) {
        const HEAD_M: f32 = 0.15;
        if input.move_input.length() <= 1e-3 {
            return;
        }
        let style = in_front(0.25, 0.55, 1.0);
        let along = input.world_move_input();
        let along = Vec2::new(along.x, along.z);
        let tip = capsule + along.as_dvec2();
        let back = (along.normalize() * -HEAD_M).as_dvec2();
        let side = DVec2::new(-back.y, back.x) * 0.5;
        self.line(capsule, tip, style);
        self.line(tip, tip + back + side, style);
        self.line(tip, tip + back - side, style);
    }

    fn path(&mut self, from: DVec2, points: &[DVec2], style: LineStyle) {
        let mut from = from;
        for &to in points {
            self.line(from, to, style);
            from = to;
        }
    }

    fn motion_paths(&mut self, capsule: DVec2, motion: &MotionMatchingState) {
        let shown =
            (motion.root_follow).map_or(capsule, |follow| capsule + follow.offset_m.as_dvec2());
        self.path(
            capsule,
            &motion.predicted_path_world_m,
            in_front(0.25, 0.95, 0.35),
        );
        self.path(
            shown,
            &motion.playing_path_world_m,
            in_front(1.0, 0.6, 0.15),
        );
        self.line(capsule, shown, in_front(1.0, 1.0, 1.0));
    }
}

fn draw_feet(
    lines: &mut DebugDraw,
    transform: &GlobalTransform,
    locomotion: &LocomotionAdjustmentState,
    placement: Option<&FootPlacementRuntime>,
) {
    let entity = locomotion.last_entity_position.unwrap_or_default();
    for foot in locomotion
        .feet
        .iter()
        .filter(|foot| foot.phase == FootPhase::Locked)
    {
        let position = transform.position + foot.lock_position.offset_from(entity);
        lines.wire_sphere(position, DOT_RADIUS_M, in_front(1.0, 0.2, 0.2));
    }
    if let Some(ground) = placement.filter(|ground| ground.active && ground.weight > 0.0) {
        for ground_m in [
            ground.left_foot_ground_model_m,
            ground.right_foot_ground_model_m,
        ] {
            let position = transform.transform_point3(ground_m);
            lines.wire_sphere(position, DOT_RADIUS_M * 0.6, in_front(1.0, 0.95, 0.2));
        }
    }
}

fn draw_locomotion(
    params: Res<DebugDrawParams>,
    mut lines: SrvMut<DebugDraw>,
    characters: Query<(
        &AnimatorRuntime,
        &GlobalTransform,
        Option<&GlobalVisibility>,
        Option<&CharacterMoveInput>,
        Option<&FootPlacementRuntime>,
    )>,
) {
    const ABOVE_FLOOR_M: f64 = 0.03;
    if !params.locomotion {
        return;
    }
    for (animator, transform, visibility, input, placement) in &characters {
        if visibility.is_some_and(|global| !global.visible) {
            continue;
        }
        let position = transform.position;
        let capsule = DVec2::new(position.x, position.z);
        let mut floor = FloorPen {
            lines: &mut lines,
            height_m: position.y + ABOVE_FLOOR_M,
        };
        if let Some(input) = input {
            floor.move_input(capsule, input);
        }
        if animator.trajectory.predicted && animator.motion_matching.playing.is_some() {
            floor.motion_paths(capsule, &animator.motion_matching);
        }
        draw_feet(&mut lines, transform, &animator.locomotion, placement);
    }
}

fn draw_player_starts(
    params: Res<DebugDrawParams>,
    time: Res<FrameTime>,
    mut lines: SrvMut<DebugDraw>,
    starts: Query<(EntityId, &Transform), With<PlayerStart>>,
    physics: Physics,
) {
    const ABOVE_FLOOR_M: f32 = 0.03;
    if !params.player_starts || time.scene_started {
        return;
    }
    let capsule = CharacterMovement::default().capsule(false, Vec3::ONE);
    let radius_m = capsule.radius_m;
    let half_height_m = capsule.half_height_m();
    let style = LineStyle::color(Vec4::new(0.35, 0.55, 1.0, 1.0));
    for (entity, start) in &starts {
        let center = start.position.translated(Vec3::Y * half_height_m);
        // Up close, or from inside, the lines only cross the view (a player's camera often stands at a start).
        if center.distance_to(lines.view_origin) < f64::from(2.0 * half_height_m) {
            continue;
        }
        lines.wire_capsule(
            center,
            radius_m,
            capsule.cylinder_half_height_m,
            start.rotation,
            style,
        );
        let forward = start.forward();
        let above = center.translated(forward * (radius_m + 0.1));
        let floor = physics.raycast_closest(&Raycast {
            origin: above,
            max_distance_m: f64::from(half_height_m) * 2.0,
            ..Default::default()
        });
        // Walls and a ray that starts inside a body are no floor.
        let (tail, up) = floor.filter(|hit| hit.normal.y > 0.5).map_or_else(
            || (above.translated(Vec3::NEG_Y * half_height_m), Vec3::Y),
            |hit| (hit.position, hit.normal),
        );
        let right = forward.cross(up).normalize_or(Vec3::X);
        lines.mesh(DebugMesh {
            model: "engine://editor/models/arrow/arrow.gltf",
            entity,
            position: tail.translated(up * ABOVE_FLOOR_M),
            rotation: Quat::from_mat3(&Mat3::from_cols(right, up, right.cross(up))),
            scale: 1.2,
            color: Vec4::new(0.1, 0.35, 1.0, 1.0),
        });
    }
}
