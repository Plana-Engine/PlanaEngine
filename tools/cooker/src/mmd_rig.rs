//! The IK chains and copied turns of an MMD model, from the `extras.mmd` that convert_pmx_to_gltf.py writes.

use std::collections::BTreeMap;

use plana_asset::mmd_rig::{AngleLimits, Append, IkChain, IkLink, MAX_IK_LOOPS, MmdRig};
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::math::Vec3;
use plana_core::reader::{JsonObjectReader, read_object, read_object_allowing_unknown};

struct BoneSource {
    node: Option<u32>,
    after_physics: bool,
    layer: i64,
}

struct IkLinkSource {
    node: Option<u32>,
    limits: Option<AngleLimits>,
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

struct Source {
    bones: Vec<BoneSource>,
    ik: Vec<IkSource>,
    append: Vec<AppendSource>,
}

fn read_bone(bone: &JsonObjectReader) -> Result<BoneSource> {
    bone.skip("name");
    bone.skip("name_sjis");
    Ok(BoneSource {
        node: bone.get_nullable("node")?,
        after_physics: bone.get_or_default("after_physics")?,
        layer: bone.get_or_default("layer")?,
    })
}

fn read_ik_link(link: &JsonObjectReader) -> Result<IkLinkSource> {
    let node = link.get_nullable("node")?;
    let min: Option<Vec3> = link.get_nullable("limit_min")?;
    let max: Option<Vec3> = link.get_nullable("limit_max")?;
    Ok(IkLinkSource {
        node,
        limits: min
            .zip(max)
            .map(|(min, max)| AngleLimits::between(min, max)),
    })
}

fn read_ik(ik: &JsonObjectReader) -> Result<IkSource> {
    ik.skip("name");
    Ok(IkSource {
        node: ik.get_nullable("node")?,
        target: ik.get_nullable("target")?,
        loop_count: ik.get_or("loop_count", 40)?,
        limit_angle: ik.get_or("limit_angle", 2.0)?,
        links: ik.array("links", read_ik_link)?,
    })
}

fn read_append(append: &JsonObjectReader) -> Result<AppendSource> {
    append.skip("name");
    Ok(AppendSource {
        node: append.get_nullable("node")?,
        source: append.get_nullable("source")?,
        ratio: append.get_or("ratio", 1.0)?,
        rotation: append.get_or_default("rotation")?,
        translation: append.get_or_default("translation")?,
        local: append.get_or_default("local")?,
    })
}

fn read_source(mmd: &JsonObjectReader) -> Result<Source> {
    for key in ["version", "source", "rigid_bodies", "joints", "morphs"] {
        mmd.skip(key);
    }
    Ok(Source {
        bones: mmd.array("bones", read_bone)?,
        ik: mmd.array("ik", read_ik)?,
        append: mmd.array("append", read_append)?,
    })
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
            loop_count: ik.loop_count.clamp(1, MAX_IK_LOOPS),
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
    let source = read_object_allowing_unknown(gltf_json, "", |gltf| {
        gltf.object("extras", |extras| {
            let mmd = extras.find("mmd");
            mmd.map(|mmd| read_object(mmd, extras.child_path("mmd"), read_source))
                .transpose()
        })
    })?;
    Ok(source
        .flatten()
        .map(|source| build_rig(&source, node_to_joint))
        .unwrap_or_default())
}
