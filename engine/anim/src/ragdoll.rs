//! Shows a character as its ragdoll lies.

use std::sync::Arc;

use plana_asset::skeleton::Skeleton;
use plana_core::math::{Mat4, Vec3, extract_rotation};
use plana_world::components::Transform;
use plana_world::query::Query;
use plana_world::time::FixedTime;
use plana_world::world::Entities;
use plana_world::world::params::{Res, Srv, Taker};

use crate::components::{AnimationRagdollPoseRequest, Posture, RagdollLimbPose, SkinnedMesh};
use crate::engine::{AnimationEngine, follow_skeleton};
use crate::mmd_rig_solver::{apply_appends, rest_appends};
use crate::pose::{compute_model_matrices, compute_skinning_matrices, safe_inverse_scale};
use crate::runtime::{AnimationCacheRuntime, AnimatorRuntime, SkinnedMeshRuntime};
use crate::sampling::write_bind_pose;

pub type RagdollCharacters<'w> = Query<
    'w,
    (
        &'static SkinnedMesh,
        &'static Transform,
        &'static mut AnimatorRuntime,
        &'static mut SkinnedMeshRuntime,
        &'static mut AnimationCacheRuntime,
    ),
>;

pub fn apply_ragdoll_poses(
    entities: &Entities,
    time: Res<FixedTime>,
    engine: Srv<AnimationEngine>,
    mut requests: Taker<AnimationRagdollPoseRequest>,
    mut characters: RagdollCharacters,
) {
    for request in requests.take() {
        let target = entities.resolve(&request.target);
        let character = target.and_then(|target| characters.get_mut(target));
        let Some((mesh, transform, run, mesh_run, cache)) = character else {
            continue;
        };
        if request.limbs.is_empty() {
            continue;
        }
        let assets = &engine.shared.assets;
        let Some(skeleton) = follow_skeleton(mesh, cache, assets, time.deterministic) else {
            continue;
        };
        if mesh_run.local_poses.len() != skeleton.joints.len() {
            write_bind_pose(&skeleton, &mut mesh_run.local_poses);
        }
        let bound = cache.bound.as_ref();
        let appends = bound
            .filter(|bound| Arc::ptr_eq(&bound.skeleton, &skeleton))
            .map_or(&[][..], |bound| &bound.appends_after_adjustments);
        rest_appends(&skeleton, appends, &mut mesh_run.local_poses);
        run.previous_base_poses.clone_from(&mesh_run.local_poses);
        let limbs = limb_models(&skeleton, transform, &request.limbs);
        pose_from_limbs(&skeleton, &limbs, mesh_run);
        run.base_poses.clone_from(&mesh_run.local_poses);
        if !appends.is_empty() {
            // The bones that copy a turn, such as those that carry the leg mesh of an MMD model, go with the limbs.
            apply_appends(&skeleton, appends, &mut mesh_run.local_poses);
            compute_model_matrices(
                &skeleton,
                &mesh_run.local_poses,
                &mut mesh_run.model_matrices,
            );
        }
        let matrices = mesh_run.skinning_matrices.edit();
        compute_skinning_matrices(&skeleton, &mesh_run.model_matrices, matrices);

        run.ragdoll_driven = true;
        run.reset_grounded_motion();
        run.active_state = Posture::Ragdoll;
        run.state_initialized = true;
        run.target_state = Posture::Ragdoll;
        run.target_custom_state_name = None;
        run.full_body_montage = None;
    }
}

/// The scale that makes the matrix together with its `extract_rotation`.
fn scale_beside_rotation(matrix: &Mat4) -> Vec3 {
    let unturned = Mat4::from_quat(extract_rotation(matrix).inverse()) * *matrix;
    Vec3::new(unturned.x_axis.x, unturned.y_axis.y, unturned.z_axis.z)
}

/// For each joint, the model matrix of the limb that moves it.
fn limb_models(
    skeleton: &Skeleton,
    transform: &Transform,
    limbs: &[RagdollLimbPose],
) -> Vec<Option<Mat4>> {
    let to_model = transform.rotation.inverse();
    let to_model_scale = safe_inverse_scale(transform.scale);
    // The scale of the nodes above, such as an armature in centimeters, is part of a joint's place in the model.
    let bind_models = skeleton.bind_model_matrices();
    let mut models = vec![None; skeleton.joints.len()];
    for limb in limbs {
        let joint = limb.joint as usize;
        let Some(model) = models.get_mut(joint) else {
            continue;
        };
        let from_entity = limb.position.offset_from(transform.position).as_vec3();
        *model = Some(Mat4::from_scale_rotation_translation(
            scale_beside_rotation(&bind_models[joint]),
            (to_model * limb.rotation).normalize(),
            (to_model * from_entity) * to_model_scale,
        ));
    }
    models
}

/// A joint without a limb keeps its local pose under its parent.
fn pose_from_limbs(skeleton: &Skeleton, limbs: &[Option<Mat4>], mesh_run: &mut SkinnedMeshRuntime) {
    let models = &mut mesh_run.model_matrices;
    models.clear();
    for (index, joint) in skeleton.joints.iter().enumerate() {
        let parent = joint
            .parent
            .map_or(Mat4::IDENTITY, |parent| models[parent as usize]);
        let local = &mut mesh_run.local_poses[index];
        models.push(if let Some(limb) = limbs[index] {
            let from_parent = parent.inverse() * limb;
            local.translation = from_parent.w_axis.truncate();
            local.rotation = extract_rotation(&from_parent);
            limb
        } else {
            parent * local.to_matrix()
        });
    }
}
