//! Hair and cloth chains that swing.

use crate::avatar_json::{joint_index_json, read_joint_index, vec3_json};
use crate::skeleton::Skeleton;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Vec3;
use plana_core::reader::JsonObjectReader;

#[derive(Clone, Debug, Default)]
pub struct Collider {
    pub joint_name: String,
    pub joint_index: Option<u32>,
    pub offset: Vec3,
    /// The other end of a capsule; a sphere has none.
    pub tail: Option<Vec3>,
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
            gravity_direction: Vec3::NEG_Y,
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
        "joint_name": &joint.joint_name,
        "joint_index": joint_index_json(joint.joint_index),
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
                "joint_index": joint_index_json(collider.joint_index),
                "shape": if collider.tail.is_some() { "capsule" } else { "sphere" },
                "offset": vec3_json(collider.offset),
                "radius": collider.radius,
            };
            if let Some(tail) = collider.tail {
                json.set("tail", vec3_json(tail));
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
                "center_joint_index": joint_index_json(spring.center_joint_index),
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

    /// Colliders and joints without a joint name are left out.
    pub(crate) fn read(set: &JsonObjectReader) -> Result<Self> {
        let colliders = set.array("colliders", read_collider)?;
        let mut groups = set.array("collider_groups", |group| {
            Ok(ColliderGroup {
                name: group.get_or_default("name")?,
                collider_indices: group.get_or_default("colliders")?,
            })
        })?;
        let mut springs = set.array("springs", read_spring)?;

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
        Ok(Self {
            collider_groups: groups,
            springs,
            ..set
        })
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

fn read_collider(collider: &JsonObjectReader) -> Result<Collider> {
    let joint_name = collider.get_or_default("joint_name")?;
    let joint_index = read_joint_index(collider, "joint_index")?;
    let is_capsule = match collider.get::<String>("shape")?.as_deref() {
        Some("capsule") => true,
        Some("sphere") | None => false,
        Some(_) => return Err(collider.error("shape", "must be sphere or capsule")),
    };
    let offset = collider.get_or_default("offset")?;
    let tail = collider.get_or("tail", offset)?;
    Ok(Collider {
        joint_name,
        joint_index,
        offset,
        tail: is_capsule.then_some(tail),
        radius: non_negative_or(collider.get_or_default("radius")?, 0.0),
    })
}

fn read_swing(joint: &JsonObjectReader) -> Result<Swing> {
    let normal = Swing::default();
    Ok(Swing {
        hit_radius: non_negative_or(joint.get_or("hit_radius", normal.hit_radius)?, 0.0),
        stiffness: non_negative_or(joint.get_or("stiffness", normal.stiffness)?, 1.0),
        gravity_power: joint.get_or("gravity_power", normal.gravity_power)?,
        gravity_direction: joint.get_or("gravity_direction", normal.gravity_direction)?,
        drag_force: joint
            .get_or("drag_force", normal.drag_force)?
            .clamp(0.0, 1.0),
        max_angle_rad: non_negative_or(joint.get_or("max_angle_rad", normal.max_angle_rad)?, 0.0),
        turns_with_parent: joint.get_or("rigid", normal.turns_with_parent)?,
        pull_toward_pose: joint
            .get_or("pose_pull", normal.pull_toward_pose)?
            .clamp(0.0, 1.0),
    })
}

fn read_spring_joint(joint: &JsonObjectReader) -> Result<SpringJoint> {
    Ok(SpringJoint {
        joint_name: joint.get_or_default("joint_name")?,
        joint_index: read_joint_index(joint, "joint_index")?,
        swing: read_swing(joint)?,
        side_joint_names: joint.get_or_default("side_joints")?,
    })
}

fn read_spring(spring: &JsonObjectReader) -> Result<Spring> {
    let name = spring.get_or_default("name")?;
    let center_joint_name: String = spring.get_or_default("center_joint_name")?;
    let center_joint_index = read_joint_index(spring, "center_joint_index")?;
    Ok(Spring {
        name,
        center_joint_index: center_joint_index.filter(|_| !center_joint_name.is_empty()),
        center_joint_name,
        end_tail_local_offset: spring.get_or_default("end_tail_local_offset")?,
        collider_group_indices: spring.get_or_default("collider_groups")?,
        joints: spring.array("joints", read_spring_joint)?,
    })
}
