//! Hair and cloth chains that swing: read from VRM 1.0 `VRMC_springBone` or VRM 0.x `secondaryAnimation`.

use std::collections::BTreeMap;

use crate::axes::{turn_to_engine_forward, unity_vector_to_gltf};
use crate::humanoid::vec3_json;
use crate::skeleton::{Joint, Skeleton};
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Vec3, max, safe_normalize};
use plana_core::reader::JsonObjectReader;

/// VRM 0.x specification: leaf spring bones swing toward a virtual tail 7 cm past the bone.
const VRM0_VIRTUAL_TAIL_LENGTH_M: f32 = 0.07;

#[derive(Clone, Debug)]
pub struct Collider {
    pub joint_name: String,
    pub joint_index: i32,
    pub is_capsule: bool,
    pub offset: Vec3,
    pub tail: Vec3,
    pub radius: f32,
}

#[derive(Clone, Debug)]
pub struct ColliderGroup {
    pub name: String,
    pub collider_indices: Vec<u32>,
}

/// How a joint swings.
#[derive(Clone, Debug)]
pub struct Swing {
    pub hit_radius: f32,
    pub stiffness: f32,
    pub gravity_power: f32,
    pub gravity_direction: Vec3,
    pub drag_force: f32,
    /// 0 is without a limit.
    pub max_angle_rad: f32,
    pub turns_with_parent: bool,
    pub pull_toward_pose: f32,
}

impl Default for Swing {
    fn default() -> Self {
        Self {
            hit_radius: 0.0,
            stiffness: 1.0,
            gravity_power: 0.0,
            gravity_direction: -Vec3::UP,
            drag_force: 0.5,
            max_angle_rad: 0.0,
            turns_with_parent: false,
            pull_toward_pose: 0.0,
        }
    }
}

#[derive(Clone, Debug)]
pub struct SpringJoint {
    pub joint_name: String,
    pub joint_index: i32,
    pub swing: Swing,
    pub side_joint_names: Vec<String>,
}

#[derive(Clone, Debug)]
pub struct Spring {
    pub name: String,
    pub joints: Vec<SpringJoint>,
    pub collider_group_indices: Vec<u32>,
    pub center_joint_name: String,
    pub center_joint_index: i32,
    pub end_tail_local_offset: Vec3,
}

#[derive(Clone, Debug, Default)]
pub struct SpringBoneSet {
    pub colliders: Vec<Collider>,
    pub collider_groups: Vec<ColliderGroup>,
    pub springs: Vec<Spring>,
}

fn joint_json(joint: &SpringJoint) -> Json {
    let swing = &joint.swing;
    let mut json = json_object! {
        "joint_name": &joint.joint_name,
        "joint_index": joint.joint_index,
        "hit_radius": swing.hit_radius,
        "stiffness": swing.stiffness,
        "gravity_power": swing.gravity_power,
        "gravity_direction": vec3_json(swing.gravity_direction),
        "drag_force": swing.drag_force,
    };
    if swing.max_angle_rad > 0.0 {
        json.set("max_angle_rad", swing.max_angle_rad);
    }
    if swing.turns_with_parent {
        json.set("rigid", true);
    }
    if swing.pull_toward_pose > 0.0 {
        json.set("pose_pull", swing.pull_toward_pose);
    }
    if !joint.side_joint_names.is_empty() {
        json.set("side_joints", joint.side_joint_names.clone());
    }
    json
}

impl SpringBoneSet {
    pub fn to_json(&self) -> Json {
        let collider_json = |collider: &Collider| {
            let mut json = json_object! {
                "joint_name": &collider.joint_name,
                "joint_index": collider.joint_index,
                "shape": if collider.is_capsule { "capsule" } else { "sphere" },
                "offset": vec3_json(collider.offset),
                "radius": collider.radius,
            };
            if collider.is_capsule {
                json.set("tail", vec3_json(collider.tail));
            }
            json
        };
        let group_json = |group: &ColliderGroup| {
            json_object! { "name": &group.name, "colliders": group.collider_indices.as_slice() }
        };
        let spring_json = |spring: &Spring| {
            json_object! {
                "name": &spring.name,
                "center_joint_name": &spring.center_joint_name,
                "center_joint_index": spring.center_joint_index,
                "collider_groups": spring.collider_group_indices.as_slice(),
                "end_tail_local_offset": vec3_json(spring.end_tail_local_offset),
                "joints": Json::Array(spring.joints.iter().map(joint_json).collect()),
            }
        };
        json_object! {
            "colliders": Json::Array(self.colliders.iter().map(collider_json).collect()),
            "collider_groups": Json::Array(self.collider_groups.iter().map(group_json).collect()),
            "springs": Json::Array(self.springs.iter().map(spring_json).collect()),
        }
    }
}

#[derive(Clone)]
struct RawCollider {
    node: i32,
    is_capsule: bool,
    offset: Vec3,
    tail: Vec3,
    radius: f32,
}

#[derive(Clone)]
struct RawJoint {
    node: i32,
    swing: Swing,
    side_nodes: Vec<i32>,
    /// Used when a tail node is not part of the cooked skeleton.
    node_local_translation: Vec3,
}

struct RawSpring {
    name: String,
    /// VRM 1.0: the chain from root to tip. VRM 0.x: root bones whose descendants become chains.
    joints: Vec<RawJoint>,
    collider_group_indices: Vec<u32>,
    center_node: i32,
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
fn read_unity_vec3(reader: &mut JsonObjectReader, key: &str, value: &mut Vec3) {
    reader.read_object(key, |vector| {
        vector.read("x", &mut value.x);
        vector.read("y", &mut value.y);
        vector.read("z", &mut value.z);
    });
}

fn read_node_translation(reader: &mut JsonObjectReader) -> Vec3 {
    let mut matrix: Vec<f32> = Vec::new();
    let mut translation = Vec3::ZERO;
    reader.read("matrix", &mut matrix);
    reader.read("translation", &mut translation);
    if matrix.len() == 16 {
        Vec3::new(matrix[12], matrix[13], matrix[14])
    } else {
        translation
    }
}

fn read_vrm1_collider(reader: &mut JsonObjectReader) -> RawCollider {
    let mut out = RawCollider {
        node: -1,
        is_capsule: false,
        offset: Vec3::ZERO,
        tail: Vec3::ZERO,
        radius: 0.0,
    };
    reader.read("node", &mut out.node);
    let mut has_shape = false;
    reader.read_object("shape", |shape| {
        shape.read_object("capsule", |capsule| {
            has_shape = true;
            out.is_capsule = true;
            capsule.read("offset", &mut out.offset);
            out.tail = out.offset;
            capsule.read("tail", &mut out.tail);
            capsule.read("radius", &mut out.radius);
        });
        if has_shape {
            return;
        }
        shape.read_object("sphere", |sphere| {
            has_shape = true;
            sphere.read("offset", &mut out.offset);
            out.tail = out.offset;
            sphere.read("radius", &mut out.radius);
        });
    });
    out.radius = max(0.0, out.radius);
    if !has_shape {
        out.node = -1;
    }
    out
}

fn read_vrm1_joint(reader: &mut JsonObjectReader) -> RawJoint {
    let mut node = -1;
    let mut swing = Swing::default();
    let mut side_nodes = Vec::new();
    reader.read("node", &mut node);
    reader.read("hitRadius", &mut swing.hit_radius);
    reader.read("stiffness", &mut swing.stiffness);
    reader.read("gravityPower", &mut swing.gravity_power);
    reader.read("gravityDir", &mut swing.gravity_direction);
    reader.read("dragForce", &mut swing.drag_force);
    reader.read_object("extras", |extras| {
        extras.read_object("plana", |plana| {
            plana.read("maxAngle", &mut swing.max_angle_rad);
            plana.read("rigid", &mut swing.turns_with_parent);
            plana.read("posePull", &mut swing.pull_toward_pose);
            plana.read("sideJoints", &mut side_nodes);
        });
    });
    swing.hit_radius = max(0.0, swing.hit_radius);
    swing.stiffness = max(0.0, swing.stiffness);
    swing.gravity_direction = safe_normalize(swing.gravity_direction, -Vec3::UP);
    swing.drag_force = swing.drag_force.clamp(0.0, 1.0);
    swing.max_angle_rad = max(0.0, swing.max_angle_rad);
    swing.pull_toward_pose = swing.pull_toward_pose.clamp(0.0, 1.0);
    RawJoint {
        node,
        swing,
        side_nodes,
        node_local_translation: Vec3::ZERO,
    }
}

fn read_vrm1(reader: &mut JsonObjectReader, node_translations: &[Vec3], out: &mut RawSpringBones) {
    reader.read_array("colliders", |collider| {
        out.colliders.push(read_vrm1_collider(collider))
    });
    reader.read_array("colliderGroups", |group| {
        let mut parsed = ColliderGroup {
            name: String::new(),
            collider_indices: Vec::new(),
        };
        group.read("name", &mut parsed.name);
        group.read("colliders", &mut parsed.collider_indices);
        out.collider_groups.push(parsed);
    });
    reader.read_array("springs", |spring| {
        let mut parsed = RawSpring {
            name: String::new(),
            joints: Vec::new(),
            collider_group_indices: Vec::new(),
            center_node: -1,
            expand_descendants: false,
        };
        spring.read("name", &mut parsed.name);
        spring.read("center", &mut parsed.center_node);
        spring.read("colliderGroups", &mut parsed.collider_group_indices);
        spring.read_array("joints", |joint| parsed.joints.push(read_vrm1_joint(joint)));
        out.springs.push(parsed);
    });
    for group in &mut out.collider_groups {
        keep_indices_below(&mut group.collider_indices, out.colliders.len());
    }
    for spring in &mut out.springs {
        keep_indices_below(
            &mut spring.collider_group_indices,
            out.collider_groups.len(),
        );
        spring.joints.retain(|joint| joint.node >= 0);
        for joint in &mut spring.joints {
            let translation = node_translations.get(joint.node as usize);
            joint.node_local_translation = translation.copied().unwrap_or(Vec3::ZERO);
        }
    }
    out.springs.retain(|spring| !spring.joints.is_empty());
}

/// One VRM 0.x collider group is one node carrying N sphere colliders.
struct Vrm0ColliderGroup {
    node: i32,
    colliders: Vec<RawCollider>,
}

struct Vrm0BoneGroup {
    comment: String,
    center_node: i32,
    bones: Vec<i32>,
    collider_group_indices: Vec<u32>,
    swing: Swing,
}

fn read_vrm0_collider_group(reader: &mut JsonObjectReader) -> Vrm0ColliderGroup {
    let mut node = -1;
    let mut colliders = Vec::new();
    reader.read("node", &mut node);
    reader.read_array("colliders", |collider| {
        let mut offset = Vec3::ZERO;
        let mut radius = 0.0;
        read_unity_vec3(collider, "offset", &mut offset);
        let offset = unity_vector_to_gltf(offset);
        collider.read("radius", &mut radius);
        colliders.push(RawCollider {
            node,
            is_capsule: false,
            offset,
            tail: offset,
            radius: max(0.0, radius),
        });
    });
    Vrm0ColliderGroup { node, colliders }
}

fn read_vrm0_bone_group(reader: &mut JsonObjectReader) -> Vrm0BoneGroup {
    let mut swing = Swing {
        hit_radius: 0.02,
        drag_force: 0.4,
        ..Swing::default()
    };
    let mut comment = String::new();
    let mut center_node = -1;
    let mut bones = Vec::new();
    let mut collider_group_indices = Vec::new();
    reader.read("comment", &mut comment);
    reader.read("center", &mut center_node);
    reader.read("bones", &mut bones);
    reader.read("colliderGroups", &mut collider_group_indices);
    reader.read("hitRadius", &mut swing.hit_radius);
    // "stiffiness" is the (misspelled) official VRM 0.x key.
    reader.read("stiffness", &mut swing.stiffness);
    reader.read("stiffiness", &mut swing.stiffness);
    reader.read("gravityPower", &mut swing.gravity_power);
    read_unity_vec3(reader, "gravityDir", &mut swing.gravity_direction);
    reader.read("dragForce", &mut swing.drag_force);
    swing.hit_radius = max(0.0, swing.hit_radius);
    swing.stiffness = max(0.0, swing.stiffness);
    swing.gravity_direction =
        safe_normalize(unity_vector_to_gltf(swing.gravity_direction), -Vec3::UP);
    swing.drag_force = swing.drag_force.clamp(0.0, 1.0);
    Vrm0BoneGroup {
        comment,
        center_node,
        bones,
        collider_group_indices,
        swing,
    }
}

fn read_vrm0(reader: &mut JsonObjectReader, out: &mut RawSpringBones) {
    let mut collider_groups = Vec::new();
    let mut bone_groups = Vec::new();
    reader.read_array("colliderGroups", |group| {
        collider_groups.push(read_vrm0_collider_group(group))
    });
    reader.read_array("boneGroups", |group| {
        bone_groups.push(read_vrm0_bone_group(group))
    });

    for (index, group) in collider_groups.into_iter().enumerate() {
        let mut collider_indices = Vec::new();
        if group.node >= 0 {
            for collider in group.colliders {
                collider_indices.push(out.colliders.len() as u32);
                out.colliders.push(collider);
            }
        }
        out.collider_groups.push(ColliderGroup {
            name: format!("collider_group_{index}"),
            collider_indices,
        });
    }
    for (index, group) in bone_groups.into_iter().enumerate() {
        let mut collider_group_indices = group.collider_group_indices;
        keep_indices_below(&mut collider_group_indices, out.collider_groups.len());
        let roots = group.bones.iter().filter(|&&bone| bone >= 0);
        let joints: Vec<_> = roots
            .map(|&node| RawJoint {
                node,
                swing: group.swing.clone(),
                side_nodes: Vec::new(),
                node_local_translation: Vec3::ZERO,
            })
            .collect();
        if !joints.is_empty() {
            out.springs.push(RawSpring {
                name: if group.comment.is_empty() {
                    format!("bone_group_{index}")
                } else {
                    group.comment
                },
                joints,
                collider_group_indices,
                center_node: group.center_node,
                expand_descendants: true,
            });
        }
    }
}

pub fn extract_spring_bones(gltf_json: &Json) -> Result<RawSpringBones> {
    // glTF and its VRM extensions carry many keys the cooker does not use.
    let mut gltf = JsonObjectReader::allowing_unknown(gltf_json, "");
    let mut node_translations = Vec::new();
    gltf.read_array("nodes", |node| {
        node_translations.push(read_node_translation(node))
    });
    let mut parsed = RawSpringBones::default();
    gltf.read_object("extensions", |extensions| {
        if extensions.has("VRMC_springBone") {
            extensions.read_object("VRMC_springBone", |springs| {
                read_vrm1(springs, &node_translations, &mut parsed)
            });
            return;
        }
        extensions.read_object("VRM", |vrm| {
            vrm.read_object("secondaryAnimation", |secondary| {
                read_vrm0(secondary, &mut parsed)
            });
        });
    });
    gltf.finish()?;
    Ok(parsed)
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
    fn find_joint(&self, node: i32) -> Option<u32> {
        let node = usize::try_from(node).ok()?;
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
            let Some(joint) = self.find_joint(source.node) else {
                continue;
            };
            cooked_indices[index] = Some(self.out.colliders.len() as u32);
            let collider = Collider {
                joint_name: self.joint(joint).name.clone(),
                joint_index: joint as i32,
                is_capsule: source.is_capsule,
                offset: source.offset,
                tail: if source.is_capsule {
                    source.tail
                } else {
                    source.offset
                },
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
        let center = self.find_joint(source.center_node);
        Spring {
            name,
            joints: Vec::new(),
            collider_group_indices,
            center_joint_name: center.map_or(String::new(), |joint| self.joint(joint).name.clone()),
            center_joint_index: center.map_or(-1, |joint| joint as i32),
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
            joint_index: joint as i32,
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
            .is_some_and(|last| self.joint(joint).parent_index != last.joint_index)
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
    let direction_in_parent = safe_normalize(leaf.bind_translation, -Vec3::UP);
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
        if joint.parent_index >= 0 && (joint.parent_index as usize) < skeleton.joints.len() {
            child_joints[joint.parent_index as usize].push(index as u32);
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
