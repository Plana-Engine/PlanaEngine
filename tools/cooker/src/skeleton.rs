//! The model's one skeleton: the order of its joints, its data and its cooked file.

use std::collections::BTreeMap;

use crate::format::{
    self, AssetKind, Chunk, Cooked, MAX_SKELETON_JOINTS, SkeletonHeader, SkeletonJointRecord, chunk,
};
use crate::mmd_rig::MmdRig;
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result, ResultContext};
use plana_core::math::{Mat4, Quat, Vec3};
use plana_core::uuid::Uuid;

#[derive(Clone, Debug)]
pub struct Joint {
    pub name: String,
    pub parent_index: i32,
    pub bind_translation: Vec3,
    pub bind_rotation: Quat,
    pub bind_scale: Vec3,
    pub inverse_bind_matrix: Mat4,
}

impl Default for Joint {
    fn default() -> Self {
        Self {
            name: String::new(),
            parent_index: -1,
            bind_translation: Vec3::ZERO,
            bind_rotation: Quat::IDENTITY,
            bind_scale: Vec3::splat(1.0),
            inverse_bind_matrix: Mat4::IDENTITY,
        }
    }
}

#[derive(Clone, Default)]
pub struct Skeleton {
    pub logical_path: String,
    pub root_joint_index: u32,
    pub joints: Vec<Joint>,
    pub mmd_rig: MmdRig,
}

impl Skeleton {
    /// -1 when no joint has the name.
    pub fn find_joint(&self, name: &str) -> i32 {
        self.joints
            .iter()
            .position(|joint| joint.name == name)
            .map_or(-1, |index| index as i32)
    }

    pub fn bind_model_matrices(&self) -> Vec<Mat4> {
        let mut matrices: Vec<Mat4> = Vec::with_capacity(self.joints.len());
        for joint in &self.joints {
            let local = Mat4::compose(
                joint.bind_translation,
                joint.bind_rotation,
                joint.bind_scale,
            );
            matrices.push(if joint.parent_index >= 0 {
                matrices[joint.parent_index as usize] * local
            } else {
                local
            });
        }
        matrices
    }
}

pub fn cook_skeleton_data(skeleton: &Skeleton, source_hash: Uuid) -> Result<Cooked> {
    if skeleton.joints.is_empty() || skeleton.joints.len() > MAX_SKELETON_JOINTS {
        bail!("Skeleton must have 1..{MAX_SKELETON_JOINTS} joints");
    }
    let joint_count = skeleton.joints.len() as u32;
    let header = SkeletonHeader {
        joint_count,
        root_joint_index: skeleton.root_joint_index.min(joint_count - 1),
        reserved: [0; 2],
    };
    let mut names = String::new();
    let mut records = Vec::with_capacity(skeleton.joints.len());
    for joint in &skeleton.joints {
        records.push(SkeletonJointRecord {
            parent_index: joint.parent_index,
            name_offset: names.len() as u32,
            name_length: joint.name.len() as u32,
            reserved: 0,
            bind_translation: joint.bind_translation.to_array(),
            padding0: 0.0,
            bind_rotation_xyzw: joint.bind_rotation.to_xyzw(),
            bind_scale: joint.bind_scale.to_array(),
            padding1: 0.0,
            inverse_bind_column_major: joint.inverse_bind_matrix.to_columns(),
        });
        names.push_str(&joint.name);
    }
    let rig = if skeleton.mmd_rig.is_empty() {
        String::new()
    } else {
        skeleton.mmd_rig.to_json_text()
    };
    let mut chunks = vec![
        Chunk::new(chunk::SKELETON_HEADER, bytemuck::bytes_of(&header)),
        Chunk::new(chunk::SKELETON_JOINTS, bytemuck::cast_slice(&records)),
    ];
    if !names.is_empty() {
        chunks.push(Chunk::new(chunk::SKELETON_NAMES, names.as_bytes()));
    }
    if !rig.is_empty() {
        chunks.push(Chunk::new(chunk::SKELETON_MMD_RIG, rig.as_bytes()));
    }
    format::serialize_container(AssetKind::Skeleton, source_hash, &chunks)
        .context("skeleton container")
}

#[derive(Clone, Default)]
pub struct NodeTree {
    /// -1 for a root.
    pub parents: Vec<i32>,
    /// Every node, each after its parent.
    pub parents_first: Vec<usize>,
}

/// Fails when the children do not form trees: a child that does not exist, two parents, or a loop.
pub fn build_node_tree(node_children: &[Vec<usize>]) -> Result<NodeTree> {
    let node_count = node_children.len();
    let mut parents = vec![-1_i32; node_count];
    for (node, children) in node_children.iter().enumerate() {
        for &child in children {
            if child >= node_count {
                bail!("node {node} has child {child}, but there are only {node_count} nodes");
            }
            if parents[child] >= 0 {
                bail!(
                    "node {child} is a child of both node {} and node {node}",
                    parents[child]
                );
            }
            parents[child] = node as i32;
        }
    }
    let mut parents_first: Vec<usize> = (0..node_count).filter(|&node| parents[node] < 0).collect();
    let mut placed = 0;
    while placed < parents_first.len() {
        parents_first.extend(&node_children[parents_first[placed]]);
        placed += 1;
    }
    // With one parent per node, only the nodes of a loop cannot be reached from a root.
    if parents_first.len() != node_count {
        bail!(
            "{} nodes are in or below a loop of parents",
            node_count - parents_first.len()
        );
    }
    Ok(NodeTree {
        parents,
        parents_first,
    })
}

/// A node between two joints is a joint too, so a joint's parent joint is always its parent node.
fn add_nodes_between_joints(tree: &NodeTree, is_joint: &mut [bool]) {
    let mut has_joint_above = vec![false; tree.parents.len()];
    for &node in &tree.parents_first {
        let parent = tree.parents[node];
        if parent >= 0 {
            has_joint_above[node] = is_joint[parent as usize] || has_joint_above[parent as usize];
        }
    }
    for &node in tree.parents_first.iter().rev() {
        let parent = tree.parents[node];
        if parent >= 0 && is_joint[node] {
            is_joint[parent as usize] |= has_joint_above[parent as usize];
        }
    }
}

#[derive(Default)]
pub struct JointOrder {
    pub joint_nodes: Vec<usize>,
    pub joint_of_node: BTreeMap<usize, u32>,
}

/// `extra_joint_nodes` are further nodes that must be joints (VRM humanoid bones); negative ones are ignored.
pub fn build_joint_order(
    tree: &NodeTree,
    skin_joints: &[Vec<usize>],
    extra_joint_nodes: &[i32],
) -> Result<JointOrder> {
    if skin_joints.is_empty() {
        return Ok(JointOrder::default());
    }
    let node_count = tree.parents.len();
    let mut is_joint = vec![false; node_count];
    for &node in skin_joints.iter().flatten() {
        if node >= node_count {
            bail!("a skin names joint node {node}, but there are only {node_count} nodes");
        }
        is_joint[node] = true;
    }
    for &node in extra_joint_nodes {
        if node >= 0 && (node as usize) < node_count {
            is_joint[node as usize] = true;
        }
    }
    add_nodes_between_joints(tree, &mut is_joint);

    let mut joints: Vec<usize> = (0..node_count).filter(|&node| is_joint[node]).collect();
    // A model whose one skin lists every joint keeps the order of its file.
    if skin_joints.len() == 1 && joints.len() == skin_joints[0].len() {
        joints.clone_from(&skin_joints[0]);
    }
    let mut order = JointOrder::default();
    let mut unplaced_chain = Vec::new();
    for joint in joints {
        unplaced_chain.clear();
        let mut node = joint as i32;
        while node >= 0 {
            let chain_node = node as usize;
            if !is_joint[chain_node] || order.joint_of_node.contains_key(&chain_node) {
                break;
            }
            unplaced_chain.push(chain_node);
            node = tree.parents[chain_node];
        }
        for &node in unplaced_chain.iter().rev() {
            order
                .joint_of_node
                .insert(node, order.joint_nodes.len() as u32);
            order.joint_nodes.push(node);
        }
    }
    if order.joint_nodes.len() > MAX_SKELETON_JOINTS {
        return Err(Error::new(
            ErrorCode::Unsupported,
            format!(
                "skeleton has {} joints, more than the cooked limit of {MAX_SKELETON_JOINTS} (asset::MaxSkeletonJoints)",
                order.joint_nodes.len()
            ),
        ));
    }
    Ok(order)
}
