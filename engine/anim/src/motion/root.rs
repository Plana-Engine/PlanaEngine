use plana_asset::skeleton::Skeleton;
use plana_core::math::{Mat4, Quat, Vec3, extract_rotation, normalize_or_identity, yaw_rad_of};

use crate::pose::JointTransform;

/// Where the character of a pose stands, on the ground under its hips, and where it faces.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct MotionRoot {
    pub position_m: Vec3,
    pub yaw_rad: f32,
}

impl MotionRoot {
    pub fn of_hips(hips_model: &Mat4, hips_bind_rotation: Quat) -> Self {
        let facing = extract_rotation(hips_model) * hips_bind_rotation.inverse();
        let forward = facing * Vec3::NEG_Z;
        let position = hips_model.w_axis;
        Self {
            position_m: Vec3::new(position.x, 0.0, position.z),
            yaw_rad: if forward.x.abs() + forward.z.abs() > 1e-5 {
                yaw_rad_of(forward)
            } else {
                0.0
            },
        }
    }

    /// Turns a vector of the model into one seen from this root.
    pub(super) fn to_root_frame(self, model_vector: Vec3) -> Vec3 {
        let (sin, cos) = (-self.yaw_rad).sin_cos();
        Vec3::new(
            cos * model_vector.x + sin * model_vector.z,
            model_vector.y,
            -sin * model_vector.x + cos * model_vector.z,
        )
    }

    /// Puts a pose that moves with this root to the origin, facing forward. `model_matrices` belong to the pose.
    pub fn remove_from(
        self,
        skeleton: &Skeleton,
        hips: u32,
        model_matrices: &[Mat4],
        local_poses: &mut [JointTransform],
    ) {
        let undo_yaw = Quat::from_axis_angle(Vec3::Y, -self.yaw_rad);
        let undo_move = undo_yaw * -self.position_m;
        move_hips(
            skeleton,
            hips,
            undo_yaw,
            undo_move,
            model_matrices,
            local_poses,
        );
    }

    /// The opposite of [`Self::remove_from`].
    pub fn apply_to(
        self,
        skeleton: &Skeleton,
        hips: u32,
        model_matrices: &[Mat4],
        local_poses: &mut [JointTransform],
    ) {
        let yaw = Quat::from_axis_angle(Vec3::Y, self.yaw_rad);
        move_hips(
            skeleton,
            hips,
            yaw,
            self.position_m,
            model_matrices,
            local_poses,
        );
    }
}

fn move_hips(
    skeleton: &Skeleton,
    hips: u32,
    turn: Quat,
    shift: Vec3,
    model_matrices: &[Mat4],
    local_poses: &mut [JointTransform],
) {
    let hips = hips as usize;
    let model = &model_matrices[hips];
    let position = turn * model.w_axis.truncate() + shift;
    let rotation = turn * extract_rotation(model);
    let parent = skeleton.joints[hips]
        .parent
        .map_or(Mat4::IDENTITY, |parent| model_matrices[parent as usize]);
    let local = &mut local_poses[hips];
    local.translation = parent.inverse().transform_point3(position);
    local.rotation = normalize_or_identity(extract_rotation(&parent).inverse() * rotation);
}
