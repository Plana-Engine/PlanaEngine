//! The IK chains and copied turns of an MMD model, solved in the order that MMD solves them.

use plana_asset::animation::AnimationClip;
use plana_asset::format::TargetProperty;
use plana_asset::humanoid::Avatar;
use plana_asset::mmd_rig::{Append, IkChain, IkLink, MmdRig};
use plana_asset::skeleton::Skeleton;
use plana_core::math::{Mat3, Mat4, Quat, Vec3};

use crate::pose::JointTransform;

const IK_CONVERGED_M: f32 = 1e-5;
const AXES: [Vec3; 3] = [Vec3::X, Vec3::Y, Vec3::new(0.0, 0.0, 1.0)];

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct MmdSolveStats {
    pub ik_chains_solved: u32,
    pub ik_chains_disabled: u32,
    pub appends_applied: u32,
    pub max_ik_error_m: f32,
}

/// Memory that one solve leaves for the next.
#[derive(Debug, Default)]
pub struct MmdSolveScratch {
    joints: Vec<JointSolve>,
    model_matrices: Vec<Option<Mat4>>,
    path: Vec<u32>,
}

#[derive(Clone, Copy, Debug, Default)]
struct JointSolve {
    base_rotation: Quat,
    append_rotation: Quat,
    append_translation: Vec3,
    append: Option<u32>,
    chain: Option<u32>,
    hinge_angle_rad: f32,
}

/// `ik_enabled` holds one entry per IK chain; `skipped_appends` are indices into the appends of the rig.
pub fn solve_mmd_rig(
    skeleton: &Skeleton,
    ik_enabled: &[bool],
    skipped_appends: &[u32],
    poses: &mut [JointTransform],
    scratch: &mut MmdSolveScratch,
) -> MmdSolveStats {
    let mut stats = MmdSolveStats::default();
    let rig = &skeleton.mmd_rig;
    if rig.is_empty() {
        return stats;
    }
    assert_eq!(
        ik_enabled.len(),
        rig.ik_chains.len(),
        "one on / off entry per IK chain"
    );
    assert_eq!(poses.len(), skeleton.joints.len(), "one pose per joint");

    let mut solver = Solver::new(skeleton, poses, scratch);
    for &index in skipped_appends {
        let joint = rig.appends[index as usize].joint;
        solver.joints[joint as usize].append = None;
    }
    for &joint in &rig.evaluation_order {
        let JointSolve { append, chain, .. } = solver.joints[joint as usize];
        if let Some(append) = append {
            solver.apply_append(&rig.appends[append as usize]);
            stats.appends_applied += 1;
        }
        if let Some(chain) = chain {
            if ik_enabled[chain as usize] {
                let error_m = solver.solve_chain(&rig.ik_chains[chain as usize]);
                stats.max_ik_error_m = stats.max_ik_error_m.max(error_m);
                stats.ik_chains_solved += 1;
            } else {
                stats.ik_chains_disabled += 1;
            }
        }
    }
    stats
}

/// Applies these appends to a pose that changed since [`solve_mmd_rig`] solved it with the same `scratch`.
/// `appends` are indices into the appends of the rig, in the order of its evaluation.
pub fn apply_appends_again(
    skeleton: &Skeleton,
    appends: &[u32],
    poses: &mut [JointTransform],
    scratch: &mut MmdSolveScratch,
) {
    assert_eq!(
        poses.len(),
        scratch.joints.len(),
        "solve_mmd_rig goes first"
    );
    for (joint, pose) in scratch.joints.iter_mut().zip(&*poses) {
        if joint.append.is_none() {
            joint.base_rotation = pose.rotation;
        }
    }
    let mut solver = Solver {
        skeleton,
        poses,
        joints: &mut scratch.joints,
        model_matrices: &mut scratch.model_matrices,
        path: &mut scratch.path,
    };
    for &index in appends {
        let append = &skeleton.mmd_rig.appends[index as usize];
        let joint = solver.joints[append.joint as usize];
        let pose = &mut solver.poses[append.joint as usize];
        if append.rotation {
            pose.rotation = joint.base_rotation;
        }
        pose.translation -= joint.append_translation;
        solver.apply_append(append);
    }
}

/// Puts the bones of these appends back into the bind pose: a pose that no clip made has no other one to start from.
/// `appends` are indices into the appends of the rig.
pub fn rest_appends(skeleton: &Skeleton, appends: &[u32], poses: &mut [JointTransform]) {
    for &index in appends {
        let joint = skeleton.mmd_rig.appends[index as usize].joint as usize;
        poses[joint].translation = skeleton.joints[joint].bind_translation;
        poses[joint].rotation = skeleton.joints[joint].bind_rotation;
    }
}

/// Applies these appends alone. `appends` are indices into the appends of the rig, in the order of its evaluation.
pub fn apply_appends(skeleton: &Skeleton, appends: &[u32], poses: &mut [JointTransform]) {
    let mut scratch = MmdSolveScratch::default();
    let mut solver = Solver::new(skeleton, poses, &mut scratch);
    for &index in appends {
        solver.apply_append(&skeleton.mmd_rig.appends[index as usize]);
    }
}

struct Solver<'a> {
    skeleton: &'a Skeleton,
    poses: &'a mut [JointTransform],
    joints: &'a mut [JointSolve],
    /// `None` until someone asks for it after a pose changed.
    model_matrices: &'a mut [Option<Mat4>],
    path: &'a mut Vec<u32>,
}

impl<'a> Solver<'a> {
    fn new(
        skeleton: &'a Skeleton,
        poses: &'a mut [JointTransform],
        scratch: &'a mut MmdSolveScratch,
    ) -> Self {
        let rig = &skeleton.mmd_rig;
        scratch.joints.clear();
        scratch.joints.extend(poses.iter().map(|pose| JointSolve {
            base_rotation: pose.rotation,
            ..JointSolve::default()
        }));
        scratch.model_matrices.clear();
        scratch.model_matrices.resize(poses.len(), None);
        for (index, append) in rig.appends.iter().enumerate() {
            scratch.joints[append.joint as usize].append = Some(index as u32);
        }
        for (index, chain) in rig.ik_chains.iter().enumerate() {
            scratch.joints[chain.ik_joint as usize].chain = Some(index as u32);
        }
        Self {
            skeleton,
            poses,
            joints: &mut scratch.joints,
            model_matrices: &mut scratch.model_matrices,
            path: &mut scratch.path,
        }
    }

    fn set_rotation(&mut self, joint: u32, rotation: Quat) {
        self.poses[joint as usize].rotation = rotation;
        self.forget_model_matrices();
    }
    fn forget_model_matrices(&mut self) {
        self.model_matrices.fill(None);
    }

    fn model_matrix(&mut self, joint: u32) -> Mat4 {
        self.path.clear();
        let mut next = Some(joint);
        let mut matrix = Mat4::IDENTITY;
        while let Some(above) = next {
            if let Some(known) = self.model_matrices[above as usize] {
                matrix = known;
                break;
            }
            self.path.push(above);
            next = self.skeleton.joints[above as usize].parent;
        }
        for &step in self.path.iter().rev() {
            matrix *= self.poses[step as usize].to_matrix();
            self.model_matrices[step as usize] = Some(matrix);
        }
        matrix
    }
    fn position(&mut self, joint: u32) -> Vec3 {
        self.model_matrix(joint).w_axis.truncate()
    }

    fn apply_append(&mut self, append: &Append) {
        let source = self.joints[append.source as usize];
        let source_appends = source.append.is_some() && !append.local;
        let target = append.joint as usize;
        if append.rotation {
            let source_rotation = if source_appends {
                source.append_rotation
            } else {
                source.base_rotation
            };
            let added = scaled_rotation(source_rotation, append.ratio);
            self.joints[target].append_rotation = added;
            self.poses[target].rotation = (self.poses[target].rotation * added).normalize();
        }
        if append.translation {
            let source_move = if source_appends {
                source.append_translation
            } else {
                self.poses[append.source as usize].translation
                    - self.skeleton.joints[append.source as usize].bind_translation
            };
            let added = source_move * append.ratio;
            self.joints[target].append_translation = added;
            self.poses[target].translation += added;
        }
        self.forget_model_matrices();
    }

    /// Returns how far the effector stays from its goal.
    fn solve_chain(&mut self, chain: &IkChain) -> f32 {
        let goal = self.position(chain.ik_joint);
        for link in &chain.links {
            let joint = &mut self.joints[link.joint as usize];
            joint.hinge_angle_rad = 0.0;
            if Hinge::of(link).is_some() {
                self.poses[link.joint as usize].rotation = joint.base_rotation;
            }
        }
        self.forget_model_matrices();

        for iteration in 0..chain.loop_count {
            for link in &chain.links {
                if link.joint != chain.effector_joint {
                    self.turn_link(chain, link, goal, iteration == 0);
                }
            }
            if (self.position(chain.effector_joint) - goal).length() < IK_CONVERGED_M {
                break;
            }
        }
        for link in &chain.links {
            let index = link.joint as usize;
            self.joints[index].base_rotation = self.poses[index].rotation;
        }
        (self.position(chain.effector_joint) - goal).length()
    }

    /// Turns one joint so that the effector comes nearer to the goal.
    fn turn_link(&mut self, chain: &IkChain, link: &IkLink, goal: Vec3, is_first: bool) {
        let to_joint = self.model_matrix(link.joint).inverse();
        let to_effector = to_joint.transform_point3(self.position(chain.effector_joint));
        let to_goal = to_joint.transform_point3(goal);
        if to_effector.dot(to_effector) < 1e-12 || to_goal.dot(to_goal) < 1e-12 {
            return;
        }
        let (effector, target) = (to_effector.normalize(), to_goal.normalize());
        let angle_rad = effector.dot(target).clamp(-1.0, 1.0).acos();
        let angle_rad = angle_rad.min(chain.limit_angle);
        if angle_rad < 1e-7 {
            return;
        }

        if let Some(hinge) = Hinge::of(link) {
            let nearness =
                |turn_rad| (Quat::from_axis_angle(hinge.axis, turn_rad) * effector).dot(target);
            let turn_rad = if nearness(angle_rad) > nearness(-angle_rad) {
                angle_rad
            } else {
                -angle_rad
            };
            let joint = &mut self.joints[link.joint as usize];
            let mut hinge_rad = joint.hinge_angle_rad + turn_rad;
            if is_first {
                hinge_rad = hinge.bend_toward_limits(hinge_rad);
            }
            hinge_rad = hinge_rad.clamp(hinge.low_rad, hinge.high_rad);
            joint.hinge_angle_rad = hinge_rad;
            let rotation = joint.base_rotation * Quat::from_axis_angle(hinge.axis, hinge_rad);
            self.set_rotation(link.joint, rotation.normalize());
        } else {
            let axis = effector.cross(target);
            if axis.dot(axis) < 1e-14 {
                return;
            }
            let mut rotation = self.poses[link.joint as usize].rotation
                * Quat::from_axis_angle(axis.normalize(), angle_rad);
            if let Some(limits) = link.limits {
                rotation = from_euler_xyz(to_euler_xyz(rotation).clamp(limits.min(), limits.max()));
            }
            self.set_rotation(link.joint, rotation.normalize());
        }
    }
}

/// A link that turns about one axis only, such as a knee.
struct Hinge {
    axis: Vec3,
    low_rad: f32,
    high_rad: f32,
}

impl Hinge {
    fn of(link: &IkLink) -> Option<Self> {
        let limits = link.limits?;
        let (low, high) = (limits.min(), limits.max());
        let mut free = (0..3).filter(|&axis| low[axis] != 0.0 || high[axis] != 0.0);
        let axis = free.next()?;
        free.next().is_none().then(|| Self {
            axis: AXES[axis],
            low_rad: low[axis],
            high_rad: high[axis],
        })
    }

    /// The first step may bend a straight limb the wrong way; the mirrored angle is taken when it is nearer to the
    /// limits.
    fn bend_toward_limits(&self, angle_rad: f32) -> f32 {
        let allows = |angle: f32| angle >= self.low_rad && angle <= self.high_rad;
        let middle = f32::midpoint(self.low_rad, self.high_rad);
        let mirror_is_nearer =
            allows(-angle_rad) || (middle + angle_rad).abs() < (middle - angle_rad).abs();
        if !allows(angle_rad) && mirror_is_nearer {
            -angle_rad
        } else {
            angle_rad
        }
    }
}

fn scaled_rotation(rotation: Quat, ratio: f32) -> Quat {
    let source = if ratio < 0.0 {
        rotation.conjugate()
    } else {
        rotation
    };
    Quat::IDENTITY.slerp(source, ratio.abs()).normalize()
}

fn to_euler_xyz(rotation: Quat) -> Vec3 {
    let axes = Mat3::from_quat(rotation);
    let (x, y, z) = (axes.x_axis, axes.y_axis, axes.z_axis);
    let sin_y = z.x.clamp(-1.0, 1.0);
    if sin_y.abs() > 0.9999 {
        Vec3::new(y.z.atan2(y.y), sin_y.asin(), 0.0)
    } else {
        Vec3::new((-z.y).atan2(z.z), sin_y.asin(), (-y.x).atan2(x.x))
    }
}

fn from_euler_xyz(angles: Vec3) -> Quat {
    Quat::from_axis_angle(AXES[0], angles.x)
        * Quat::from_axis_angle(AXES[1], angles.y)
        * Quat::from_axis_angle(AXES[2], angles.z)
}

/// The appends on a joint above a humanoid bone: a retargeted pose already gives that bone its place in the model.
pub fn find_appends_above_humanoid_bones(skeleton: &Skeleton, avatar: &Avatar) -> Vec<u32> {
    let mut is_above = vec![false; skeleton.joints.len()];
    for bone in avatar.bones.iter().filter_map(|bone| bone.joint_index) {
        let mut next = skeleton.joints[bone as usize].parent;
        while let Some(joint) = next.filter(|&joint| !is_above[joint as usize]) {
            is_above[joint as usize] = true;
            next = skeleton.joints[joint as usize].parent;
        }
    }
    let appends = skeleton.mmd_rig.appends.iter().enumerate();
    appends
        .filter(|(_, append)| is_above[append.joint as usize])
        .map(|(index, _)| index as u32)
        .collect()
}

/// The appends that no humanoid bone and no IK chain depends on, in the order of evaluation.
pub fn find_appends_after_adjustments(skeleton: &Skeleton, avatar: Option<&Avatar>) -> Vec<u32> {
    let rig = &skeleton.mmd_rig;
    let bones = avatar.into_iter().flat_map(|avatar| &avatar.bones);
    let bones = bones.filter_map(|bone| bone.joint_index);
    let chains = rig.ik_chains.iter().flat_map(|chain| {
        let links = chain.links.iter().map(|link| link.joint);
        links.chain([chain.ik_joint, chain.effector_joint])
    });
    let mut is_settled = vec![false; skeleton.joints.len()];
    for joint in bones.chain(chains) {
        let mut next = Some(joint);
        while let Some(joint) = next.filter(|&joint| !is_settled[joint as usize]) {
            is_settled[joint as usize] = true;
            next = skeleton.joints[joint as usize].parent;
        }
    }
    let append_of = |joint: &u32| {
        rig.appends
            .iter()
            .rposition(|append| append.joint == *joint)
    };
    let order = rig.evaluation_order.iter();
    order
        .filter(|&&joint| !is_settled[joint as usize])
        .filter_map(append_of)
        .map(|index| index as u32)
        .collect()
}

/// Which IK chains are on at a time of the clip; a chain without keys is.
pub fn sample_mmd_ik_enabled(
    rig: &MmdRig,
    clip: &AnimationClip,
    time_sec: f32,
    enabled: &mut Vec<bool>,
) {
    enabled.clear();
    enabled.resize(rig.ik_chains.len(), true);
    for channel in &clip.channels {
        if channel.target_property != TargetProperty::IkEnabled || channel.value_arity != 1 {
            continue;
        }
        let first_time = channel.first_time_index as usize;
        let first_value = channel.first_value_index as usize;
        let count = channel.sample_count as usize;
        let (Some(times), Some(values)) = (
            clip.keyframe_times.get(first_time..first_time + count),
            clip.keyframe_values.get(first_value..first_value + count),
        ) else {
            continue;
        };
        let key = times.partition_point(|&key_sec| key_sec <= time_sec);
        let Some(&value) = values.get(key.saturating_sub(1)) else {
            continue;
        };
        for (chain, enabled) in rig.ik_chains.iter().zip(enabled.iter_mut()) {
            if channel.target_joint_index == chain.ik_joint {
                *enabled = value >= 0.5;
            }
        }
    }
}
