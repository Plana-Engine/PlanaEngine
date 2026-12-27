//! The IK chains and copied turns of an MMD model.

use plana_core::error::{Result, ResultContext};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Vec3;
use plana_core::reader::JsonObjectReader;

const RIG_VERSION: u32 = 1;
pub const MAX_IK_LOOPS: u32 = 1024;

#[derive(Clone, Debug)]
pub struct IkLink {
    pub joint: u32,
    pub limits: Option<(Vec3, Vec3)>,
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
            if let Some((min, max)) = link.limits {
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
        let mut reader = JsonObjectReader::new(&root, "MMD rig");
        let mut version = 0;
        reader.read_required("Version", &mut version);
        if version != RIG_VERSION {
            reader.fail("Version", "must be 1");
        }
        let mut rig = Self::default();
        reader.read_required("Order", &mut rig.evaluation_order);
        if rig
            .evaluation_order
            .iter()
            .any(|&joint| joint >= joint_count)
        {
            reader.fail("Order", "joint index out of range");
        }
        reader.read_array("Ik", |chain| {
            rig.ik_chains.push(read_chain(chain, joint_count));
        });
        reader.read_array("Append", |append| {
            rig.appends.push(read_append(append, joint_count));
        });
        reader.finish()?;
        Ok(rig)
    }
}

fn read_joint(reader: &mut JsonObjectReader, key: &str, joint_count: u32) -> u32 {
    let mut joint = joint_count;
    reader.read_required(key, &mut joint);
    if joint >= joint_count {
        reader.fail(key, "joint index out of range");
    }
    joint
}

fn read_link(reader: &mut JsonObjectReader, joint_count: u32) -> IkLink {
    let joint = read_joint(reader, "Joint", joint_count);
    if reader.has("Min") != reader.has("Max") {
        reader.fail("Min", "min and max come together");
    }
    let (mut min, mut max) = (Vec3::ZERO, Vec3::ZERO);
    reader.read("Min", &mut min);
    reader.read("Max", &mut max);
    IkLink {
        joint,
        limits: reader.has("Min").then_some((min, max)),
    }
}

fn read_chain(reader: &mut JsonObjectReader, joint_count: u32) -> IkChain {
    let mut chain = IkChain {
        ik_joint: read_joint(reader, "Joint", joint_count),
        effector_joint: read_joint(reader, "Effector", joint_count),
        loop_count: 40,
        limit_angle: 2.0,
        links: Vec::new(),
    };
    reader.read("Loops", &mut chain.loop_count);
    reader.read("LimitAngle", &mut chain.limit_angle);
    if !(1..=MAX_IK_LOOPS).contains(&chain.loop_count) {
        reader.fail("Loops", "must be from 1 to 1024");
    }
    if chain.limit_angle <= 0.0 {
        reader.fail("LimitAngle", "must be > 0");
    }
    reader.read_array("Links", |link| {
        chain.links.push(read_link(link, joint_count));
    });
    if chain.links.is_empty() {
        reader.fail("Links", "IK chain without links");
    }
    chain
}

fn read_append(reader: &mut JsonObjectReader, joint_count: u32) -> Append {
    let mut append = Append {
        joint: read_joint(reader, "Joint", joint_count),
        source: read_joint(reader, "Source", joint_count),
        ratio: 1.0,
        rotation: false,
        translation: false,
        local: false,
    };
    if append.joint == append.source {
        reader.fail("Source", "must differ from joint");
    }
    reader.read("Ratio", &mut append.ratio);
    reader.read("Rotation", &mut append.rotation);
    reader.read("Translation", &mut append.translation);
    reader.read("Local", &mut append.local);
    append
}
