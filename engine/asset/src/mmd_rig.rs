//! The IK chains and copied turns of an MMD model.

use plana_core::error::{Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Vec3;
use plana_core::reader::{JsonObjectReader, read_object};

const RIG_VERSION: u32 = 1;
pub const MAX_IK_LOOPS: u32 = 1024;

/// How far a joint turns about each axis, in radians; a model may name the two ends in either order.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct AngleLimits {
    min: Vec3,
    max: Vec3,
}

impl AngleLimits {
    pub fn between(one: Vec3, other: Vec3) -> Self {
        Self {
            min: one.min(other),
            max: one.max(other),
        }
    }
    pub fn min(&self) -> Vec3 {
        self.min
    }
    pub fn max(&self) -> Vec3 {
        self.max
    }
}

#[derive(Clone, Debug)]
pub struct IkLink {
    pub joint: u32,
    pub limits: Option<AngleLimits>,
}

#[derive(Clone, Debug)]
pub struct IkChain {
    pub ik_joint: u32,
    pub effector_joint: u32,
    pub loop_count: u32,
    pub limit_angle: f32,
    pub links: Vec<IkLink>,
}

#[derive(Clone, Debug)]
pub struct Append {
    pub joint: u32,
    pub source: u32,
    pub ratio: f32,
    pub rotation: bool,
    pub translation: bool,
    pub local: bool,
}

#[derive(Clone, Debug, Default)]
pub struct MmdRig {
    pub evaluation_order: Vec<u32>,
    pub ik_chains: Vec<IkChain>,
    pub appends: Vec<Append>,
}

impl MmdRig {
    pub fn is_empty(&self) -> bool {
        self.evaluation_order.is_empty()
    }

    pub fn to_json_text(&self) -> String {
        let link_json = |link: &IkLink| {
            let mut entry = json_object! { "Joint": link.joint };
            if let Some(AngleLimits { min, max }) = link.limits {
                entry.set("Min", min.to_array().as_slice());
                entry.set("Max", max.to_array().as_slice());
            }
            entry
        };
        let chain_json = |chain: &IkChain| {
            json_object! {
                "Joint": chain.ik_joint,
                "Effector": chain.effector_joint,
                "Loops": chain.loop_count,
                "LimitAngle": chain.limit_angle,
                "Links": Json::Array(chain.links.iter().map(link_json).collect()),
            }
        };
        let append_json = |append: &Append| {
            json_object! {
                "Joint": append.joint,
                "Source": append.source,
                "Ratio": append.ratio,
                "Rotation": append.rotation,
                "Translation": append.translation,
                "Local": append.local,
            }
        };
        json_object! {
            "Version": RIG_VERSION,
            "Order": self.evaluation_order.as_slice(),
            "Ik": Json::Array(self.ik_chains.iter().map(chain_json).collect()),
            "Append": Json::Array(self.appends.iter().map(append_json).collect()),
        }
        .to_canonical_text()
    }

    pub fn from_json_text(text: &[u8], joint_count: u32) -> Result<Self> {
        let root = Json::parse(text).context("MMD rig")?;
        read_object(&root, "MMD rig", |rig| {
            if rig.required::<u32>("Version")? != RIG_VERSION {
                return Err(rig.error("Version", "must be 1"));
            }
            let evaluation_order: Vec<u32> = rig.required("Order")?;
            if evaluation_order.iter().any(|&joint| joint >= joint_count) {
                return Err(rig.error("Order", "joint index out of range"));
            }
            Ok(Self {
                evaluation_order,
                ik_chains: rig.array("Ik", |chain| read_chain(chain, joint_count))?,
                appends: rig.array("Append", |append| read_append(append, joint_count))?,
            })
        })
    }
}

fn read_joint(reader: &JsonObjectReader, key: &str, joint_count: u32) -> Result<u32> {
    let joint = reader.required(key)?;
    if joint >= joint_count {
        return Err(reader.error(key, "joint index out of range"));
    }
    Ok(joint)
}

fn read_link(link: &JsonObjectReader, joint_count: u32) -> Result<IkLink> {
    let joint = read_joint(link, "Joint", joint_count)?;
    let limits = match (link.has("Min"), link.has("Max")) {
        (true, true) => Some(AngleLimits::between(
            link.required("Min")?,
            link.required("Max")?,
        )),
        (false, false) => None,
        _ => return Err(link.error("Min", "min and max come together")),
    };
    Ok(IkLink { joint, limits })
}

fn read_chain(chain: &JsonObjectReader, joint_count: u32) -> Result<IkChain> {
    let ik_joint = read_joint(chain, "Joint", joint_count)?;
    let effector_joint = read_joint(chain, "Effector", joint_count)?;
    let loop_count = chain.get_or("Loops", 40)?;
    let limit_angle = chain.get_or("LimitAngle", 2.0)?;
    if !(1..=MAX_IK_LOOPS).contains(&loop_count) {
        return Err(chain.error("Loops", "must be from 1 to 1024"));
    }
    if limit_angle <= 0.0 {
        return Err(chain.error("LimitAngle", "must be > 0"));
    }
    let links = chain.array("Links", |link| read_link(link, joint_count))?;
    if links.is_empty() {
        return Err(chain.error("Links", "IK chain without links"));
    }
    Ok(IkChain {
        ik_joint,
        effector_joint,
        loop_count,
        limit_angle,
        links,
    })
}

fn read_append(append: &JsonObjectReader, joint_count: u32) -> Result<Append> {
    let joint = read_joint(append, "Joint", joint_count)?;
    let source = read_joint(append, "Source", joint_count)?;
    if joint == source {
        return Err(append.error("Source", "must differ from joint"));
    }
    Ok(Append {
        joint,
        source,
        ratio: append.get_or("Ratio", 1.0)?,
        rotation: append.get_or_default("Rotation")?,
        translation: append.get_or_default("Translation")?,
        local: append.get_or_default("Local")?,
    })
}
