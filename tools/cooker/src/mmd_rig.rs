//! The IK chains and copied turns of an MMD model, from the `extras.mmd` that convert_pmx_to_gltf.py writes.

use std::collections::BTreeMap;

use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Vec3;
use plana_core::reader::JsonObjectReader;

const RIG_VERSION: u32 = 1;

#[derive(Clone)]
pub struct IkLink {
    pub joint: u32,
    pub limits: Option<(Vec3, Vec3)>,
}

#[derive(Clone)]
pub struct IkChain {
    pub ik_joint: u32,
    pub effector_joint: u32,
    pub loop_count: u32,
    pub limit_angle: f32,
    pub links: Vec<IkLink>,
}

#[derive(Clone)]
pub struct Append {
    pub joint: u32,
    pub source: u32,
    pub ratio: f32,
    pub rotation: bool,
    pub translation: bool,
    pub local: bool,
}

#[derive(Clone, Default)]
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
            let mut entry = json_object! { "joint": link.joint };
            if let Some((min, max)) = link.limits {
                entry.set("min", min.to_array().as_slice());
                entry.set("max", max.to_array().as_slice());
            }
            entry
        };
        let chain_json = |chain: &IkChain| {
            json_object! {
                "joint": chain.ik_joint,
                "effector": chain.effector_joint,
                "loops": chain.loop_count,
                "limit_angle": chain.limit_angle,
                "links": Json::Array(chain.links.iter().map(link_json).collect()),
            }
        };
        let append_json = |append: &Append| {
            json_object! {
                "joint": append.joint,
                "source": append.source,
                "ratio": append.ratio,
                "rotation": append.rotation,
                "translation": append.translation,
                "local": append.local,
            }
        };
        json_object! {
            "version": RIG_VERSION,
            "order": self.evaluation_order.as_slice(),
            "ik": Json::Array(self.ik_chains.iter().map(chain_json).collect()),
            "append": Json::Array(self.appends.iter().map(append_json).collect()),
        }
        .to_canonical_text()
    }
}

#[derive(Default)]
struct BoneSource {
    node: Option<u32>,
    after_physics: bool,
    layer: i64,
}

struct IkLinkSource {
    node: Option<u32>,
    limits: Option<(Vec3, Vec3)>,
}

struct IkSource {
    node: Option<u32>,
    target: Option<u32>,
    loop_count: u32,
    limit_angle: f32,
    links: Vec<IkLinkSource>,
}

struct AppendSource {
    node: Option<u32>,
    source: Option<u32>,
    ratio: f32,
    rotation: bool,
    translation: bool,
    local: bool,
}

#[derive(Default)]
struct Source {
    bones: Vec<BoneSource>,
    ik: Vec<IkSource>,
    append: Vec<AppendSource>,
}

fn read_ik(ik: &mut JsonObjectReader) -> IkSource {
    ik.skip("name");
    let mut parsed = IkSource {
        node: ik.read_optional("node"),
        target: ik.read_optional("target"),
        loop_count: 40,
        limit_angle: 2.0,
        links: Vec::new(),
    };
    ik.read("loop_count", &mut parsed.loop_count);
    ik.read("limit_angle", &mut parsed.limit_angle);
    ik.read_array("links", |link| {
        let node = link.read_optional("node");
        let min = link.read_optional("limit_min");
        let max = link.read_optional("limit_max");
        parsed.links.push(IkLinkSource {
            node,
            limits: min.zip(max),
        });
    });
    parsed
}

fn read_append(append: &mut JsonObjectReader) -> AppendSource {
    append.skip("name");
    let mut parsed = AppendSource {
        node: append.read_optional("node"),
        source: append.read_optional("source"),
        ratio: 1.0,
        rotation: false,
        translation: false,
        local: false,
    };
    append.read("ratio", &mut parsed.ratio);
    append.read("rotation", &mut parsed.rotation);
    append.read("translation", &mut parsed.translation);
    append.read("local", &mut parsed.local);
    parsed
}

fn read_source(reader: &mut JsonObjectReader) -> Source {
    for key in ["version", "source", "rigid_bodies", "joints", "morphs"] {
        reader.skip(key);
    }
    let mut out = Source::default();
    reader.read_array("bones", |bone| {
        bone.skip("name");
        bone.skip("name_sjis");
        let mut parsed = BoneSource {
            node: bone.read_optional("node"),
            ..BoneSource::default()
        };
        bone.read("after_physics", &mut parsed.after_physics);
        bone.read("layer", &mut parsed.layer);
        out.bones.push(parsed);
    });
    reader.read_array("ik", |ik| out.ik.push(read_ik(ik)));
    reader.read_array("append", |append| out.append.push(read_append(append)));
    out
}

/// After-physics bones last, then by deform layer, then by PMX index.
fn evaluation_order(
    bones: &[BoneSource],
    joint_of: impl Fn(Option<u32>) -> Option<u32>,
) -> Vec<u32> {
    let mut order: Vec<_> = bones
        .iter()
        .filter_map(|bone| Some((bone.after_physics, bone.layer, joint_of(bone.node)?)))
        .collect();
    order.sort_by_key(|&(after_physics, layer, _)| (after_physics, layer));
    order.into_iter().map(|(_, _, joint)| joint).collect()
}

fn build_rig(source: &Source, node_to_joint: &BTreeMap<usize, u32>) -> MmdRig {
    let joint_of = |node: Option<u32>| node_to_joint.get(&(node? as usize)).copied();
    let build_chain = |ik: &IkSource| -> Option<IkChain> {
        let ik_joint = joint_of(ik.node)?;
        let effector_joint = joint_of(ik.target)?;
        if ik.links.is_empty() {
            return None;
        }
        let links = ik.links.iter().map(|link| {
            Some(IkLink {
                joint: joint_of(link.node)?,
                limits: link.limits,
            })
        });
        Some(IkChain {
            ik_joint,
            effector_joint,
            loop_count: ik.loop_count.clamp(1, 1024),
            limit_angle: if ik.limit_angle > 0.0 {
                ik.limit_angle
            } else {
                2.0
            },
            links: links.collect::<Option<_>>()?,
        })
    };
    let build_append = |append: &AppendSource| -> Option<Append> {
        let joint = joint_of(append.node)?;
        let source = joint_of(append.source)?;
        (joint != source && (append.rotation || append.translation)).then_some(Append {
            joint,
            source,
            ratio: append.ratio,
            rotation: append.rotation,
            translation: append.translation,
            local: append.local,
        })
    };
    MmdRig {
        evaluation_order: evaluation_order(&source.bones, joint_of),
        ik_chains: source.ik.iter().filter_map(build_chain).collect(),
        appends: source.append.iter().filter_map(build_append).collect(),
    }
}

pub fn build_mmd_rig(gltf_json: &Json, node_to_joint: &BTreeMap<usize, u32>) -> Result<MmdRig> {
    // The glTF root and `extras` carry keys of other tools; `extras.mmd` is ours and is read strictly.
    let mut gltf = JsonObjectReader::allowing_unknown(gltf_json, "");
    let mut source = None;
    gltf.read_object("extras", |extras| {
        if let Some(mmd) = extras.find("mmd") {
            let mut reader = JsonObjectReader::new(mmd, extras.child_path("mmd"));
            let parsed = read_source(&mut reader);
            source = Some(reader.finish().map(|()| parsed));
        }
    });
    gltf.finish()?;
    match source {
        None => Ok(MmdRig::default()),
        Some(source) => Ok(build_rig(&source?, node_to_joint)),
    }
}
