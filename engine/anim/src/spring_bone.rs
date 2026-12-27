//! Swings the hair and cloth of a character behind its animated pose.

use std::f32::consts::PI;
use std::f64::consts::TAU;

use plana_asset::skeleton::Skeleton;
use plana_core::math::{
    FloatExt, Mat4, Quat, Vec3, Vec4, WorldPosition, extract_rotation, shortest_arc_rotation,
};
use plana_world::{Reflect, Resource};

use crate::pose::JointTransform;
use crate::spring_bone_rig::{MIN_BONE_LENGTH, ModelCollider, SimJoint, SpringBoneRig};

/// Wind that swings hair and cloth
#[derive(Clone, Debug, Reflect)]
pub struct SpringBoneWind {
    /// Wind direction
    #[field(default = Vec3::new(-1.0, 0.0, -0.35))]
    pub direction: Vec3,
    /// Steady wind force
    #[field(range(-100.0, 100.0))]
    pub strength: f32,
    /// Gust force on top of the steady wind
    #[field(range(0.0, 100.0))]
    pub gust_strength: f32,
    /// Gusts per second
    #[field(default = 0.45, range(0.0, 100.0))]
    pub gust_frequency_hz: f32,
    /// Gust phase change per meter along the wind, so a gust travels
    #[field(default = 1.3, range(0.0, 1000.0))]
    pub spatial_phase_per_m: f32,
}

/// SpringBone secondary physics every character shares
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(tuning = "spring_bone")]
pub struct SpringBoneTuning {
    /// Simulate SpringBone chains at all
    #[field(default = true)]
    pub enabled: bool,
    /// Solver substeps per tick
    #[field(default = 2, range(1.0, 8.0))]
    pub substeps: u32,
    /// Most skipped ticks a throttled character catches up in one step
    #[field(default = 4, range(1.0, 8.0))]
    pub max_catch_up_ticks: u32,
    /// Collider passes per substep
    #[field(default = 2, range(0.0, 8.0))]
    pub collision_iterations: u32,
    /// Most simulated joints per character; the rest only follow the animation
    #[field(default = 1024, range(0.0, 4096.0))]
    pub max_joints_per_entity: u32,
    /// Step rate the per-step joint values are authored for
    #[field(default = 60.0, range(1.0, 1000.0))]
    pub reference_rate_hz: f32,
    /// Scales every joint's stiffness
    #[field(default = 1.0, range(0.0, 10.0))]
    pub stiffness_scale: f32,
    /// Scales every joint's gravity
    #[field(default = 1.0, range(-10.0, 10.0))]
    pub gravity_scale: f32,
    /// Scales every joint's drag
    #[field(default = 1.0, range(0.0, 10.0))]
    pub drag_scale: f32,
    /// Scales every joint's collision radius
    #[field(default = 1.0, range(0.0, 10.0))]
    pub hit_radius_scale: f32,
    /// How many times its swing limit a joint may turn while a collider pushes it
    #[field(default = 3.0, range(1.0, 10.0))]
    pub contact_angle_scale: f32,
    /// Share of the swing difference to side neighbors a linked strand closes per reference-rate step
    #[field(default = 0.85, range(0.0, 1.0))]
    pub side_share_fraction: f32,
    /// Share of a nearby body part's outward motion that the rest pose of a strand follows
    #[field(default = 1.0, range(0.0, 1.0))]
    pub body_follow_fraction: f32,
    /// Root motion faster than this is carried instead of turning into swing
    #[field(default = 15.0, range(0.0, 1e4))]
    pub inertia_clamp_speed_mps: f32,
    /// Root turning faster than this is carried instead of turning into swing
    #[field(default = 1500.0, range(0.0, 1e5))]
    pub inertia_clamp_turn_rate_deg_per_sec: f32,
    /// Fastest a joint tail moves
    #[field(default = 12.0, range(0.01, 1000.0))]
    pub max_tail_speed_mps: f32,
    /// Share of a chain anchor's animated motion that turns into swing
    #[field(default = 0.2, range(0.0, 1.0))]
    pub anchor_inertia_scale: f32,
    #[field(flatten)]
    pub wind: SpringBoneWind,
}

/// The force of a wind on a strand.
pub(crate) const FORCE_PER_MPS: f32 = 0.03;

impl SpringBoneWind {
    /// Turns a wind in the world into the force that swings hair and cloth, on top of this one.
    #[must_use]
    pub fn with_weather(&self, velocity_mps: Vec3) -> Self {
        const GUST_SHARE: f32 = 0.8;
        let speed_mps = velocity_mps.length();
        if speed_mps <= 0.0 {
            return self.clone();
        }
        let direction_length = self.direction.length();
        let steady = if direction_length > 0.0 {
            self.direction * (self.strength / direction_length)
        } else {
            Vec3::ZERO
        };
        let sum = steady + velocity_mps * FORCE_PER_MPS;
        let strength = sum.length();
        Self {
            direction: if strength > 0.0 {
                sum / strength
            } else {
                self.direction
            },
            strength,
            gust_strength: self.gust_strength + speed_mps * FORCE_PER_MPS * GUST_SHARE,
            ..self.clone()
        }
    }

    pub fn force_at(&self, sim_time_sec: f64, position: WorldPosition) -> Vec3 {
        let length_squared = self.direction.dot(self.direction);
        if length_squared <= 1e-12 {
            return Vec3::ZERO;
        }
        let direction = self.direction / length_squared.sqrt();
        let along = position
            .offset_from(WorldPosition::default())
            .dot(direction.as_dvec3());
        let phase = TAU * f64::from(self.gust_frequency_hz) * sim_time_sec
            - f64::from(self.spatial_phase_per_m) * along;
        let gust = (phase.sin() + 0.5 * (2.3 * phase + 1.7).sin()) / 1.5;
        direction * (self.strength + self.gust_strength * gust as f32)
    }
}

/// The swing that a character carries from tick to tick.
#[derive(Clone, Debug, Default)]
pub struct SpringBoneSim {
    /// The strands have moved: a reset lets them start again from the animated pose.
    pub initialized: bool,
    pub joints: Vec<JointSwing>,
    colliders: Vec<SimCollider>,
    anchors: Vec<Placement>,
    entity: EntityPlacement,
    pub last_substeps: u32,
    pub reset_count: u32,
    pub last_penetrations: u32,
    pub last_angle_clamps: u32,
    pub last_max_angular_speed_rad_per_sec: f32,
}

#[derive(Clone, Copy, Debug, Default)]
pub struct JointSwing {
    pub current_tail: Vec3,
    pub previous_tail: Vec3,
    previous_head: Vec3,
    previous_rest_tail: Vec3,
    // From here on made anew in every step.
    own_body_shift: Vec3,
    follow_shift: Vec3,
    follow_turn: Quat,
}

#[derive(Clone, Copy, Debug, Default)]
struct SimCollider {
    now: ModelCollider,
    previous: ModelCollider,
}

#[derive(Clone, Copy, Debug, Default, PartialEq)]
struct Placement {
    position: Vec3,
    rotation: Quat,
}

#[derive(Clone, Copy, Debug, Default)]
struct EntityPlacement {
    position: WorldPosition,
    rotation: Quat,
}

/// The time and the entity of one step, and the scales of its component.
#[derive(Clone, Copy, Debug)]
pub struct SpringBoneStep {
    pub delta_sec: f32,
    /// The length of one tick; `delta_sec` holds several for a character that is posed less often.
    pub tick_sec: f32,
    pub sim_time_sec: f64,
    pub entity_position: WorldPosition,
    pub entity_rotation: Quat,
    pub entity_scale: f32,
    pub wind_scale: f32,
    pub headwind_strength: f32,
    pub stiffness_scale: f32,
    pub gravity_scale: f32,
    pub drag_scale: f32,
    pub anchor_inertia_scale: f32,
}

impl Default for SpringBoneStep {
    fn default() -> Self {
        Self {
            delta_sec: 0.0,
            tick_sec: 0.0,
            sim_time_sec: 0.0,
            entity_position: WorldPosition::default(),
            entity_rotation: Quat::IDENTITY,
            entity_scale: 1.0,
            wind_scale: 1.0,
            headwind_strength: 0.0,
            stiffness_scale: 1.0,
            gravity_scale: 1.0,
            drag_scale: 1.0,
            anchor_inertia_scale: 1.0,
        }
    }
}

impl SpringBoneStep {
    fn scale_or_one(&self) -> f32 {
        let scale = self.entity_scale.abs();
        if scale > 1e-4 { scale } else { 1.0 }
    }
}

/// The pose that the springs move: the animated matrices go in, the swung ones come out.
pub struct SwungPose<'a> {
    pub skeleton: &'a Skeleton,
    pub local_poses: &'a [JointTransform],
    pub model_matrices: &'a mut [Mat4],
    pub skinning_matrices: &'a mut [Mat4],
}

impl SpringBoneSim {
    /// Lets every strand start again from the animated pose.
    pub fn reset(&mut self) {
        self.reset_count += u32::from(self.initialized);
        self.initialized = false;
        self.last_substeps = 0;
    }

    fn fit_to(&mut self, rig: &SpringBoneRig) {
        if self.joints.len() == rig.sim_joints.len()
            && self.colliders.len() == rig.colliders.len()
            && self.anchors.len() == rig.anchor_joints.len()
        {
            return;
        }
        self.reset();
        self.joints = vec![JointSwing::default(); rig.sim_joints.len()];
        self.colliders = vec![SimCollider::default(); rig.colliders.len()];
        self.anchors = vec![Placement::default(); rig.anchor_joints.len()];
    }

    pub fn step(
        &mut self,
        rig: &SpringBoneRig,
        tuning: &SpringBoneTuning,
        step: &SpringBoneStep,
        pose: &mut SwungPose,
    ) {
        if rig.sim_joints.is_empty() {
            return;
        }
        let joint_count = pose.skeleton.joints.len();
        assert!(
            pose.local_poses.len() == joint_count
                && pose.model_matrices.len() == joint_count
                && pose.skinning_matrices.len() == joint_count,
            "the pose does not fit its skeleton of {joint_count} joints"
        );
        self.fit_to(rig);
        let timing = StepTiming::new(tuning, step);
        let time_passes = timing.step_count > 0;
        if time_passes {
            if self.initialized {
                self.carry_with_entity(tuning, step, timing.simulated_sec);
            }
            self.entity = EntityPlacement {
                position: step.entity_position,
                rotation: step.entity_rotation,
            };
        }
        for index in 0..rig.colliders.len() {
            let joint_matrix = pose.model_matrices[rig.colliders[index].joint as usize];
            self.pose_collider(rig, index, &joint_matrix);
        }

        let mut stepper = Stepper::new(rig, self, tuning, step, &timing, pose);
        stepper.measure_body_shifts();
        for node in &rig.nodes {
            stepper.solve_node(node.joint, node.sim_joint);
        }
        let tally = stepper.tally;

        if time_passes {
            for collider in &mut self.colliders {
                collider.previous = collider.now;
            }
            for (anchor, &joint) in self.anchors.iter_mut().zip(&rig.anchor_joints) {
                *anchor = Placement::of(&pose.model_matrices[joint as usize]);
            }
            self.initialized = true;
            self.last_penetrations = tally.penetrations;
            self.last_angle_clamps = tally.angle_clamps;
            self.last_max_angular_speed_rad_per_sec = tally.max_angular_speed_rad_per_sec;
        }
        self.last_substeps = timing.step_count;
    }

    /// Moves the strands to where they rest beside the body, as if they had never swung. Changes no swing.
    pub fn rest_beside_body(
        &mut self,
        rig: &SpringBoneRig,
        tuning: &SpringBoneTuning,
        pose: &mut SwungPose,
    ) {
        self.fit_to(rig);
        for index in 0..rig.colliders.len() {
            let joint_matrix = pose.model_matrices[rig.colliders[index].joint as usize];
            self.pose_collider(rig, index, &joint_matrix);
        }
        let step = SpringBoneStep::default();
        let timing = StepTiming::new(tuning, &step);
        let mut stepper = Stepper::new(rig, self, tuning, &step, &timing, pose);
        stepper.measure_body_shifts();
        for node in &rig.nodes {
            let rest = stepper.rest_matrix(node.joint);
            let rest = match node.sim_joint {
                Some(sim_joint) => stepper.follow_body(sim_joint as usize, &rest),
                None => rest,
            };
            stepper.place(node.joint, rest);
        }
    }

    /// Moves the strands along with a root that moves faster than the tuning lets turn into swing.
    fn carry_with_entity(
        &mut self,
        tuning: &SpringBoneTuning,
        step: &SpringBoneStep,
        simulated_sec: f32,
    ) {
        let moved = step.entity_position.offset_from(self.entity.position);
        let mut world_shift = (-moved).as_vec3();
        let distance = world_shift.length();
        let max_distance = tuning.inertia_clamp_speed_mps * simulated_sec;
        if distance > max_distance {
            world_shift *= max_distance / distance;
        }
        let shift = (step.entity_rotation.conjugate() * world_shift) * (1.0 / step.scale_or_one());

        let turned = self.entity.rotation != step.entity_rotation;
        if !turned && shift == Vec3::ZERO {
            return;
        }
        let turn = if turned {
            let max_angle_rad =
                tuning.inertia_clamp_turn_rate_deg_per_sec.to_radians() * simulated_sec;
            clamped_model_space_turn(self.entity.rotation, step.entity_rotation, max_angle_rad)
        } else {
            Quat::IDENTITY
        };
        let carry = |point: &mut Vec3| *point = turn * *point + shift;
        for joint in &mut self.joints {
            carry(&mut joint.current_tail);
            carry(&mut joint.previous_tail);
            carry(&mut joint.previous_head);
            carry(&mut joint.previous_rest_tail);
        }
        for collider in &mut self.colliders {
            carry(&mut collider.previous.start);
            carry(&mut collider.previous.end);
        }
    }

    fn pose_collider(&mut self, rig: &SpringBoneRig, index: usize, joint_matrix: &Mat4) {
        let collider = &mut self.colliders[index];
        collider.now = rig.colliders[index].posed(joint_matrix);
        if !self.initialized {
            collider.previous = collider.now;
        }
    }
}

impl Placement {
    fn of(matrix: &Mat4) -> Self {
        Self {
            position: matrix.w_axis.truncate(),
            rotation: extract_rotation(matrix),
        }
    }
}

struct StepTiming {
    step_count: u32,
    substep_sec: f32,
    simulated_sec: f32,
}

impl StepTiming {
    fn new(tuning: &SpringBoneTuning, step: &SpringBoneStep) -> Self {
        let delta_sec = step.delta_sec.max(0.0);
        let tick_sec = if step.tick_sec > 0.0 {
            step.tick_sec
        } else {
            delta_sec
        };
        let tick_count = if delta_sec > 0.0 {
            let max_ticks = tuning.max_catch_up_ticks.max(1) as f32;
            (delta_sec / tick_sec).round().clamp(1.0, max_ticks)
        } else {
            0.0
        };
        let step_count = tick_count as u32 * tuning.substeps.max(1);
        Self {
            step_count,
            substep_sec: if step_count > 0 {
                delta_sec / step_count as f32
            } else {
                0.0
            },
            simulated_sec: tick_count * tick_sec,
        }
    }
}

fn clamped_model_space_turn(previous: Quat, now: Quat, max_angle_rad: f32) -> Quat {
    let mut turn = (now.conjugate() * previous).normalize();
    if turn.w < 0.0 {
        turn = -turn;
    }
    let angle_rad = 2.0 * turn.w.clamp(-1.0, 1.0).acos();
    if angle_rad <= max_angle_rad {
        turn
    } else if angle_rad > 1e-6 {
        Quat::IDENTITY
            .slerp(turn, max_angle_rad / angle_rad)
            .normalize()
    } else {
        Quat::IDENTITY
    }
}

/// The tail, moved to the length of its bone.
fn with_length(tail: Vec3, head: Vec3, length: f32, fallback_direction: Vec3) -> Vec3 {
    let bone = tail - head;
    let length_squared = bone.dot(bone);
    if length_squared <= 1e-12 {
        head + fallback_direction * length
    } else {
        head + bone * (length / length_squared.sqrt())
    }
}

/// The unit vector at a right angle to `axis` that leans toward the first direction not parallel to it.
fn perpendicular_toward(axis: Vec3, directions: &[Vec3]) -> Vec3 {
    const MIN_LENGTH_SQUARED: f32 = 1e-10;
    for &direction in directions {
        let perpendicular = direction - axis * direction.dot(axis);
        let length_squared = perpendicular.dot(perpendicular);
        if length_squared > MIN_LENGTH_SQUARED {
            return perpendicular / length_squared.sqrt();
        }
    }
    let across_up = axis.cross(Vec3::Y);
    if across_up.dot(across_up) <= MIN_LENGTH_SQUARED {
        axis.cross(Vec3::X).normalize()
    } else {
        across_up.normalize()
    }
}

/// Where the end of a bone lies that turns about its head just out of the collider; `None` when it is already out, or
/// when no turn gets it out.
fn turned_out_of(
    collider: &ModelCollider,
    hit_radius: f32,
    head: Vec3,
    length: f32,
    fallback_direction: Vec3,
    tail: Vec3,
) -> Option<Vec3> {
    let closest = collider.closest_point(tail);
    let min_distance = collider.radius + hit_radius;
    let from_collider = tail - closest;
    if min_distance <= 0.0 || from_collider.dot(from_collider) >= min_distance * min_distance {
        return None;
    }
    let to_collider = closest - head;
    let center_distance = to_collider.length();
    if center_distance <= 1e-6 {
        return None;
    }
    let axis = to_collider / center_distance;
    let cos_limit = (length * length + center_distance * center_distance
        - min_distance * min_distance)
        / (2.0 * length * center_distance);
    if cos_limit >= 1.0 || cos_limit <= -1.0 {
        return None;
    }
    let direction = (tail - head) / length;
    let perpendicular = perpendicular_toward(axis, &[direction, fallback_direction]);
    let sin_limit = (1.0 - cos_limit * cos_limit).max(0.0).sqrt();
    Some(head + (axis * cos_limit + perpendicular * sin_limit) * length)
}

/// Nothing moves the top of a strand out of a collider. Trying to free the part beside it would throw the bone up, so
/// the collider shrinks there, the more the deeper the top is.
fn shrunk_beside_head(
    collider: ModelCollider,
    hit_radius: f32,
    head: Vec3,
    tail: Vec3,
) -> ModelCollider {
    const FADE_PER_DEPTH: f32 = 2.0;
    let gap = collider.distance(head) - hit_radius;
    if gap >= 0.0 {
        return collider;
    }
    let share = collider.closest_share_of_bone(head, tail);
    ModelCollider {
        radius: (collider.radius + gap * (1.0 - share) * FADE_PER_DEPTH).max(0.0),
        ..collider
    }
}

fn pushed_out_of(
    collider: &ModelCollider,
    hit_radius: f32,
    substep: &Substep,
    length: f32,
    tail: Vec3,
) -> Option<Vec3> {
    const MIN_CONTACT_SHARE: f32 = 0.1;
    let head = substep.head;
    let share = collider.closest_share_of_bone(head, tail);
    let probe_length = length * share;
    if share <= MIN_CONTACT_SHARE || probe_length <= MIN_BONE_LENGTH {
        return None;
    }
    let probe = head + (tail - head) * share;
    let freed = turned_out_of(
        collider,
        hit_radius,
        head,
        probe_length,
        substep.rest_direction,
        probe,
    )?;
    Some(head + (freed - head) * (length / probe_length))
}

fn turn_matrix(matrix: &Mat4, turn: Quat) -> Mat4 {
    let turned = |axis: Vec4| (turn * axis.truncate()).extend(0.0);
    Mat4::from_cols(
        turned(matrix.x_axis),
        turned(matrix.y_axis),
        turned(matrix.z_axis),
        matrix.w_axis,
    )
}

/// Where a joint and its tail are without swing, now and in the step before.
struct Rest {
    head: Vec3,
    tail: Vec3,
    direction: Vec3,
    length: f32,
    previous_head: Vec3,
    previous_tail: Vec3,
}

/// What stays the same over the substeps of one joint.
struct JointForces {
    force_step: Vec3,
    stiffness_step: f32,
    retention: f32,
    hit_radius: f32,
    pull_step: f32,
    max_contact_angle_rad: f32,
    /// The mean swing of the strands beside it, and how much of the way there one substep goes.
    side_swing: Vec3,
    side_step: f32,
}

struct Substep {
    is_last: bool,
    alpha: f32,
    head: Vec3,
    rest_direction: Vec3,
}

#[derive(Clone, Copy, Default)]
struct Tally {
    penetrations: u32,
    angle_clamps: u32,
    max_angular_speed_rad_per_sec: f32,
}

struct Stepper<'a, 'pose> {
    rig: &'a SpringBoneRig,
    sim: &'a mut SpringBoneSim,
    tuning: &'a SpringBoneTuning,
    step: &'a SpringBoneStep,
    pose: &'a mut SwungPose<'pose>,
    step_count: u32,
    force_gain: f32,
    retention_exponent: f32,
    max_inertia: f32,
    substep_rate_hz: f32,
    /// The share of an anchor's motion that takes the strand along without swing.
    anchor_carry: f32,
    tally: Tally,
}

impl<'a, 'pose> Stepper<'a, 'pose> {
    fn new(
        rig: &'a SpringBoneRig,
        sim: &'a mut SpringBoneSim,
        tuning: &'a SpringBoneTuning,
        step: &'a SpringBoneStep,
        timing: &StepTiming,
        pose: &'a mut SwungPose<'pose>,
    ) -> Self {
        let substep_sec = timing.substep_sec;
        let inverse_scale = 1.0 / step.scale_or_one();
        let reference_hz = tuning.reference_rate_hz.max(1.0);
        let anchor_inertia = tuning.anchor_inertia_scale * step.anchor_inertia_scale;
        let carries = sim.initialized && timing.step_count > 0;
        Self {
            step_count: timing.step_count,
            force_gain: substep_sec * substep_sec * reference_hz * inverse_scale,
            retention_exponent: substep_sec * reference_hz,
            max_inertia: tuning.max_tail_speed_mps.max(0.0) * substep_sec * inverse_scale,
            substep_rate_hz: if substep_sec > 0.0 {
                1.0 / substep_sec
            } else {
                0.0
            },
            anchor_carry: if carries {
                1.0 - anchor_inertia.clamp(0.0, 1.0)
            } else {
                0.0
            },
            tally: Tally::default(),
            rig,
            sim,
            tuning,
            step,
            pose,
        }
    }

    fn solve_node(&mut self, joint: u32, sim_joint: Option<u32>) {
        let rest = self.rest_matrix(joint);
        let solved = match sim_joint {
            Some(sim_joint) => {
                let followed = self.follow_body(sim_joint as usize, &rest);
                let solved = self.solve_joint(sim_joint as usize, &followed);
                self.pose_driven_colliders(sim_joint as usize, &solved);
                solved
            }
            None => rest,
        };
        self.place(joint, solved);
    }

    fn rest_matrix(&self, joint: u32) -> Mat4 {
        let index = joint as usize;
        let local = self.pose.local_poses[index].to_matrix();
        match self.pose.skeleton.joints[index].parent {
            Some(parent) => self.pose.model_matrices[parent as usize] * local,
            None => local,
        }
    }

    fn place(&mut self, joint: u32, matrix: Mat4) {
        let index = joint as usize;
        self.pose.model_matrices[index] = matrix;
        self.pose.skinning_matrices[index] =
            matrix * self.pose.skeleton.joints[index].inverse_bind_matrix;
    }

    fn pose_driven_colliders(&mut self, sim_joint: usize, solved: &Mat4) {
        let sim_joint = &self.rig.sim_joints[sim_joint];
        if sim_joint.driven_colliders.is_empty() {
            return;
        }
        let model_matrices = &self.pose.model_matrices;
        let swung = *solved * model_matrices[sim_joint.joint as usize].inverse();
        for &collider in &sim_joint.driven_colliders {
            let carrier = self.rig.colliders[collider as usize].joint;
            let matrix = swung * model_matrices[carrier as usize];
            self.sim.pose_collider(self.rig, collider as usize, &matrix);
        }
    }

    fn rest_tail_local(&self, joint: &SimJoint) -> Vec3 {
        let mut tail = joint.virtual_tail;
        let path = joint.tail_path.iter().rev();
        for local in path.map(|&step| &self.pose.local_poses[step as usize]) {
            tail = local.to_matrix().transform_point3(tail);
        }
        tail
    }

    fn solve_joint(&mut self, index: usize, rest_matrix: &Mat4) -> Mat4 {
        let joint = &self.rig.sim_joints[index];
        let head = rest_matrix.w_axis.truncate();
        let tail = rest_matrix.transform_point3(self.rest_tail_local(joint));
        let length = (tail - head).length();
        let time_passes = self.step_count > 0;
        let swing = &mut self.sim.joints[index];
        if length <= MIN_BONE_LENGTH {
            if time_passes {
                swing.current_tail = head;
                swing.previous_tail = head;
                swing.previous_head = head;
                swing.previous_rest_tail = tail;
            }
            return *rest_matrix;
        }
        if !self.sim.initialized {
            swing.current_tail = tail;
            swing.previous_tail = tail;
            swing.previous_head = head;
            swing.previous_rest_tail = tail;
        }
        let rest = Rest {
            head,
            tail,
            direction: (tail - head) / length,
            length,
            previous_head: swing.previous_head,
            previous_tail: swing.previous_rest_tail,
        };
        let (mut current, mut previous) = (swing.current_tail, swing.previous_tail);
        if time_passes {
            (current, previous) = self.simulate(joint, &rest, current, previous);
            let swing = &mut self.sim.joints[index];
            swing.current_tail = current;
            swing.previous_tail = previous;
            swing.previous_head = head;
            swing.previous_rest_tail = tail;
        } else if ((current - head).length() - length).abs() > length * 1e-4 {
            current = with_length(current, head, length, rest.direction);
        }
        let direction = ((current - head) / length).normalize();
        turn_matrix(
            rest_matrix,
            shortest_arc_rotation(rest.direction, direction),
        )
    }

    fn animated_tail(&self, joint: &SimJoint) -> Vec3 {
        self.pose.model_matrices[joint.tail_joint() as usize].transform_point3(joint.virtual_tail)
    }

    /// Measures how far the body pushes every strand from its animated place. Reads the animated matrices of all
    /// strands, so it comes before the first joint is solved.
    fn measure_body_shifts(&mut self) {
        for (index, joint) in self.rig.sim_joints.iter().enumerate() {
            self.sim.joints[index].own_body_shift = self.body_shift(joint);
        }
    }

    /// How far the body parts beside the tail push it outward from its animated place.
    fn body_shift(&self, joint: &SimJoint) -> Vec3 {
        let tail = self.animated_tail(joint);
        let mut shift = Vec3::ZERO;
        let mut total_weight = 0.0;
        for body in &joint.near_bodies {
            let carrier = self.rig.colliders[body.collider as usize].joint;
            let matrix = &self.pose.model_matrices[carrier as usize];
            let outward = matrix.transform_vector3(body.outward).normalize();
            let carried = (matrix.transform_point3(body.bind_tail) - tail).dot(outward);
            let gap = self.sim.colliders[body.collider as usize]
                .now
                .distance(tail);
            shift += outward * (carried.min(body.bind_gap - gap).max(0.0) * body.weight);
            total_weight += body.weight;
        }
        shift * (self.tuning.body_follow_fraction.clamp(0.0, 1.0) / total_weight.max(1.0))
    }

    /// The mean with the linked neighbors, so a strand that a body part pushes takes the cloth beside it along. It
    /// comes from the animated pose alone, so it adds no momentum.
    fn shared_body_shift(&self, index: usize) -> Vec3 {
        let sides = &self.rig.sim_joints[index].sides;
        let mut sum = self.sim.joints[index].own_body_shift;
        for &side in sides {
            sum += self.sim.joints[side as usize].own_body_shift;
        }
        sum / (sides.len() + 1) as f32
    }

    /// `rest_matrix` turned so that the strand's rest pose moves along with the body parts beside it. Reads the joint's
    /// animated matrix, so it comes before that is overwritten.
    fn follow_body(&mut self, index: usize, rest_matrix: &Mat4) -> Mat4 {
        let joint = &self.rig.sim_joints[index];
        let (parent_shift, parent_turn) = match joint.parent {
            Some(parent) => {
                let parent = &self.sim.joints[parent as usize];
                (parent.follow_shift, parent.follow_turn)
            }
            None => (Vec3::ZERO, Quat::IDENTITY),
        };
        let animated = &self.pose.model_matrices[joint.joint as usize];
        let shift = self.shared_body_shift(index);
        let bone = self.animated_tail(joint) - animated.w_axis.truncate();
        let moved_bone = bone + shift - parent_shift;
        let lengths = bone.length() * moved_bone.length();
        let can_turn = lengths.is_finite() && lengths > MIN_BONE_LENGTH * MIN_BONE_LENGTH;
        let turn = if can_turn {
            shortest_arc_rotation(bone.normalize(), moved_bone.normalize())
        } else {
            parent_turn
        };
        // The parent already swung by parent_swing, so only the part of the turn that it does not have is added.
        let followed = if turn == parent_turn {
            *rest_matrix
        } else {
            let parent_swing =
                extract_rotation(rest_matrix) * extract_rotation(animated).conjugate();
            let added = parent_swing * parent_turn.conjugate() * turn * parent_swing.conjugate();
            turn_matrix(rest_matrix, added.normalize())
        };
        let swing = &mut self.sim.joints[index];
        swing.follow_shift = if can_turn { shift } else { parent_shift };
        swing.follow_turn = turn;
        followed
    }

    /// The tail after all substeps, and one substep before.
    fn simulate(
        &mut self,
        joint: &SimJoint,
        rest: &Rest,
        mut current: Vec3,
        mut previous: Vec3,
    ) -> (Vec3, Vec3) {
        let forces = self.joint_forces(joint, rest.head);
        let anchor_path = self.anchor_path(joint);
        let mut start_alpha = 0.0;
        for number in 0..self.step_count {
            let substep = self.substep(rest, number);
            if let Some((from, to)) = &anchor_path {
                let carry = self.anchor_carry(from, to, start_alpha, substep.alpha);
                current = carry(current);
                previous = carry(previous);
            }
            let mut next = self.predict_tail(joint, &forces, &substep, rest, current, previous);
            next = self.constrain_tail(joint, &forces, &substep, rest.length, next);
            let cos_step =
                (next - substep.head).dot(current - substep.head) / (rest.length * rest.length);
            let speed_rad_per_sec = cos_step.clamp(-1.0, 1.0).acos() * self.substep_rate_hz;
            let fastest = &mut self.tally.max_angular_speed_rad_per_sec;
            *fastest = fastest.max(speed_rad_per_sec);
            previous = current;
            current = next;
            start_alpha = substep.alpha;
        }
        (current, previous)
    }

    fn joint_forces(&self, joint: &SimJoint, head: Vec3) -> JointForces {
        let (tuning, step, swing) = (self.tuning, self.step, &joint.swing);
        let to_model = step.entity_rotation.conjugate();
        let gravity = swing.gravity_power * (tuning.gravity_scale * step.gravity_scale);
        let mut force =
            to_model * (swing.gravity_direction * gravity) - Vec3::NEG_Z * step.headwind_strength;
        let wind = &tuning.wind;
        if step.wind_scale != 0.0 && (wind.strength != 0.0 || wind.gust_strength != 0.0) {
            let offset = step.entity_rotation * (head * step.scale_or_one());
            let position = step.entity_position.translated(offset);
            force += to_model * (wind.force_at(step.sim_time_sec, position) * step.wind_scale);
        }
        let share_per_substep = |share: f32| 1.0 - (1.0 - share).powf(self.retention_exponent);

        let (mut side_swing, mut side_step) = (Vec3::ZERO, 0.0);
        if !joint.sides.is_empty() && self.sim.initialized {
            for &side in &joint.sides {
                let side = &self.sim.joints[side as usize];
                side_swing += side.current_tail - side.previous_rest_tail;
            }
            side_swing /= joint.sides.len() as f32;
            side_step = share_per_substep(tuning.side_share_fraction.clamp(0.0, 1.0));
        }
        let drag = swing.drag_force * (tuning.drag_scale * step.drag_scale);
        let stiffness = swing.stiffness * (tuning.stiffness_scale * step.stiffness_scale);
        JointForces {
            force_step: force * self.force_gain,
            stiffness_step: stiffness * self.force_gain,
            retention: (1.0 - drag).clamp(0.0, 1.0).powf(self.retention_exponent),
            hit_radius: swing.hit_radius * tuning.hit_radius_scale,
            pull_step: if swing.pull_toward_pose > 0.0 {
                share_per_substep(swing.pull_toward_pose)
            } else {
                0.0
            },
            max_contact_angle_rad: (swing.max_angle_rad * tuning.contact_angle_scale.max(1.0))
                .min(PI),
            side_swing,
            side_step,
        }
    }

    /// The way of the anchor since the last step, when the strand is carried along it.
    fn anchor_path(&self, joint: &SimJoint) -> Option<(Placement, Placement)> {
        if self.anchor_carry <= 0.0 {
            return None;
        }
        let anchor = joint.anchor? as usize;
        let from = self.sim.anchors[anchor];
        let anchor_joint = self.rig.anchor_joints[anchor];
        let mut to = Placement::of(&self.pose.model_matrices[anchor_joint as usize]);
        if from.rotation.dot(to.rotation) < 0.0 {
            to.rotation = -to.rotation;
        }
        (from != to).then_some((from, to))
    }

    fn anchor_carry(
        &self,
        from: &Placement,
        to: &Placement,
        start_alpha: f32,
        end_alpha: f32,
    ) -> impl Fn(Vec3) -> Vec3 + use<> {
        let pivot = from.position.lerp(to.position, start_alpha);
        let pivot_end = from.position.lerp(to.position, end_alpha);
        let rotation_at = |alpha| from.rotation.slerp(to.rotation, alpha);
        let turn = (rotation_at(end_alpha) * rotation_at(start_alpha).conjugate()).normalize();
        let carried_turn = Quat::IDENTITY.slerp(turn, self.anchor_carry).normalize();
        let shift = (pivot_end - pivot) * self.anchor_carry;
        move |point| pivot + carried_turn * (point - pivot) + shift
    }

    fn substep(&self, rest: &Rest, number: u32) -> Substep {
        if number + 1 == self.step_count {
            return Substep {
                is_last: true,
                alpha: 1.0,
                head: rest.head,
                rest_direction: rest.direction,
            };
        }
        let alpha = (number + 1) as f32 * (1.0 / self.step_count as f32);
        let head = rest.previous_head.lerp(rest.head, alpha);
        let bone = rest.previous_tail.lerp(rest.tail, alpha) - head;
        let length_squared = bone.dot(bone);
        Substep {
            is_last: false,
            alpha,
            head,
            rest_direction: if length_squared > MIN_BONE_LENGTH * MIN_BONE_LENGTH {
                bone / length_squared.sqrt()
            } else {
                rest.direction
            },
        }
    }

    fn predict_tail(
        &self,
        joint: &SimJoint,
        forces: &JointForces,
        substep: &Substep,
        rest: &Rest,
        current: Vec3,
        previous: Vec3,
    ) -> Vec3 {
        let (head, direction, length) = (substep.head, substep.rest_direction, rest.length);
        let on_bone = |tail: Vec3| with_length(tail, head, length, direction);
        let rest_tail = head + direction * length;
        let mut next = rest_tail;
        if joint.turns_as_rod {
            let toward = rest_tail - current;
            let distance = toward.length();
            if distance > self.max_inertia {
                next = on_bone(current + toward * (self.max_inertia / distance));
            }
        } else {
            let mut inertia = (current - previous) * forces.retention;
            let distance = inertia.length();
            if distance > self.max_inertia {
                inertia *= self.max_inertia / distance;
            }
            let moved = current + inertia + forces.force_step + direction * forces.stiffness_step;
            next = on_bone(moved + (rest_tail - moved) * forces.pull_step);
        }
        if forces.side_step > 0.0 {
            let swing = next - rest_tail;
            next = on_bone(next + (forces.side_swing - swing) * forces.side_step);
        }
        next
    }

    fn constrain_tail(
        &mut self,
        joint: &SimJoint,
        forces: &JointForces,
        substep: &Substep,
        length: f32,
        mut tail: Vec3,
    ) -> Vec3 {
        tail = self.limit_swing(joint, substep, length, joint.swing.max_angle_rad, tail);
        if !joint.collider_refs.is_empty() {
            tail = self.resolve_colliders(joint, forces, substep, length, tail);
            tail = self.limit_swing(joint, substep, length, forces.max_contact_angle_rad, tail);
        }
        tail
    }

    fn limit_swing(
        &mut self,
        joint: &SimJoint,
        substep: &Substep,
        length: f32,
        max_angle_rad: f32,
        tail: Vec3,
    ) -> Vec3 {
        if joint.swing.max_angle_rad <= 0.0 || joint.turns_as_rod {
            return tail;
        }
        let direction = (tail - substep.head) / length;
        let (sin_max, cos_max) = max_angle_rad.sin_cos();
        if direction.dot(substep.rest_direction) >= cos_max {
            return tail;
        }
        self.tally.angle_clamps += 1;
        let perpendicular = perpendicular_toward(substep.rest_direction, &[direction]);
        substep.head + (substep.rest_direction * cos_max + perpendicular * sin_max) * length
    }

    fn resolve_colliders(
        &mut self,
        joint: &SimJoint,
        forces: &JointForces,
        substep: &Substep,
        length: f32,
        mut tail: Vec3,
    ) -> Vec3 {
        for _ in 0..self.tuning.collision_iterations {
            for collider_ref in &joint.collider_refs {
                let SimCollider { now, previous } =
                    self.sim.colliders[collider_ref.collider as usize];
                let mut collider = if substep.is_last {
                    now
                } else {
                    ModelCollider {
                        start: previous.start.lerp(now.start, substep.alpha),
                        end: previous.end.lerp(now.end, substep.alpha),
                        radius: previous.radius.lerp(now.radius, substep.alpha),
                    }
                };
                let allowance = if joint.sides.is_empty() {
                    collider_ref.allowance
                } else {
                    0.0
                };
                let hit_radius = (forces.hit_radius - allowance).max(0.0);
                let too_deep = (allowance - forces.hit_radius).max(0.0);
                collider.radius = (collider.radius - too_deep).max(0.0);
                if joint.parent.is_none() {
                    collider = shrunk_beside_head(collider, hit_radius, substep.head, tail);
                }
                if let Some(freed) = pushed_out_of(&collider, hit_radius, substep, length, tail) {
                    tail = freed;
                    self.tally.penetrations += 1;
                }
            }
        }
        tail
    }
}
