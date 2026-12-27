//! What swings on one character: the chains of its avatar, resolved against its skeleton.

use std::f32::consts::PI;

use plana_asset::skeleton::Skeleton;
use plana_asset::spring_bones::{Spring, SpringBoneSet, SpringJoint, Swing};
use plana_core::math::{Mat4, Vec3, mix, safe_normalize};

pub(crate) const MIN_BONE_LENGTH: f32 = 1e-6;

#[derive(Clone, Debug, Default)]
pub struct SpringBoneRig {
    pub chain_count: u32,
    pub joints_over_budget: u32,
    /// Every joint that moves with the springs, parents first.
    pub nodes: Vec<RigNode>,
    pub sim_joints: Vec<SimJoint>,
    /// The nearest joints above the chains that do not swing.
    pub anchor_joints: Vec<u32>,
    pub colliders: Vec<RigCollider>,
}

#[derive(Clone, Copy, Debug)]
pub struct RigNode {
    pub joint: u32,
    /// `None` for a joint that only hangs below one that swings.
    pub sim_joint: Option<u32>,
}

/// A joint that swings. Its tail is the point at its end: the last joint of `tail_path`, or `virtual_tail` from there.
#[derive(Clone, Debug)]
pub struct SimJoint {
    pub joint: u32,
    pub tail_path: Vec<u32>,
    pub virtual_tail: Vec3,
    pub swing: Swing,
    /// A chain of rigid joints that turns as one piece at its first joint.
    pub turns_as_rod: bool,
    /// The simulated joint above this one.
    pub parent: Option<u32>,
    pub anchor: Option<u32>,
    /// Simulated joints of the strands beside this one.
    pub sides: Vec<u32>,
    pub collider_refs: Vec<ColliderRef>,
    /// Colliders that this joint carries.
    pub driven_colliders: Vec<u32>,
    pub near_bodies: Vec<NearBody>,
}

#[derive(Clone, Copy, Debug)]
pub struct ColliderRef {
    pub collider: u32,
    /// How deep the strand is in the collider in the bind pose; it may stay that deep.
    pub allowance: f32,
}

/// A body collider right beside a joint's tail in the bind pose. When it moves outward, it pushes the tail's rest pose
/// along to keep the gap they have in the bind pose.
#[derive(Clone, Copy, Debug)]
pub struct NearBody {
    pub collider: u32,
    pub weight: f32,
    pub bind_gap: f32,
    /// In the space of the collider's joint, as `outward`.
    pub bind_tail: Vec3,
    pub outward: Vec3,
}

/// A capsule, or a sphere when `tail` is `None`.
#[derive(Clone, Copy, Debug)]
pub struct RigCollider {
    pub joint: u32,
    pub offset: Vec3,
    pub tail: Option<Vec3>,
    pub radius: f32,
}

/// A collider in the space of the model.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct ModelCollider {
    pub start: Vec3,
    /// `start` for a sphere.
    pub end: Vec3,
    pub radius: f32,
}

impl RigCollider {
    pub(crate) fn posed(&self, joint_matrix: &Mat4) -> ModelCollider {
        ModelCollider {
            start: joint_matrix.transform_point(self.offset),
            end: joint_matrix.transform_point(self.tail.unwrap_or(self.offset)),
            radius: self.radius * joint_matrix.0[0].xyz().length(),
        }
    }
}

impl ModelCollider {
    pub(crate) fn closest_point(&self, point: Vec3) -> Vec3 {
        let segment = self.end - self.start;
        let length_squared = segment.dot(segment);
        if length_squared <= 1e-12 {
            return self.start;
        }
        let share = (point - self.start).dot(segment) / length_squared;
        self.start + segment * share.clamp(0.0, 1.0)
    }

    /// Negative inside.
    pub(crate) fn distance(&self, point: Vec3) -> f32 {
        (point - self.closest_point(point)).length() - self.radius
    }

    /// How far along a bone (0 to 1) the point nearest to the middle line lies.
    pub(crate) fn closest_share_of_bone(&self, head: Vec3, tail: Vec3) -> f32 {
        let (bone, line) = (tail - head, self.end - self.start);
        let from_start = head - self.start;
        let (bone_squared, line_squared) = (bone.dot(bone), line.dot(line));
        if bone_squared <= 1e-12 {
            return 0.0;
        }
        let along_bone = bone.dot(from_start);
        let nearest_to_start = (-along_bone / bone_squared).clamp(0.0, 1.0);
        if line_squared <= 1e-12 {
            return nearest_to_start;
        }
        let both = bone.dot(line);
        let along_line = line.dot(from_start);
        let denominator = bone_squared * line_squared - both * both;
        let share = if denominator > 1e-12 {
            ((both * along_line - along_bone * line_squared) / denominator).clamp(0.0, 1.0)
        } else {
            0.0
        };
        let share_of_line = (both * share + along_line) / line_squared;
        if share_of_line < 0.0 {
            nearest_to_start
        } else if share_of_line > 1.0 {
            ((both - along_bone) / bone_squared).clamp(0.0, 1.0)
        } else {
            share
        }
    }
}

impl SimJoint {
    pub(crate) fn tail_joint(&self) -> u32 {
        self.tail_path.last().copied().unwrap_or(self.joint)
    }
    fn tail_in(&self, model_matrices: &[Mat4]) -> Vec3 {
        model_matrices[self.tail_joint() as usize].transform_point(self.virtual_tail)
    }
}

impl SpringBoneRig {
    pub fn new(skeleton: &Skeleton, set: &SpringBoneSet, max_joints: u32) -> Self {
        let mut builder = RigBuilder::new(skeleton);
        let rig_collider_of = builder.add_colliders(set);
        for spring in &set.springs {
            builder.add_spring(set, spring, &rig_collider_of, max_joints);
        }
        if builder.rig.sim_joints.is_empty() {
            return Self {
                joints_over_budget: builder.rig.joints_over_budget,
                ..Self::default()
            };
        }
        builder.link_sides(set);
        builder.link_parents();
        builder.add_nodes();
        builder.add_anchors();
        let bind_model = skeleton.bind_model_matrices();
        let driver_of = builder.find_drivers();
        builder.choose_collider_refs(&bind_model, &driver_of);
        builder.find_near_bodies(&bind_model, &driver_of);
        builder.rig
    }
}

struct RigBuilder<'a> {
    skeleton: &'a Skeleton,
    rig: SpringBoneRig,
    sim_joint_of: Vec<Option<u32>>,
    /// The joint swings or hangs below one that does.
    moves: Vec<bool>,
}

fn resolve_joint(skeleton: &Skeleton, name: &str, cached: Option<u32>) -> Option<u32> {
    cached
        .filter(|&index| {
            let joint = skeleton.joints.get(index as usize);
            joint.is_some_and(|joint| name.is_empty() || joint.name == name)
        })
        .or_else(|| {
            (!name.is_empty())
                .then(|| skeleton.find_joint(name))
                .flatten()
        })
}

fn within_limits(source: &Swing) -> Swing {
    Swing {
        hit_radius: source.hit_radius.max(0.0),
        stiffness: source.stiffness.max(0.0),
        gravity_direction: safe_normalize(source.gravity_direction, -Vec3::UP),
        drag_force: source.drag_force.clamp(0.0, 1.0),
        max_angle_rad: if source.max_angle_rad > 0.0 && source.max_angle_rad < PI {
            source.max_angle_rad
        } else {
            0.0
        },
        pull_toward_pose: source.pull_toward_pose.clamp(0.0, 1.0),
        ..source.clone()
    }
}

impl<'a> RigBuilder<'a> {
    fn new(skeleton: &'a Skeleton) -> Self {
        Self {
            skeleton,
            rig: SpringBoneRig::default(),
            sim_joint_of: vec![None; skeleton.joints.len()],
            moves: vec![false; skeleton.joints.len()],
        }
    }

    fn parent(&self, joint: u32) -> Option<u32> {
        self.skeleton.joints[joint as usize].parent
    }
    fn sim_joint_of(&self, joint: u32) -> Option<u32> {
        self.sim_joint_of[joint as usize]
    }
    /// The joint and all above it.
    fn upward(&self, joint: Option<u32>) -> impl Iterator<Item = u32> + '_ {
        std::iter::successors(joint, |&joint| self.parent(joint))
    }

    /// For each collider of the set its index in the rig.
    fn add_colliders(&mut self, set: &SpringBoneSet) -> Vec<Option<u32>> {
        let mut rig_collider_of = Vec::with_capacity(set.colliders.len());
        for source in &set.colliders {
            let joint = resolve_joint(self.skeleton, &source.joint_name, source.joint_index);
            rig_collider_of.push(joint.map(|joint| {
                self.rig.colliders.push(RigCollider {
                    joint,
                    offset: source.offset,
                    tail: source.is_capsule.then_some(source.tail),
                    radius: source.radius.max(0.0),
                });
                self.rig.colliders.len() as u32 - 1
            }));
        }
        rig_collider_of
    }

    fn add_spring(
        &mut self,
        set: &SpringBoneSet,
        spring: &Spring,
        rig_collider_of: &[Option<u32>],
        max_joints: u32,
    ) {
        let mut collider_refs: Vec<ColliderRef> = Vec::new();
        let groups = spring.collider_group_indices.iter();
        for group in groups.filter_map(|&group| set.collider_groups.get(group as usize)) {
            for &index in &group.collider_indices {
                if let Some(&Some(collider)) = rig_collider_of.get(index as usize)
                    && collider_refs.iter().all(|known| known.collider != collider)
                {
                    collider_refs.push(ColliderRef {
                        collider,
                        allowance: 0.0,
                    });
                }
            }
        }

        let chain = self.resolve_chain(spring);
        let count = chain.len();
        let has_virtual_tail =
            count == spring.joints.len() && spring.end_tail_local_offset.length() > MIN_BONE_LENGTH;
        // A chain of rigid joints only turns as one piece at its first joint, and only when it can hit something.
        let is_rod = !collider_refs.is_empty()
            && count > 0
            && spring.joints[..count - 1]
                .iter()
                .all(|joint| joint.swing.turns_with_parent);
        let is_rigid = |index: usize| spring.joints[index].swing.turns_with_parent;
        let mut any_simulated = false;
        for (index, &joint) in chain.iter().enumerate() {
            if index + 1 == count && !has_virtual_tail {
                break;
            }
            let turns_as_rod = is_rigid(index) && index == 0 && is_rod;
            if is_rigid(index) && !turns_as_rod {
                continue;
            }
            if self.rig.sim_joints.len() >= max_joints as usize {
                self.rig.joints_over_budget += 1;
                continue;
            }
            let mut tail = index;
            while tail + 1 < count && (tail == index || is_rigid(tail)) {
                tail += 1;
            }
            let ends_in_virtual_tail =
                has_virtual_tail && (tail == index || (tail + 1 == count && is_rigid(tail)));
            self.sim_joint_of[joint as usize] = Some(self.rig.sim_joints.len() as u32);
            self.rig.sim_joints.push(SimJoint {
                joint,
                tail_path: chain[index + 1..=tail].to_vec(),
                virtual_tail: if ends_in_virtual_tail {
                    spring.end_tail_local_offset
                } else {
                    Vec3::ZERO
                },
                swing: within_limits(&spring.joints[index].swing),
                turns_as_rod,
                parent: None,
                anchor: None,
                sides: Vec::new(),
                collider_refs: collider_refs.clone(),
                driven_colliders: Vec::new(),
                near_bodies: Vec::new(),
            });
            any_simulated = true;
        }
        self.rig.chain_count += u32::from(any_simulated);
    }

    /// The joints of a spring until the first that is missing, taken or not below the one before it.
    fn resolve_chain(&self, spring: &Spring) -> Vec<u32> {
        let mut chain: Vec<u32> = Vec::new();
        for source in &spring.joints {
            match self.resolve_spring_joint(source) {
                Some(joint)
                    if self.sim_joint_of(joint).is_none()
                        && (chain.is_empty() || self.parent(joint) == chain.last().copied()) =>
                {
                    chain.push(joint);
                }
                _ => break,
            }
        }
        chain
    }
    fn resolve_spring_joint(&self, joint: &SpringJoint) -> Option<u32> {
        resolve_joint(self.skeleton, &joint.joint_name, joint.joint_index)
    }

    fn link_sides(&mut self, set: &SpringBoneSet) {
        for source in set.springs.iter().flat_map(|spring| &spring.joints) {
            if source.side_joint_names.is_empty() {
                continue;
            }
            let joint = self.resolve_spring_joint(source);
            let Some(sim_joint) = joint.and_then(|joint| self.sim_joint_of(joint)) else {
                continue;
            };
            if self.rig.sim_joints[sim_joint as usize].turns_as_rod {
                continue;
            }
            self.rig.sim_joints[sim_joint as usize].sides = source
                .side_joint_names
                .iter()
                .filter_map(|name| self.sim_joint_of(resolve_joint(self.skeleton, name, None)?))
                .filter(|&side| side != sim_joint)
                .collect();
        }
    }

    fn link_parents(&mut self) {
        for index in 0..self.rig.sim_joints.len() {
            let above = self.parent(self.rig.sim_joints[index].joint);
            let parent = self
                .upward(above)
                .find_map(|joint| self.sim_joint_of(joint));
            self.rig.sim_joints[index].parent = parent;
        }
    }

    fn add_nodes(&mut self) {
        let joint_count = self.skeleton.joints.len();
        let mut depth = vec![0_u32; joint_count];
        for joint in 0..joint_count {
            if let Some(parent) = self.parent(joint as u32) {
                depth[joint] = depth[parent as usize] + 1;
            }
        }
        let mut shallowest_first: Vec<u32> = (0..joint_count as u32).collect();
        shallowest_first.sort_by_key(|&joint| depth[joint as usize]);
        for joint in shallowest_first {
            let sim_joint = self.sim_joint_of(joint);
            let parent_moves = self
                .parent(joint)
                .is_some_and(|parent| self.moves[parent as usize]);
            if sim_joint.is_some() || parent_moves {
                self.moves[joint as usize] = true;
                self.rig.nodes.push(RigNode { joint, sim_joint });
            }
        }
    }

    fn add_anchors(&mut self) {
        for index in 0..self.rig.sim_joints.len() {
            let joint = self.rig.sim_joints[index].joint;
            let anchor_joint = self
                .upward(Some(joint))
                .find(|&above| !self.moves[above as usize]);
            let Some(anchor_joint) = anchor_joint else {
                continue;
            };
            let anchors = &mut self.rig.anchor_joints;
            let known = anchors.iter().position(|&known| known == anchor_joint);
            let anchor = known.unwrap_or_else(|| {
                anchors.push(anchor_joint);
                anchors.len() - 1
            });
            self.rig.sim_joints[index].anchor = Some(anchor as u32);
        }
    }

    /// For each collider the simulated joint that carries it, if any.
    fn find_drivers(&mut self) -> Vec<Option<u32>> {
        let colliders = self.rig.colliders.iter();
        let driver_of: Vec<Option<u32>> = colliders
            .map(|collider| {
                self.upward(Some(collider.joint))
                    .find_map(|joint| self.sim_joint_of(joint))
            })
            .collect();
        for (collider, driver) in driver_of.iter().enumerate() {
            if let Some(driver) = driver {
                let driver = &mut self.rig.sim_joints[*driver as usize];
                driver.driven_colliders.push(collider as u32);
            }
        }
        driver_of
    }

    /// Keeps the colliders a joint can meet. Those that other cloth carries come first: the body has the last word when
    /// both push a joint.
    fn choose_collider_refs(&mut self, bind_model: &[Mat4], driver_of: &[Option<u32>]) {
        let mut node_rank = vec![0; self.skeleton.joints.len()];
        for (rank, node) in self.rig.nodes.iter().enumerate() {
            node_rank[node.joint as usize] = rank;
        }
        let joint_of: Vec<u32> = self.rig.sim_joints.iter().map(|sim| sim.joint).collect();
        let bind_colliders = self.bind_colliders(bind_model);
        for sim in &mut self.rig.sim_joints {
            let head = bind_model[sim.joint as usize].0[3].xyz();
            let tail = sim.tail_in(bind_model);
            let reach = (tail - head).length() + sim.swing.hit_radius;
            let rank = node_rank[sim.joint as usize];
            sim.collider_refs.retain(|known| {
                driver_of[known.collider as usize].is_none_or(|driver| {
                    node_rank[joint_of[driver as usize] as usize] < rank
                        && bind_colliders[known.collider as usize].distance(tail) <= reach
                })
            });
            sim.collider_refs
                .sort_by_key(|known| driver_of[known.collider as usize].is_none());
            for known in &mut sim.collider_refs {
                let collider = &bind_colliders[known.collider as usize];
                let nearest = mix(head, tail, collider.closest_share_of_bone(head, tail));
                known.allowance = (sim.swing.hit_radius - collider.distance(nearest)).max(0.0);
            }
        }
    }

    fn bind_colliders(&self, bind_model: &[Mat4]) -> Vec<ModelCollider> {
        let colliders = self.rig.colliders.iter();
        colliders
            .map(|collider| collider.posed(&bind_model[collider.joint as usize]))
            .collect()
    }

    /// Weighs each body collider from 1 at its surface to 0 one radius away. A body part that carries the strand is
    /// left out: the strand already moves with it.
    fn find_near_bodies(&mut self, bind_model: &[Mat4], driver_of: &[Option<u32>]) {
        let bind_colliders = self.bind_colliders(bind_model);
        for index in 0..self.rig.sim_joints.len() {
            let sim = &self.rig.sim_joints[index];
            if sim.turns_as_rod {
                continue;
            }
            let anchor_joint = sim
                .anchor
                .map(|anchor| self.rig.anchor_joints[anchor as usize]);
            let tail = sim.tail_in(bind_model);
            let mut near_bodies = Vec::new();
            for &ColliderRef { collider, .. } in &sim.collider_refs {
                let carrier = self.rig.colliders[collider as usize].joint;
                if driver_of[collider as usize].is_some()
                    || self.upward(anchor_joint).any(|joint| joint == carrier)
                {
                    continue;
                }
                let body = &bind_colliders[collider as usize];
                let outward = tail - body.closest_point(tail);
                let distance = outward.length();
                if distance > MIN_BONE_LENGTH && distance < 2.0 * body.radius {
                    let to_collider = bind_model[carrier as usize].inverse();
                    near_bodies.push(NearBody {
                        collider,
                        weight: (2.0 - distance / body.radius).min(1.0),
                        bind_gap: distance - body.radius,
                        bind_tail: to_collider.transform_point(tail),
                        outward: to_collider.transform_direction(outward),
                    });
                }
            }
            self.rig.sim_joints[index].near_bodies = near_bodies;
        }
    }
}
