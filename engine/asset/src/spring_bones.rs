//! Hair and cloth chains that swing.

use crate::avatar_json::{joint_index_json, read_joint_index, vec3_json};
use crate::skeleton::Skeleton;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Vec3;
use plana_core::reader::JsonObjectReader;

#[derive(Clone, Debug, Default)]
pub struct Collider {
    pub joint_name: String,
    pub joint_index: Option<u32>,
    pub is_capsule: bool,
    pub offset: Vec3,
    pub tail: Vec3,
    pub radius: f32,
}

#[derive(Clone, Debug, Default)]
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

#[derive(Clone, Debug, Default)]
pub struct SpringJoint {
    pub joint_name: String,
    pub joint_index: Option<u32>,
    pub swing: Swing,
    pub side_joint_names: Vec<String>,
}

#[derive(Clone, Debug, Default)]
pub struct Spring {
    pub name: String,
    pub joints: Vec<SpringJoint>,
    pub collider_group_indices: Vec<u32>,
    pub center_joint_name: String,
    pub center_joint_index: Option<u32>,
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
        "JointName": &joint.joint_name,
        "JointIndex": joint_index_json(joint.joint_index),
        "HitRadius": swing.hit_radius,
        "Stiffness": swing.stiffness,
        "GravityPower": swing.gravity_power,
        "GravityDirection": vec3_json(swing.gravity_direction),
        "DragForce": swing.drag_force,
    };
    if swing.max_angle_rad > 0.0 {
        json.set("MaxAngleRad", swing.max_angle_rad);
    }
    if swing.turns_with_parent {
        json.set("Rigid", true);
    }
    if swing.pull_toward_pose > 0.0 {
        json.set("PosePull", swing.pull_toward_pose);
    }
    if !joint.side_joint_names.is_empty() {
        json.set("SideJoints", joint.side_joint_names.clone());
    }
    json
}

impl SpringBoneSet {
    pub fn to_json(&self) -> Json {
        let collider_json = |collider: &Collider| {
            let mut json = json_object! {
                "JointName": &collider.joint_name,
                "JointIndex": joint_index_json(collider.joint_index),
                "Shape": if collider.is_capsule { "capsule" } else { "sphere" },
                "Offset": vec3_json(collider.offset),
                "Radius": collider.radius,
            };
            if collider.is_capsule {
                json.set("Tail", vec3_json(collider.tail));
            }
            json
        };
        let group_json = |group: &ColliderGroup| {
            json_object! { "Name": &group.name, "Colliders": group.collider_indices.as_slice() }
        };
        let spring_json = |spring: &Spring| {
            json_object! {
                "Name": &spring.name,
                "CenterJointName": &spring.center_joint_name,
                "CenterJointIndex": joint_index_json(spring.center_joint_index),
                "ColliderGroups": spring.collider_group_indices.as_slice(),
                "EndTailLocalOffset": vec3_json(spring.end_tail_local_offset),
                "Joints": Json::Array(spring.joints.iter().map(joint_json).collect()),
            }
        };
        json_object! {
            "Colliders": Json::Array(self.colliders.iter().map(collider_json).collect()),
            "ColliderGroups": Json::Array(self.collider_groups.iter().map(group_json).collect()),
            "Springs": Json::Array(self.springs.iter().map(spring_json).collect()),
        }
    }

    /// Colliders and joints without a joint name are left out.
    pub(crate) fn read(reader: &mut JsonObjectReader) -> Self {
        let (mut colliders, mut groups, mut springs) = (Vec::new(), Vec::new(), Vec::new());
        reader.read_array("Colliders", |collider| {
            colliders.push(read_collider(collider));
        });
        reader.read_array("ColliderGroups", |group| {
            let mut parsed = ColliderGroup::default();
            group.read("Name", &mut parsed.name);
            group.read("Colliders", &mut parsed.collider_indices);
            groups.push(parsed);
        });
        reader.read_array("Springs", |spring| springs.push(read_spring(spring)));

        let mut set = Self::default();
        let mut kept_indices = Vec::with_capacity(colliders.len());
        for collider in colliders {
            let is_kept = !collider.joint_name.is_empty();
            kept_indices.push(is_kept.then_some(set.colliders.len() as u32));
            if is_kept {
                set.colliders.push(collider);
            }
        }
        for group in &mut groups {
            let kept = group
                .collider_indices
                .iter()
                .filter_map(|&index| *kept_indices.get(index as usize)?);
            group.collider_indices = kept.collect();
        }
        for spring in &mut springs {
            spring
                .collider_group_indices
                .retain(|&index| (index as usize) < groups.len());
            spring.joints.retain(|joint| !joint.joint_name.is_empty());
        }
        springs.retain(|spring| !spring.joints.is_empty());
        Self {
            collider_groups: groups,
            springs,
            ..set
        }
    }

    pub(crate) fn resolve_joints(&mut self, skeleton: &Skeleton) {
        for collider in &mut self.colliders {
            collider.joint_index =
                skeleton.resolve_joint(&collider.joint_name, collider.joint_index);
        }
        for spring in &mut self.springs {
            spring.center_joint_index =
                skeleton.resolve_joint(&spring.center_joint_name, spring.center_joint_index);
            for joint in &mut spring.joints {
                joint.joint_index = skeleton.resolve_joint(&joint.joint_name, joint.joint_index);
            }
        }
    }
}

/// A finite number that is not negative, or the fallback.
fn non_negative_or(value: f32, fallback: f32) -> f32 {
    if value >= 0.0 { value } else { fallback }
}

fn read_collider(reader: &mut JsonObjectReader) -> Collider {
    let mut out = Collider::default();
    let mut shape = "sphere".to_owned();
    reader.read("JointName", &mut out.joint_name);
    out.joint_index = read_joint_index(reader, "JointIndex");
    reader.read("Shape", &mut shape);
    if shape != "sphere" && shape != "capsule" {
        reader.fail("Shape", "must be sphere or capsule");
    }
    out.is_capsule = shape == "capsule";
    reader.read("Offset", &mut out.offset);
    out.tail = out.offset;
    reader.read("Tail", &mut out.tail);
    reader.read("Radius", &mut out.radius);
    out.radius = non_negative_or(out.radius, 0.0);
    out
}

fn read_spring_joint(reader: &mut JsonObjectReader) -> SpringJoint {
    let mut out = SpringJoint::default();
    reader.read("JointName", &mut out.joint_name);
    out.joint_index = read_joint_index(reader, "JointIndex");
    let swing = &mut out.swing;
    reader.read("HitRadius", &mut swing.hit_radius);
    reader.read("Stiffness", &mut swing.stiffness);
    reader.read("GravityPower", &mut swing.gravity_power);
    reader.read("GravityDirection", &mut swing.gravity_direction);
    reader.read("DragForce", &mut swing.drag_force);
    reader.read("MaxAngleRad", &mut swing.max_angle_rad);
    reader.read("Rigid", &mut swing.turns_with_parent);
    reader.read("PosePull", &mut swing.pull_toward_pose);
    reader.read("SideJoints", &mut out.side_joint_names);
    swing.hit_radius = non_negative_or(swing.hit_radius, 0.0);
    swing.stiffness = non_negative_or(swing.stiffness, 1.0);
    swing.drag_force = swing.drag_force.clamp(0.0, 1.0);
    swing.max_angle_rad = non_negative_or(swing.max_angle_rad, 0.0);
    swing.pull_toward_pose = swing.pull_toward_pose.clamp(0.0, 1.0);
    out
}

fn read_spring(reader: &mut JsonObjectReader) -> Spring {
    let mut out = Spring::default();
    reader.read("Name", &mut out.name);
    reader.read("CenterJointName", &mut out.center_joint_name);
    out.center_joint_index =
        read_joint_index(reader, "CenterJointIndex").filter(|_| !out.center_joint_name.is_empty());
    reader.read("EndTailLocalOffset", &mut out.end_tail_local_offset);
    reader.read("ColliderGroups", &mut out.collider_group_indices);
    reader.read_array("Joints", |joint| out.joints.push(read_spring_joint(joint)));
    out
}
