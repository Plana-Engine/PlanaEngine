//! Finds the ground under the feet of a standing or walking character.

use plana_asset::humanoid::{Avatar, BoneId};
use plana_core::math::{FloatExt, Mat4, Vec3, WorldPosition, safe_normalize, smoothing_blend};
use plana_world::components::Transform;

use crate::components::{FootPlacementRuntime, LocomotionInputRuntime};

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct FootPlacementSettings {
    pub ray_up_margin_m: f32,
    pub ray_down_margin_m: f32,
    pub max_pelvis_drop_m: f32,
    pub pelvis_interp_per_sec: f32,
    pub max_speed_mps: f32,
    pub blend_out_per_sec: f32,
}

impl FootPlacementSettings {
    pub const DEFAULT: Self = Self {
        ray_up_margin_m: 0.52,
        ray_down_margin_m: 0.65,
        max_pelvis_drop_m: 0.4,
        pelvis_interp_per_sec: 22.0,
        max_speed_mps: 7.5,
        blend_out_per_sec: 10.0,
    };
}

impl Default for FootPlacementSettings {
    fn default() -> Self {
        Self::DEFAULT
    }
}

#[derive(Clone, Copy, Debug)]
pub struct GroundHit {
    pub position: WorldPosition,
    pub normal: Vec3,
}

/// The character as it was shown last.
#[derive(Clone, Copy)]
pub struct ShownCharacter<'a> {
    pub transform: &'a Transform,
    pub avatar: Option<&'a Avatar>,
    pub model_matrices: &'a [Mat4],
    pub input: Option<&'a LocomotionInputRuntime>,
    pub only_seen_small: bool,
}

/// `probe` casts a ray down from a place over a distance in meters.
pub fn update_foot_placement(
    settings: &FootPlacementSettings,
    character: &ShownCharacter,
    delta_sec: f32,
    probe: impl FnMut(WorldPosition, f64) -> Option<GroundHit>,
    run: &mut FootPlacementRuntime,
) {
    let stands_on_ground = |input: &&LocomotionInputRuntime| {
        !character.only_seen_small
            && input.on_ground
            && input.locomotion_speed_mps < settings.max_speed_mps
    };
    let feet = animated_feet(character);
    let Some(input) = character.input.filter(stands_on_ground) else {
        blend_out(settings, delta_sec, feet, run);
        return;
    };
    let mut prober = GroundProber {
        settings,
        transform: character.transform,
        probe,
    };
    let grounds = feet.map(|foot| prober.ground_at(foot));
    let previous_feet = [run.left_foot_ground_model_m, run.right_foot_ground_model_m];
    let travel = input.local_move_velocity_xz_mps;
    let travel_mps = Vec3::new(travel.x, 0.0, travel.y);
    let velocity_of = |foot: usize| {
        let swing_mps = (feet[foot] - previous_feet[foot]) / delta_sec;
        if run.active {
            travel_mps + swing_mps
        } else {
            Vec3::ZERO
        }
    };
    let grounds = [0, 1].map(|foot| {
        grounds[foot].map(|ground| prober.raised_to_toes(ground, feet[foot], velocity_of(foot)))
    });
    if grounds.iter().all(Option::is_none) {
        run.weight = 0.0;
        run.pelvis_height_offset_m = 0.0;
        return;
    }

    // Rough ground tilts the foot softly.
    const TILT_PER_SEC: f32 = 15.0;
    let scale_y = character.transform.scale.y.abs().max(0.01);
    let [left, right] = grounds.map(Option::unwrap_or_default);
    let lowest_m = left.height_m.min(right.height_m).min(0.0);
    let pelvis_goal_m = (lowest_m / scale_y).clamp(-settings.max_pelvis_drop_m, 0.0);
    let alpha = smoothing_blend(settings.pelvis_interp_per_sec, delta_sec);
    run.pelvis_height_offset_m = run.pelvis_height_offset_m.lerp(pelvis_goal_m, alpha);
    let on_ground =
        |foot: Vec3, ground: FootGround| Vec3::new(foot.x, ground.height_m / scale_y, foot.z);
    run.left_foot_ground_model_m = on_ground(feet[0], left);
    run.right_foot_ground_model_m = on_ground(feet[1], right);
    let tilt_share = if run.active {
        smoothing_blend(TILT_PER_SEC, delta_sec)
    } else {
        1.0
    };
    let tilted = |from: Vec3, ground: FootGround| {
        safe_normalize(from.lerp(ground.normal, tilt_share), Vec3::Y)
    };
    run.left_foot_model_normal = tilted(run.left_foot_model_normal, left);
    run.right_foot_model_normal = tilted(run.right_foot_model_normal, right);
    run.active = true;
    run.weight = run.weight.lerp(1.0, alpha);
}

fn blend_out(
    settings: &FootPlacementSettings,
    delta_sec: f32,
    feet: [Vec3; 2],
    run: &mut FootPlacementRuntime,
) {
    let alpha = (delta_sec * settings.blend_out_per_sec).min(1.0);
    run.weight = run.weight.lerp(0.0, alpha);
    run.pelvis_height_offset_m = run.pelvis_height_offset_m.lerp(0.0, alpha);
    run.left_foot_ground_model_m = feet[0].with_y(run.left_foot_ground_model_m.y);
    run.right_foot_ground_model_m = feet[1].with_y(run.right_foot_ground_model_m.y);
    if run.weight < 1e-3 {
        run.active = false;
    }
}

/// Left and right, at height 0 of the model.
fn animated_feet(character: &ShownCharacter) -> [Vec3; 2] {
    let foot = |bone: BoneId, without_pose: Vec3| {
        character
            .avatar
            .and_then(|avatar| avatar.joint_index(bone))
            .and_then(|joint| character.model_matrices.get(joint as usize))
            .map_or(without_pose, |matrix| {
                Vec3::new(matrix.w_axis.x, 0.0, matrix.w_axis.z)
            })
    };
    [
        foot(BoneId::LeftFoot, Vec3::new(-0.1, 0.0, 0.0)),
        foot(BoneId::RightFoot, Vec3::new(0.1, 0.0, 0.0)),
    ]
}

#[derive(Clone, Copy)]
struct FootGround {
    /// Above the entity.
    height_m: f32,
    /// In model space.
    normal: Vec3,
}

impl Default for FootGround {
    fn default() -> Self {
        Self {
            height_m: 0.0,
            normal: Vec3::Y,
        }
    }
}

impl FootGround {
    fn is_walkable(&self) -> bool {
        self.normal.y > 0.6
    }

    fn is_flat(&self) -> bool {
        self.normal.y > 0.98
    }
}

/// How much the ground rises over a level way along the plane of this normal.
pub(crate) fn rise_along_slope_m(normal: Vec3, way: Vec3) -> f32 {
    -(normal.x * way.x + normal.z * way.z) / normal.y.max(0.1)
}

struct GroundProber<'a, Probe> {
    settings: &'a FootPlacementSettings,
    transform: &'a Transform,
    probe: Probe,
}

impl<Probe: FnMut(WorldPosition, f64) -> Option<GroundHit>> GroundProber<'_, Probe> {
    /// None inside a wall, where the ray hits at its very start.
    fn ground_at(&mut self, model_position: Vec3) -> Option<FootGround> {
        const IN_WALL_M: f32 = 0.01;
        let up_m = self.settings.ray_up_margin_m;
        let origin = self
            .transform
            .transform_point3(model_position)
            .translated(Vec3::Y * up_m);
        let hit = (self.probe)(origin, f64::from(up_m + self.settings.ray_down_margin_m))?;
        let height_m = (hit.position.y - self.transform.position.y) as f32;
        let normal = self.transform.rotation.inverse() * hit.normal;
        (height_m < up_m - IN_WALL_M).then(|| FootGround {
            height_m,
            normal: safe_normalize(normal, Vec3::Y),
        })
    }

    /// A foot at the edge of a step stands on what its toes, or the place it swings to, will meet. Where a slope begins or
    /// ends, the foot lies across the edge.
    fn raised_to_toes(
        &mut self,
        ground: FootGround,
        foot: Vec3,
        foot_velocity_mps: Vec3,
    ) -> FootGround {
        const TOE_AHEAD_M: f32 = 0.15;
        const SWING_LOOKAHEAD_SEC: f32 = 0.12;
        const MAX_SWING_AHEAD_M: f32 = 0.45;
        let to_toes = Vec3::NEG_Z * TOE_AHEAD_M;
        let Some(at_toes) = self
            .ground_at(foot + to_toes)
            .filter(FootGround::is_walkable)
        else {
            return ground;
        };
        let step_m =
            at_toes.height_m - ground.height_m - rise_along_slope_m(ground.normal, to_toes);
        if !ground.is_flat() || !at_toes.is_flat() {
            let tilt = to_toes * (step_m / to_toes.length_squared() * ground.normal.y);
            let normal = safe_normalize(ground.normal - tilt, Vec3::Y);
            return FootGround { normal, ..ground };
        }
        let swing_m =
            Vec3::new(foot_velocity_mps.x, 0.0, foot_velocity_mps.z) * SWING_LOOKAHEAD_SEC;
        let swing_m = swing_m * (MAX_SWING_AHEAD_M / swing_m.length().max(1e-4)).min(1.0);
        let way = to_toes + swing_m;
        let swing_step_m = self
            .ground_at(foot + way)
            .filter(FootGround::is_flat)
            .map_or(0.0, |ahead| {
                ahead.height_m - ground.height_m - rise_along_slope_m(ground.normal, way)
            });
        let height_m = ground.height_m + step_m.max(swing_step_m).max(0.0);
        FootGround { height_m, ..ground }
    }
}
