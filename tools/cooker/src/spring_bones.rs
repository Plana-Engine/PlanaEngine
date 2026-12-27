//! Hair and cloth chains that swing: read from VRM 1.0 `VRMC_springBone` or VRM 0.x `secondaryAnimation`.

use std::collections::BTreeMap;

use crate::axes::{turn_to_engine_forward, unity_vector_to_gltf};
use crate::vrm::read_index;
use plana_asset::skeleton::{Joint, Skeleton};
use plana_asset::spring_bones::{
    Collider, ColliderGroup, Spring, SpringBoneSet, SpringJoint, Swing,
};
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::math::{Vec3, safe_normalize};
use plana_core::reader::{JsonObjectReader, read_object_allowing_unknown};

/// VRM 0.x specification: leaf spring bones swing toward a virtual tail 7 cm past the bone.
const VRM0_VIRTUAL_TAIL_LENGTH_M: f32 = 0.07;

#[derive(Clone)]
struct RawCollider {
    node: Option<usize>,
    offset: Vec3,
    /// The other end of a capsule; a sphere has none.
    tail: Option<Vec3>,
    radius: f32,
}

#[derive(Clone)]
struct RawJoint {
    node: usize,
    swing: Swing,
    side_nodes: Vec<usize>,
    /// Used when a tail node is not part of the cooked skeleton.
    node_local_translation: Vec3,
}

struct RawSpring {
    name: String,
    /// VRM 1.0: the chain from root to tip. VRM 0.x: root bones whose descendants become chains.
    joints: Vec<RawJoint>,
    collider_group_indices: Vec<u32>,
    center_node: Option<usize>,
    expand_descendants: bool,
}

#[derive(Default)]
pub struct RawSpringBones {
    colliders: Vec<RawCollider>,
    collider_groups: Vec<ColliderGroup>,
    springs: Vec<RawSpring>,
}

fn keep_indices_below(indices: &mut Vec<u32>, count: usize) {
    indices.retain(|&index| (index as usize) < count);
}

/// VRM 0.x writes vectors as `{x, y, z}`; a missing component keeps the default.
fn read_unity_vec3(reader: &JsonObjectReader, key: &str, default: Vec3) -> Result<Vec3> {
    let vector = reader.object(key, |vector| {
        Ok(Vec3::new(
            vector.get_or("x", default.x)?,
            vector.get_or("y", default.y)?,
            vector.get_or("z", default.z)?,
        ))
    })?;
    Ok(vector.unwrap_or(default))
}

fn read_node_translation(node: &JsonObjectReader) -> Result<Vec3> {
    let matrix: Vec<f32> = node.get_or_default("matrix")?;
    let translation = node.get_or_default("translation")?;
    Ok(
        <&[f32; 16]>::try_from(&matrix[..]).map_or(translation, |matrix| {
            Vec3::new(matrix[12], matrix[13], matrix[14])
        }),
    )
}

/// Nodes that a file lists, without negative ones.
fn read_nodes(reader: &JsonObjectReader, key: &str) -> Result<Vec<usize>> {
    let nodes: Vec<i32> = reader.get_or_default(key)?;
    Ok(nodes
        .into_iter()
        .filter_map(|node| usize::try_from(node).ok())
        .collect())
}

fn read_vrm1_collider(collider: &JsonObjectReader) -> Result<RawCollider> {
    let node = read_index(collider, "node")?;
    let shape = collider.object("shape", |shape| {
        let capsule = shape.object("capsule", |capsule| {
            let offset = capsule.get_or_default("offset")?;
            let tail = capsule.get_or("tail", offset)?;
            Ok((offset, Some(tail), capsule.get_or_default("radius")?))
        })?;
        if capsule.is_some() {
            return Ok(capsule);
        }
        shape.object("sphere", |sphere| {
            let offset = sphere.get_or_default("offset")?;
            Ok((offset, None, sphere.get_or_default("radius")?))
        })
    })?;
    let shape = shape.flatten();
    let (offset, tail, radius): (_, _, f32) = shape.unwrap_or_default();
    Ok(RawCollider {
        // One without a shape stays in the list, which groups name by index, and is on no node.
        node: node.filter(|_| shape.is_some()),
        offset,
        tail,
        radius: radius.max(0.0),
    })
}

/// `None` for a joint without a node.
fn read_vrm1_joint(
    joint: &JsonObjectReader,
    node_translations: &[Vec3],
) -> Result<Option<RawJoint>> {
    let node = read_index(joint, "node")?;
    let normal = Swing::default();
    let mut swing = Swing {
        hit_radius: joint.get_or("hitRadius", normal.hit_radius)?.max(0.0),
        stiffness: joint.get_or("stiffness", normal.stiffness)?.max(0.0),
        gravity_power: joint.get_or("gravityPower", normal.gravity_power)?,
        gravity_direction: safe_normalize(
            joint.get_or("gravityDir", normal.gravity_direction)?,
            Vec3::NEG_Y,
        ),
        drag_force: joint
            .get_or("dragForce", normal.drag_force)?
            .clamp(0.0, 1.0),
        ..normal
    };
    let mut side_nodes = Vec::new();
    joint.object("extras", |extras| {
        extras.object("plana", |plana| {
            swing.max_angle_rad = plana.get_or("maxAngle", swing.max_angle_rad)?.max(0.0);
            swing.turns_with_parent = plana.get_or("rigid", swing.turns_with_parent)?;
            swing.pull_toward_pose = plana
                .get_or("posePull", swing.pull_toward_pose)?
                .clamp(0.0, 1.0);
            side_nodes = read_nodes(plana, "sideJoints")?;
            Ok(())
        })
    })?;
    Ok(node.map(|node| RawJoint {
        node,
        swing,
        side_nodes,
        node_local_translation: node_translations.get(node).copied().unwrap_or(Vec3::ZERO),
    }))
}

fn read_vrm1(springs: &JsonObjectReader, node_translations: &[Vec3]) -> Result<RawSpringBones> {
    let colliders = springs.array("colliders", read_vrm1_collider)?;
    let collider_groups = springs.array("colliderGroups", |group| {
        let name = group.get_or_default("name")?;
        let mut collider_indices = group.get_or_default("colliders")?;
        keep_indices_below(&mut collider_indices, colliders.len());
        Ok(ColliderGroup {
            name,
            collider_indices,
        })
    })?;
    let mut springs = springs.array("springs", |spring| {
        let name = spring.get_or_default("name")?;
        let center_node = read_index(spring, "center")?;
        let mut collider_group_indices = spring.get_or_default("colliderGroups")?;
        keep_indices_below(&mut collider_group_indices, collider_groups.len());
        let joints = spring.array("joints", |joint| read_vrm1_joint(joint, node_translations))?;
        Ok(RawSpring {
            name,
            joints: joints.into_iter().flatten().collect(),
            collider_group_indices,
            center_node,
            expand_descendants: false,
        })
    })?;
    springs.retain(|spring| !spring.joints.is_empty());
    Ok(RawSpringBones {
        colliders,
        collider_groups,
        springs,
    })
}

struct Vrm0BoneGroup {
    comment: String,
    center_node: Option<usize>,
    bones: Vec<usize>,
    collider_group_indices: Vec<u32>,
    swing: Swing,
}

/// One VRM 0.x collider group is one node carrying N sphere colliders. Without the node it has none.
fn read_vrm0_collider_group(group: &JsonObjectReader) -> Result<Vec<RawCollider>> {
    let node = read_index(group, "node")?;
    let colliders = group.array("colliders", |collider| {
        let offset = read_unity_vec3(collider, "offset", Vec3::ZERO)?;
        Ok(RawCollider {
            node,
            offset: unity_vector_to_gltf(offset),
            tail: None,
            radius: collider.get_or_default::<f32>("radius")?.max(0.0),
        })
    })?;
    Ok(if node.is_some() {
        colliders
    } else {
        Vec::new()
    })
}

fn read_vrm0_bone_group(group: &JsonObjectReader) -> Result<Vrm0BoneGroup> {
    let normal = Swing::default();
    let comment = group.get_or_default("comment")?;
    let center_node = read_index(group, "center")?;
    let bones = read_nodes(group, "bones")?;
    let collider_group_indices = group.get_or_default("colliderGroups")?;
    let hit_radius = group.get_or("hitRadius", 0.02_f32)?;
    // "stiffiness" is the (misspelled) official VRM 0.x key.
    let stiffness = group.get_or("stiffness", normal.stiffness)?;
    let stiffness = group.get_or("stiffiness", stiffness)?;
    let gravity_power = group.get_or("gravityPower", normal.gravity_power)?;
    let gravity_direction = read_unity_vec3(group, "gravityDir", normal.gravity_direction)?;
    Ok(Vrm0BoneGroup {
        comment,
        center_node,
        bones,
        collider_group_indices,
        swing: Swing {
            hit_radius: hit_radius.max(0.0),
            stiffness: stiffness.max(0.0),
            gravity_power,
            gravity_direction: safe_normalize(unity_vector_to_gltf(gravity_direction), Vec3::NEG_Y),
            drag_force: group.get_or("dragForce", 0.4_f32)?.clamp(0.0, 1.0),
            ..normal
        },
    })
}

fn read_vrm0(secondary: &JsonObjectReader) -> Result<RawSpringBones> {
    let collider_groups = secondary.array("colliderGroups", read_vrm0_collider_group)?;
    let bone_groups = secondary.array("boneGroups", read_vrm0_bone_group)?;

    let mut out = RawSpringBones::default();
    for (index, colliders) in collider_groups.into_iter().enumerate() {
        let first = out.colliders.len() as u32;
        out.colliders.extend(colliders);
        out.collider_groups.push(ColliderGroup {
            name: format!("collider_group_{index}"),
            collider_indices: (first..out.colliders.len() as u32).collect(),
        });
    }
    for (index, group) in bone_groups.into_iter().enumerate() {
        if group.bones.is_empty() {
            continue;
        }
        let mut collider_group_indices = group.collider_group_indices;
        keep_indices_below(&mut collider_group_indices, out.collider_groups.len());
        let joints = group.bones.iter().map(|&node| RawJoint {
            node,
            swing: group.swing.clone(),
            side_nodes: Vec::new(),
            node_local_translation: Vec3::ZERO,
        });
        out.springs.push(RawSpring {
            name: if group.comment.is_empty() {
                format!("bone_group_{index}")
            } else {
                group.comment
            },
            joints: joints.collect(),
            collider_group_indices,
            center_node: group.center_node,
            expand_descendants: true,
        });
    }
    Ok(out)
}

pub fn extract_spring_bones(gltf_json: &Json) -> Result<RawSpringBones> {
    // glTF and its VRM extensions carry many keys the cooker does not use.
    read_object_allowing_unknown(gltf_json, "", |gltf| {
        let node_translations = gltf.array("nodes", read_node_translation)?;
        let springs = gltf.object("extensions", |extensions| {
            if extensions.has("VRMC_springBone") {
                return extensions.object("VRMC_springBone", |springs| {
                    read_vrm1(springs, &node_translations)
                });
            }
            let secondary =
                extensions.object("VRM", |vrm| vrm.object("secondaryAnimation", read_vrm0))?;
            Ok(secondary.flatten())
        })?;
        Ok(springs.flatten().unwrap_or_default())
    })
}

struct Build<'a> {
    raw: &'a RawSpringBones,
    skeleton: &'a Skeleton,
    node_to_joint: &'a BTreeMap<usize, u32>,
    turned_to_engine_forward: bool,
    child_joints: Vec<Vec<u32>>,
    joint_is_in_spring: Vec<bool>,
    out: SpringBoneSet,
}

impl Build<'_> {
    fn find_joint(&self, node: usize) -> Option<u32> {
        self.node_to_joint
            .get(&node)
            .copied()
            .filter(|&joint| (joint as usize) < self.skeleton.joints.len())
    }

    fn joint(&self, index: u32) -> &Joint {
        &self.skeleton.joints[index as usize]
    }

    fn add_colliders(&mut self) {
        let mut cooked_indices = vec![None; self.raw.colliders.len()];
        for (index, source) in self.raw.colliders.iter().enumerate() {
            let Some(joint) = source.node.and_then(|node| self.find_joint(node)) else {
                continue;
            };
            cooked_indices[index] = Some(self.out.colliders.len() as u32);
            let collider = Collider {
                joint_name: self.joint(joint).name.clone(),
                joint_index: Some(joint),
                offset: source.offset,
                tail: source.tail,
                radius: source.radius,
            };
            self.out.colliders.push(collider);
        }
        for source in &self.raw.collider_groups {
            let cooked = source
                .collider_indices
                .iter()
                .filter_map(|&index| *cooked_indices.get(index as usize)?);
            let group = ColliderGroup {
                name: source.name.clone(),
                collider_indices: cooked.collect(),
            };
            self.out.collider_groups.push(group);
        }
    }

    fn spring_without_joints(&self, source: &RawSpring, name: String) -> Spring {
        let mut collider_group_indices = source.collider_group_indices.clone();
        keep_indices_below(&mut collider_group_indices, self.out.collider_groups.len());
        let center = source.center_node.and_then(|node| self.find_joint(node));
        Spring {
            name,
            joints: Vec::new(),
            collider_group_indices,
            center_joint_name: center.map_or(String::new(), |joint| self.joint(joint).name.clone()),
            center_joint_index: center,
            end_tail_local_offset: Vec3::ZERO,
        }
    }

    fn add_joint(&mut self, spring: &mut Spring, raw: &RawJoint, joint: u32) {
        self.joint_is_in_spring[joint as usize] = true;
        let mut swing = raw.swing.clone();
        if self.turned_to_engine_forward {
            swing.gravity_direction = turn_to_engine_forward(swing.gravity_direction);
        }
        spring.joints.push(SpringJoint {
            joint_name: self.joint(joint).name.clone(),
            joint_index: Some(joint),
            swing,
            side_joint_names: Vec::new(),
        });
    }

    fn check_continues_chain(
        &self,
        spring: &Spring,
        joint: Option<u32>,
    ) -> std::result::Result<u32, &'static str> {
        let joint = joint.ok_or("is not in the cooked skeleton")?;
        if self.joint_is_in_spring[joint as usize] {
            return Err("is already in another spring");
        }
        if spring
            .joints
            .last()
            .is_some_and(|last| self.joint(joint).parent != last.joint_index)
        {
            return Err("is not a child of the joint before it");
        }
        Ok(joint)
    }

    /// VRM 1.0 lists the joints of the chain. A last node that the cooked skeleton leaves out is the chain's tail.
    fn add_vrm1_spring(&mut self, source: &RawSpring) {
        let mut spring = self.spring_without_joints(source, source.name.clone());
        for (index, raw) in source.joints.iter().enumerate() {
            let joint = self.find_joint(raw.node);
            let is_last = index + 1 == source.joints.len();
            if joint.is_none() && is_last && !spring.joints.is_empty() {
                spring.end_tail_local_offset = raw.node_local_translation;
                break;
            }
            match self.check_continues_chain(&spring, joint) {
                Ok(joint) => self.add_joint(&mut spring, raw, joint),
                Err(reason) => {
                    log::warn!(
                        "Spring '{}' ends before joint {index}: node {} {reason}",
                        source.name,
                        raw.node
                    );
                    break;
                }
            }
            let sides = raw
                .side_nodes
                .iter()
                .filter_map(|&node| self.find_joint(node));
            let names = sides.map(|side| self.joint(side).name.clone()).collect();
            if let Some(added) = spring.joints.last_mut() {
                added.side_joint_names = names;
            }
        }
        let has_virtual_tail = spring
            .end_tail_local_offset
            .dot(spring.end_tail_local_offset)
            > 1e-12;
        if spring.joints.len() >= 2 || (spring.joints.len() == 1 && has_virtual_tail) {
            self.out.springs.push(spring);
        }
    }

    /// VRM 0.x lists root bones: every descendant swings toward its first child, and each further child starts a chain.
    fn add_vrm0_springs(&mut self, source: &RawSpring) {
        let mut chain_count = 0;
        for root in &source.joints {
            let mut chain_starts: Vec<u32> = self.find_joint(root.node).into_iter().collect();
            let mut next = 0;
            while next < chain_starts.len() {
                let mut spring =
                    self.spring_without_joints(source, format!("{}#{chain_count}", source.name));
                self.add_chain_of_first_children(
                    &mut spring,
                    root,
                    chain_starts[next],
                    &mut chain_starts,
                );
                if !spring.joints.is_empty() {
                    chain_count += 1;
                    self.out.springs.push(spring);
                }
                next += 1;
            }
        }
    }

    fn add_chain_of_first_children(
        &mut self,
        spring: &mut Spring,
        root: &RawJoint,
        first_joint: u32,
        chain_starts: &mut Vec<u32>,
    ) {
        let mut joint = first_joint;
        while !self.joint_is_in_spring[joint as usize] {
            self.add_joint(spring, root, joint);
            let Some((&first_child, others)) = self.child_joints[joint as usize].split_first()
            else {
                spring.end_tail_local_offset = vrm0_leaf_tail_offset(self.joint(joint));
                return;
            };
            chain_starts.extend(others);
            joint = first_child;
        }
    }
}

fn vrm0_leaf_tail_offset(leaf: &Joint) -> Vec3 {
    let direction_in_parent = safe_normalize(leaf.bind_translation, Vec3::NEG_Y);
    leaf.bind_rotation.inverse() * direction_in_parent * VRM0_VIRTUAL_TAIL_LENGTH_M
}

pub fn build_spring_bones(
    raw: &RawSpringBones,
    skeleton: &Skeleton,
    node_to_joint: &BTreeMap<usize, u32>,
    turned_to_engine_forward: bool,
) -> SpringBoneSet {
    if raw.springs.is_empty() || skeleton.joints.is_empty() {
        return SpringBoneSet::default();
    }
    let mut child_joints = vec![Vec::new(); skeleton.joints.len()];
    for (index, joint) in skeleton.joints.iter().enumerate() {
        if let Some(parent) = joint.parent {
            child_joints[parent as usize].push(index as u32);
        }
    }
    let mut build = Build {
        raw,
        skeleton,
        node_to_joint,
        turned_to_engine_forward,
        child_joints,
        joint_is_in_spring: vec![false; skeleton.joints.len()],
        out: SpringBoneSet::default(),
    };
    build.add_colliders();
    for source in &raw.springs {
        if source.expand_descendants {
            build.add_vrm0_springs(source);
        } else {
            build.add_vrm1_spring(source);
        }
    }
    if build.out.springs.is_empty() {
        SpringBoneSet::default()
    } else {
        build.out
    }
}
