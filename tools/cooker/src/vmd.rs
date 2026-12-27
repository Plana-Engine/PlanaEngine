//! Bakes a MikuMikuDance motion (.vmd) onto a model converted by `scripts/content/convert_pmx_to_gltf.py`.

use std::collections::{BTreeMap, HashMap};
use std::path::Path;

use crate::animation::cook_animation_data;
use crate::axes::{self, turn_rotation_to_engine_forward, turn_to_engine_forward};
use crate::files::{self, CookedFile};
use crate::format::{
    self, AnimationChannelRecord, AssetKind, CAMERA_ORBIT_ARITY, Interpolation, TargetProperty,
    channel_flag,
};
use crate::skeleton::{self, JointOrder, NodeTree};
use crate::vrm;
use plana_asset::animation::AnimationClip;
use plana_asset::manifest::check_asset_key;
use plana_core::bail;
use plana_core::error::{Error, Result, ResultContext};
use plana_core::json::Json;
use plana_core::math::{Quat, Vec3, max, min, slerp_shortest};
use plana_core::reader::JsonObjectReader;
use plana_platform::disk::{path_text, read_file};

const VMD_FRAMES_PER_SECOND: f32 = 30.0;
const MOST_FRAMES: u32 = 24 * 60 * 60 * VMD_FRAMES_PER_SECOND as u32;
const VMD_BONE_NAME_BYTES: usize = 15;
const VMD_IK_NAME_BYTES: usize = 20;
const MAX_REDUCED_SPAN: usize = 120;
const CUT_TIME_EPSILON: f32 = 1e-5;

/// Names stay in the file's own encoding, CP932.
type Name = Vec<u8>;

trait Key {
    fn frame(&self) -> u32;
}

macro_rules! keys {
    ($(struct $name:ident { $($field:ident: $type:ty),* $(,)? })*) => {
        $(struct $name { frame: u32, $($field: $type),* }
        impl Key for $name {
            fn frame(&self) -> u32 {
                self.frame
            }
        })*
    };
}
keys! {
    struct BoneKey { name: Name, position: [f32; 3], rotation_xyzw: [f32; 4], curves: [u8; 64] }
    struct MorphKey { name: Name, weight: f32 }
    struct CameraKey { distance: f32, target: [f32; 3], rotation: [f32; 3], curves: [u8; 24], fov_deg: u32 }
    struct LightKey { color: [f32; 3], direction: [f32; 3] }
    struct IkKey { name: Name, enabled: bool }
}

#[derive(Default)]
struct Motion {
    bones: Vec<BoneKey>,
    morphs: Vec<MorphKey>,
    cameras: Vec<CameraKey>,
    lights: Vec<LightKey>,
    iks: Vec<IkKey>,
}

struct ByteReader<'a> {
    rest: &'a [u8],
    has_non_finite: bool,
}

impl<'a> ByteReader<'a> {
    fn take(&mut self, count: usize) -> Result<&'a [u8]> {
        let Some((taken, rest)) = self.rest.split_at_checked(count) else {
            bail!("the file ends too early");
        };
        self.rest = rest;
        Ok(taken)
    }
    fn array<const COUNT: usize>(&mut self) -> Result<[u8; COUNT]> {
        let mut out = [0; COUNT];
        out.copy_from_slice(self.take(COUNT)?);
        Ok(out)
    }
    fn u32(&mut self) -> Result<u32> {
        self.array().map(u32::from_le_bytes)
    }
    fn f32(&mut self) -> Result<f32> {
        let value = self.array().map(f32::from_le_bytes)?;
        self.has_non_finite |= !value.is_finite();
        Ok(value)
    }
    fn floats<const COUNT: usize>(&mut self) -> Result<[f32; COUNT]> {
        let mut out = [0.0; COUNT];
        for value in &mut out {
            *value = self.f32()?;
        }
        Ok(out)
    }
    fn name(&mut self, field_bytes: usize) -> Result<Name> {
        let field = self.take(field_bytes)?;
        Ok(field
            .split(|&byte| byte == 0)
            .next()
            .unwrap_or_default()
            .to_vec())
    }
}

/// A section is its record count and that many records. Older files end before the last sections, so a section past the
/// end of the file is empty.
fn read_section_count(reader: &mut ByteReader, record_bytes: usize) -> Result<u32> {
    if reader.rest.is_empty() {
        return Ok(0);
    }
    let count = reader
        .u32()
        .map_err(|_| Error::invalid("truncated section count"))?;
    if u64::from(count) * record_bytes as u64 > reader.rest.len() as u64 {
        bail!("section is larger than the file");
    }
    Ok(count)
}

fn read_section<K>(
    reader: &mut ByteReader,
    record_bytes: usize,
    read_key: impl Fn(&mut ByteReader) -> Result<K>,
) -> Result<Vec<K>> {
    let count = read_section_count(reader, record_bytes)?;
    (0..count).map(|_| read_key(reader)).collect()
}

fn read_bone_key(reader: &mut ByteReader) -> Result<BoneKey> {
    Ok(BoneKey {
        name: reader.name(VMD_BONE_NAME_BYTES)?,
        frame: reader.u32()?,
        position: reader.floats()?,
        rotation_xyzw: reader.floats()?,
        curves: reader.array()?,
    })
}

fn read_morph_key(reader: &mut ByteReader) -> Result<MorphKey> {
    Ok(MorphKey {
        name: reader.name(VMD_BONE_NAME_BYTES)?,
        frame: reader.u32()?,
        weight: reader.f32()?,
    })
}

fn read_camera_key(reader: &mut ByteReader) -> Result<CameraKey> {
    let key = CameraKey {
        frame: reader.u32()?,
        distance: reader.f32()?,
        target: reader.floats()?,
        rotation: reader.floats()?,
        curves: reader.array()?,
        fov_deg: reader.u32()?,
    };
    reader.take(1)?; // Perspective flag.
    Ok(key)
}

fn read_light_key(reader: &mut ByteReader) -> Result<LightKey> {
    Ok(LightKey {
        frame: reader.u32()?,
        color: reader.floats()?,
        direction: reader.floats()?,
    })
}

/// Each record shows or hides the model and lists the IK chains it switches.
fn read_ik_section(reader: &mut ByteReader) -> Result<Vec<IkKey>> {
    const RECORD_BYTES: usize = 9;
    let mut keys = Vec::new();
    for _ in 0..read_section_count(reader, RECORD_BYTES)? {
        if reader.rest.len() < RECORD_BYTES {
            bail!("truncated IK key");
        }
        let frame = reader.u32()?;
        reader.take(1)?; // Model visibility.
        let states = reader.u32()?;
        if u64::from(states) * (VMD_IK_NAME_BYTES as u64 + 1) > reader.rest.len() as u64 {
            bail!("truncated IK states");
        }
        for _ in 0..states {
            let name = reader.name(VMD_IK_NAME_BYTES)?;
            keys.push(IkKey {
                frame,
                name,
                enabled: reader.take(1)? != [0],
            });
        }
    }
    Ok(keys)
}

fn skip_header(reader: &mut ByteReader) -> Result<()> {
    let signature = reader
        .name(30)
        .map_err(|_| Error::invalid("not a VMD file (too short)"))?;
    let model_name_bytes = if signature.starts_with(b"Vocaloid Motion Data 0002") {
        20
    } else if signature.starts_with(b"Vocaloid Motion Data file") {
        10
    } else {
        bail!("not a VMD file (bad signature)");
    };
    reader
        .take(model_name_bytes)
        .map_err(|_| Error::invalid("truncated VMD header"))?;
    Ok(())
}

fn parse_vmd(bytes: &[u8]) -> Result<Motion> {
    const SHADOW_KEY_BYTES: usize = 9;
    let mut reader = ByteReader {
        rest: bytes,
        has_non_finite: false,
    };
    skip_header(&mut reader)?;
    let mut motion = Motion {
        bones: read_section(&mut reader, 111, read_bone_key)?,
        morphs: read_section(&mut reader, 23, read_morph_key)?,
        cameras: read_section(&mut reader, 61, read_camera_key)?,
        lights: read_section(&mut reader, 28, read_light_key)?,
        iks: Vec::new(),
    };
    let shadows = read_section_count(&mut reader, SHADOW_KEY_BYTES)?;
    reader.take(shadows as usize * SHADOW_KEY_BYTES)?;
    motion.iks = read_ik_section(&mut reader)?;
    if reader.has_non_finite {
        bail!("a key holds a value that is not a number");
    }
    Ok(motion)
}

/// MMD interpolation curve: cubic bezier from (0, 0) to (1, 1) with control points in 0..127. Returns the curve's y at
/// x = `t`.
fn evaluate_bezier(x1: u8, y1: u8, x2: u8, y2: u8, t: f32) -> f32 {
    if x1 == y1 && x2 == y2 {
        return t;
    }
    let part = |byte: u8| f64::from(byte) / 127.0;
    let curve = |p1: f64, p2: f64, s: f64| {
        let inverse = 1.0 - s;
        (3.0 * inverse * inverse * s * p1) + (3.0 * inverse * s * s * p2) + (s * s * s)
    };
    let (mut low, mut high) = (0.0, 1.0);
    let target = f64::from(t).clamp(0.0, 1.0);
    for _ in 0..40 {
        let mid = f64::midpoint(low, high);
        if curve(part(x1), part(x2), mid) < target {
            low = mid;
        } else {
            high = mid;
        }
    }
    curve(part(y1), part(y2), f64::midpoint(low, high)) as f32
}

/// Each row of 16 bytes starts with its own curve (X, Y, Z, rotation) at every fourth byte. The first row repeats the
/// other curves in between, but there MMD stores its physics toggle over the first bytes of Z and rotation.
fn bone_curve(curves: &[u8; 64], curve: usize, t: f32) -> f32 {
    let row = curve * 16;
    evaluate_bezier(
        curves[row],
        curves[row + 4],
        curves[row + 8],
        curves[row + 12],
        t,
    )
}

fn camera_curve(curves: &[u8; 24], curve: usize, t: f32) -> f32 {
    let base = curve * 4;
    evaluate_bezier(
        curves[base],
        curves[base + 2],
        curves[base + 1],
        curves[base + 3],
        t,
    )
}

/// The keys around a frame and how far between them it is.
fn find_segment<'a, K: Key>(keys: &[&'a K], frame: f32) -> (&'a K, &'a K, f32) {
    let (first, last) = (keys[0], keys[keys.len() - 1]);
    if frame <= first.frame() as f32 {
        return (first, first, 0.0);
    }
    if frame >= last.frame() as f32 {
        return (last, last, 0.0);
    }
    let upper = keys.partition_point(|key| !(frame < key.frame() as f32));
    let (previous, next) = (keys[upper - 1], keys[upper]);
    let span = (next.frame() - previous.frame()) as f32;
    (
        previous,
        next,
        if span > 0.0 {
            (frame - previous.frame() as f32) / span
        } else {
            0.0
        },
    )
}

/// The last key of each frame counts.
fn sorted_unique_keys<'a, K: Key>(keys: &[&'a K]) -> Vec<&'a K> {
    let mut sorted = keys.to_vec();
    sorted.sort_by_key(|key| key.frame());
    let mut unique: Vec<&K> = Vec::new();
    for key in sorted {
        match unique.last_mut() {
            Some(last) if last.frame() == key.frame() => *last = key,
            _ => unique.push(key),
        }
    }
    unique
}

fn keys_by_name<K>(keys: &[K], name_of: impl Fn(&K) -> &Name) -> BTreeMap<Name, Vec<&K>> {
    let mut by_name: BTreeMap<Name, Vec<&K>> = BTreeMap::new();
    for key in keys {
        by_name.entry(name_of(key).clone()).or_default().push(key);
    }
    by_name
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum SampleMetric {
    MaxAbsolute,
    QuatAngle,
}

#[derive(Clone)]
struct BakedTrack {
    stride: usize,
    times: Vec<f32>,
    values: Vec<f32>,
    protected: Vec<bool>,
}

impl BakedTrack {
    fn new(stride: usize) -> Self {
        Self {
            stride,
            times: Vec::new(),
            values: Vec::new(),
            protected: Vec::new(),
        }
    }
    fn push(&mut self, time: f32, sample: &[f32], keep: bool) {
        self.times.push(time);
        self.values.extend_from_slice(sample);
        self.protected.push(keep);
    }
    fn len(&self) -> usize {
        self.times.len()
    }
    fn at(&self, index: usize) -> &[f32] {
        &self.values[index * self.stride..][..self.stride]
    }
    fn quat_at(&self, index: usize) -> Quat {
        let value = self.at(index);
        Quat::from_array([value[0], value[1], value[2], value[3]])
    }

    fn sample_error(&self, metric: SampleMetric, from: usize, to: usize, probe: usize) -> f32 {
        let span = self.times[to] - self.times[from];
        let alpha = if span > 0.0 {
            (self.times[probe] - self.times[from]) / span
        } else {
            0.0
        };
        if metric == SampleMetric::QuatAngle {
            let lerped = slerp_shortest(self.quat_at(from), self.quat_at(to), alpha);
            let between =
                Quat::from_xyzw(-lerped.x, -lerped.y, -lerped.z, lerped.w) * self.quat_at(probe);
            return 2.0 * min(1.0, Vec3::new(between.x, between.y, between.z).length()).asin();
        }
        let mut worst = 0.0;
        for ((a, b), p) in self.at(from).iter().zip(self.at(to)).zip(self.at(probe)) {
            let lerped = a + ((b - a) * alpha);
            worst = max(worst, (lerped - p).abs());
        }
        worst
    }

    /// Leaves out the samples that a straight line between their neighbors already gives.
    fn reduced(&self, metric: SampleMetric, tolerance: f32) -> Self {
        let count = self.len();
        if count <= 2 {
            return self.clone();
        }
        let mut out = Self::new(self.stride);
        if (1..count).all(|index| {
            !self.protected[index] && self.sample_error(metric, 0, 0, index) <= tolerance
        }) {
            out.push(self.times[0], self.at(0), false);
            return out;
        }

        let mut keep = vec![false; count];
        keep[0] = true;
        keep[count - 1] = true;
        let mut anchor = 0;
        for index in 1..count - 1 {
            let end = index + 1;
            let fits = !self.protected[index]
                && end - anchor <= MAX_REDUCED_SPAN
                && (anchor + 1..end)
                    .all(|probe| self.sample_error(metric, anchor, end, probe) <= tolerance);
            if !fits {
                keep[index] = true;
                anchor = index;
            }
        }
        for index in (0..count).filter(|&index| keep[index]) {
            out.push(self.times[index], self.at(index), self.protected[index]);
        }
        out
    }
}

#[derive(Clone)]
struct BoundBone {
    joint_index: u32,
    joint_name: String,
    bind_translation: Vec3,
    /// A joint with no joint above it: the glTF cooker turned its bind pose to face the engine's forward (converted PMX
    /// models face glTF +Z), so its motion takes the same turn.
    is_root_joint: bool,
}

/// Morph targets and the share each takes of the morph's weight.
type TargetWeights = Vec<(u32, f32)>;

#[derive(Default)]
struct ModelBinding {
    /// By CP932 name, truncated to the field of the VMD record.
    bones_by_name: HashMap<Name, BoundBone>,
    ik_bones_by_name: HashMap<Name, BoundBone>,
    morphs_by_name: HashMap<Name, TargetWeights>,
    morph_target_count: u32,
}

fn hex_to_bytes(hex: &str) -> Name {
    let nibble = |digit: u8| (digit as char).to_digit(16).map(|value| value as u8);
    let bytes: Option<Name> = hex
        .as_bytes()
        .as_chunks::<2>()
        .0
        .iter()
        .map(|pair| Some((nibble(pair[0])? << 4) | nibble(pair[1])?))
        .collect();
    bytes.unwrap_or_default()
}

fn bytes_to_hex(bytes: &[u8]) -> String {
    bytes
        .iter()
        .fold(String::new(), |text, byte| text + &format!("{byte:02x}"))
}

fn truncated(name: &Name, length: usize) -> Name {
    name[..name.len().min(length)].to_vec()
}

#[derive(Default)]
struct GltfNode {
    name: String,
    translation: Option<Vec3>,
    children: Vec<u32>,
}

#[derive(Default)]
struct RigBone {
    node: Option<i64>,
    name_sjis: String,
}

#[derive(Default)]
struct RigMorph {
    name_sjis: String,
    target: Option<u32>,
    target_weights: TargetWeights,
}

/// The glTF parts that `bind_model` needs; other keys are ignored. Malformed entries fail the cook with the entry
/// named.
#[derive(Default)]
struct BindModelSource {
    nodes: Vec<GltfNode>,
    skin_joints: Vec<Vec<u32>>,
    mesh_weights: Vec<Vec<f32>>,
    has_rig: bool,
    bones: Vec<RigBone>,
    morphs: Vec<RigMorph>,
}

fn read_rig_morph(item: &mut JsonObjectReader) -> RigMorph {
    let mut out = RigMorph::default();
    item.read("name_sjis", &mut out.name_sjis);
    out.target = item.read_optional("target");
    let mut wrong_key = None;
    item.read_object("target_weights", |weights| {
        for target in weights.keys() {
            // Unlike Rust's own parser the file format knows no plus sign.
            let Some(index) = target
                .parse::<u32>()
                .ok()
                .filter(|_| !target.starts_with('+'))
            else {
                wrong_key = Some(target);
                return;
            };
            let mut weight = 0.0;
            weights.read(target, &mut weight);
            out.target_weights.push((index, weight));
        }
    });
    if let Some(key) = wrong_key {
        item.fail(
            "target_weights",
            format_args!("key \"{key}\" is not a target index"),
        );
    }
    out
}

fn read_bind_model_source(gltf: &Json) -> Result<BindModelSource> {
    let mut out = BindModelSource::default();
    let mut root = JsonObjectReader::allowing_unknown(gltf, "model");
    root.read_array("nodes", |node| {
        let mut parsed = GltfNode::default();
        node.read("name", &mut parsed.name);
        parsed.translation = node.read_optional("translation");
        node.read("children", &mut parsed.children);
        out.nodes.push(parsed);
    });
    root.read_array("skins", |skin| {
        let mut joints = Vec::new();
        skin.read("joints", &mut joints);
        out.skin_joints.push(joints);
    });
    root.read_array("meshes", |mesh| {
        let mut weights = Vec::new();
        mesh.read("weights", &mut weights);
        out.mesh_weights.push(weights);
    });
    root.read_object("extras", |extras| {
        extras.read_object("mmd", |mmd| {
            out.has_rig = mmd.has("bones");
            mmd.read_array("bones", |bone| {
                let mut parsed = RigBone {
                    node: bone.read_optional("node"),
                    ..RigBone::default()
                };
                bone.read("name_sjis", &mut parsed.name_sjis);
                out.bones.push(parsed);
            });
            mmd.read_array("morphs", |morph| out.morphs.push(read_rig_morph(morph)));
        });
    });
    root.finish()?;
    if !out.has_rig {
        bail!(
            "model has no extras.mmd rig table (convert it with scripts/content/convert_pmx_to_gltf.py)"
        );
    }
    Ok(out)
}

fn to_usizes(indices: &[u32]) -> Vec<usize> {
    indices.iter().map(|&index| index as usize).collect()
}

fn bind_bones(
    source: &BindModelSource,
    nodes: &NodeTree,
    order: &JointOrder,
    binding: &mut ModelBinding,
) {
    for bone in &source.bones {
        let name = hex_to_bytes(&bone.name_sjis);
        let Some(node) = bone
            .node
            .and_then(|node| usize::try_from(node).ok())
            .filter(|_| !name.is_empty())
        else {
            continue;
        };
        let Some(&joint_index) = order.joint_of_node.get(&node) else {
            continue;
        };
        let parent = usize::try_from(nodes.parents[node]).ok();
        let bound = BoundBone {
            joint_index,
            joint_name: source.nodes[node].name.clone(),
            bind_translation: source.nodes[node].translation.unwrap_or_default(),
            is_root_joint: parent.is_none_or(|parent| !order.joint_of_node.contains_key(&parent)),
        };
        binding
            .bones_by_name
            .entry(truncated(&name, VMD_BONE_NAME_BYTES))
            .or_insert_with(|| bound.clone());
        binding
            .ik_bones_by_name
            .entry(truncated(&name, VMD_IK_NAME_BYTES))
            .or_insert(bound);
    }
}

fn bind_morphs(source: &BindModelSource, binding: &mut ModelBinding) {
    binding.morph_target_count = source
        .mesh_weights
        .first()
        .map_or(0, |weights| weights.len() as u32);
    for morph in &source.morphs {
        let name = hex_to_bytes(&morph.name_sjis);
        if name.is_empty() {
            continue;
        }
        let mut targets = morph.target.map_or_else(
            || morph.target_weights.clone(),
            |target| vec![(target, 1.0)],
        );
        targets.retain(|&(target, _)| target < binding.morph_target_count);
        if !targets.is_empty() {
            binding
                .morphs_by_name
                .entry(truncated(&name, VMD_BONE_NAME_BYTES))
                .or_insert(targets);
        }
    }
}

fn bind_model(gltf_json: &[u8]) -> Result<ModelBinding> {
    let Some(gltf) = Json::parse(gltf_json).ok().filter(Json::is_object) else {
        bail!("model is not valid glTF JSON");
    };
    let source = read_bind_model_source(&gltf)?;
    let children: Vec<Vec<usize>> = source
        .nodes
        .iter()
        .map(|node| to_usizes(&node.children))
        .collect();
    let nodes = skeleton::build_node_tree(&children).context("model")?;
    let in_model = |error: Error| Error::new(error.code, format!("model {}", error.message));
    let skin_joints: Vec<Vec<usize>> = source
        .skin_joints
        .iter()
        .map(|joints| to_usizes(joints))
        .collect();
    let bone_nodes = vrm::extract_vrm_metadata(&gltf)
        .map_err(in_model)?
        .bone_nodes;
    let order = skeleton::build_joint_order(&nodes, &skin_joints, &bone_nodes).map_err(in_model)?;
    let mut binding = ModelBinding::default();
    bind_bones(&source, &nodes, &order, &mut binding);
    bind_morphs(&source, &mut binding);
    Ok(binding)
}

fn add_channel(
    clip: &mut AnimationClip,
    track: &BakedTrack,
    property: TargetProperty,
    interpolation: Interpolation,
    joint_index: u32,
    target_name: &str,
) {
    let mut channel = AnimationChannelRecord {
        target_joint_index: joint_index,
        target_property: property,
        interpolation,
        sample_count: track.len() as u32,
        first_time_index: clip.keyframe_times.len() as u32,
        first_value_index: clip.keyframe_values.len() as u32,
        value_arity: track.stride as u16,
        ..AnimationChannelRecord::default()
    };
    if !target_name.is_empty() {
        channel.channel_flags |= channel_flag::HAS_TARGET_NAME;
        let names = &mut clip.channel_target_names;
        let index = names
            .iter()
            .position(|known| known == target_name)
            .unwrap_or(names.len());
        if index == names.len() {
            names.push(target_name.to_owned());
        }
        channel.target_name_index = index as u16;
    }
    clip.keyframe_times.extend_from_slice(&track.times);
    clip.keyframe_values.extend_from_slice(&track.values);
    clip.channels.push(channel);
}

fn tick_times(last_frame: u32, rate_hz: f32) -> Vec<f32> {
    let duration = f64::from(last_frame) / f64::from(VMD_FRAMES_PER_SECOND);
    let ticks = ((duration * f64::from(rate_hz)) - 1e-6).ceil() as u64;
    let mut times = Vec::with_capacity(ticks as usize + 1);
    for tick in 0..=ticks {
        times.push(min(duration, tick as f64 / f64::from(rate_hz)) as f32);
    }
    times
}

#[derive(Clone)]
pub struct VmdCookOptions {
    pub key: String,
    /// Cooked key prefix of the target model. Morph channels target its mesh 0, the converter's single mesh.
    pub model_prefix: String,
    pub sample_rate_hz: f32,
    pub translation_tolerance: f32,
    pub rotation_tolerance: f32,
    pub weight_tolerance: f32,
    pub force: bool,
}

impl Default for VmdCookOptions {
    fn default() -> Self {
        Self {
            key: String::new(),
            model_prefix: String::new(),
            sample_rate_hz: 60.0,
            translation_tolerance: 1e-4,
            rotation_tolerance: 1e-4,
            weight_tolerance: 1e-3,
            force: false,
        }
    }
}

#[derive(Default)]
pub struct VmdCookStats {
    pub bone_channels: u32,
    pub morph_targets: u32,
    pub camera_keys: u32,
    pub light_keys: u32,
    pub ik_channels: u32,
    pub unmatched_bones: Vec<String>,
    pub unmatched_morphs: Vec<String>,
    pub baked_samples: u64,
    pub kept_samples: u64,
}

struct Baker<'a> {
    motion: &'a Motion,
    binding: &'a ModelBinding,
    times: Vec<f32>,
    options: &'a VmdCookOptions,
    clip: AnimationClip,
    stats: VmdCookStats,
}

fn mix(from: f32, to: f32, amount: f32) -> f32 {
    from + ((to - from) * amount)
}

impl Baker<'_> {
    fn bake_bones(&mut self) {
        for (name, raw_keys) in keys_by_name(&self.motion.bones, |key| &key.name) {
            let Some(bone) = self.binding.bones_by_name.get(&name) else {
                self.stats.unmatched_bones.push(bytes_to_hex(&name));
                continue;
            };
            let keys = sorted_unique_keys(&raw_keys);
            let moves = keys.iter().any(|key| key.position != [0.0; 3]);

            let mut translation = BakedTrack::new(3);
            let mut rotation = BakedTrack::new(4);
            for &time in &self.times {
                let (previous, next, alpha) = find_segment(&keys, time * VMD_FRAMES_PER_SECOND);
                let offset = std::array::from_fn(|axis| {
                    mix(
                        previous.position[axis],
                        next.position[axis],
                        bone_curve(&next.curves, axis, alpha),
                    )
                });
                let turn = slerp_shortest(
                    Quat::from_array(previous.rotation_xyzw),
                    Quat::from_array(next.rotation_xyzw),
                    bone_curve(&next.curves, 3, alpha),
                );
                let mut local = bone.bind_translation + axes::mmd_position_to_gltf(offset);
                let mut local_turn = axes::mmd_rotation_to_gltf(turn);
                if bone.is_root_joint {
                    local = turn_to_engine_forward(local);
                    local_turn = turn_rotation_to_engine_forward(local_turn);
                }
                translation.push(time, &local.to_array(), false);
                rotation.push(time, &local_turn.to_array(), false);
            }
            self.stats.baked_samples += self.times.len() as u64 * if moves { 2 } else { 1 };
            let tolerance = self.options.translation_tolerance;
            let translation =
                moves.then(|| translation.reduced(SampleMetric::MaxAbsolute, tolerance));
            let rotation =
                rotation.reduced(SampleMetric::QuatAngle, self.options.rotation_tolerance);
            for (track, property) in [
                (translation.as_ref(), TargetProperty::Translation),
                (Some(&rotation), TargetProperty::Rotation),
            ] {
                if let Some(track) = track {
                    self.stats.kept_samples += track.len() as u64;
                    let (index, name) = (bone.joint_index, &bone.joint_name);
                    add_channel(
                        &mut self.clip,
                        track,
                        property,
                        Interpolation::Linear,
                        index,
                        name,
                    );
                }
            }
            self.stats.bone_channels += 1;
        }
    }

    fn bake_morphs(&mut self, mesh_target: &str) {
        let mut bound = Vec::new();
        for (name, raw_keys) in keys_by_name(&self.motion.morphs, |key| &key.name) {
            match self.binding.morphs_by_name.get(&name) {
                None => self.stats.unmatched_morphs.push(bytes_to_hex(&name)),
                Some(targets) => bound.push((targets, sorted_unique_keys(&raw_keys))),
            }
        }
        let target_count = self.binding.morph_target_count;
        if bound.is_empty() || target_count == 0 {
            return;
        }
        let mut weights = BakedTrack::new(target_count as usize);
        let mut sample = vec![0.0; target_count as usize];
        for &time in &self.times {
            sample.fill(0.0);
            for (targets, keys) in &bound {
                // Morph keys interpolate linearly in MMD.
                let (previous, next, alpha) = find_segment(keys, time * VMD_FRAMES_PER_SECOND);
                let weight = mix(previous.weight, next.weight, alpha);
                for &(target, scale) in *targets {
                    sample[target as usize] += weight * scale;
                }
            }
            weights.push(time, &sample, false);
        }
        let reduced = weights.reduced(SampleMetric::MaxAbsolute, self.options.weight_tolerance);
        self.stats.baked_samples += self.times.len() as u64;
        self.stats.kept_samples += reduced.len() as u64;
        self.stats.morph_targets = target_count;
        let property = TargetProperty::MorphWeights;
        add_channel(
            &mut self.clip,
            &reduced,
            property,
            Interpolation::Linear,
            0,
            mesh_target,
        );
    }

    fn bake_camera(&mut self) {
        if self.motion.cameras.is_empty() {
            return;
        }
        let keys = sorted_unique_keys(&self.motion.cameras.iter().collect::<Vec<_>>());
        self.stats.camera_keys = keys.len() as u32;
        let key_values = |key: &CameraKey| {
            camera_values(key.target, key.rotation, key.distance, key.fov_deg as f32)
        };
        // The key after each cut, and its time.
        let mut cuts = Vec::new();
        for (index, pair) in keys.windows(2).enumerate() {
            if pair[1].frame == pair[0].frame + 1 {
                cuts.push((index + 1, pair[1].frame as f32 / VMD_FRAMES_PER_SECOND));
            }
        }

        let mut track = BakedTrack::new(CAMERA_ORBIT_ARITY.into());
        let mut next_cut = cuts.iter().peekable();
        for &time in &self.times {
            let (previous, next, alpha) = find_segment(&keys, time * VMD_FRAMES_PER_SECOND);
            if let Some(&(after, cut_time)) =
                next_cut.next_if(|(_, cut_time)| time >= cut_time - CUT_TIME_EPSILON)
            {
                track.push(cut_time, &key_values(keys[after - 1]), true);
                track.push(cut_time, &key_values(keys[after]), true);
                if (time - cut_time).abs() <= CUT_TIME_EPSILON {
                    continue;
                }
            }
            if next.frame == previous.frame + 1 {
                track.push(time, &key_values(previous), false); // Inside a cut segment the old view holds.
                continue;
            }
            let target = std::array::from_fn(|axis| {
                mix(
                    previous.target[axis],
                    next.target[axis],
                    camera_curve(&next.curves, axis, alpha),
                )
            });
            let turn = camera_curve(&next.curves, 3, alpha);
            let rotation =
                std::array::from_fn(|axis| mix(previous.rotation[axis], next.rotation[axis], turn));
            let distance = mix(
                previous.distance,
                next.distance,
                camera_curve(&next.curves, 4, alpha),
            );
            let fov = mix(
                previous.fov_deg as f32,
                next.fov_deg as f32,
                camera_curve(&next.curves, 5, alpha),
            );
            track.push(time, &camera_values(target, rotation, distance, fov), false);
        }
        let reduced = track.reduced(
            SampleMetric::MaxAbsolute,
            self.options.translation_tolerance,
        );
        self.stats.baked_samples += track.len() as u64;
        self.stats.kept_samples += reduced.len() as u64;
        let property = TargetProperty::CameraOrbit;
        add_channel(
            &mut self.clip,
            &reduced,
            property,
            Interpolation::Linear,
            0,
            "camera",
        );
        self.clip.cut_times = cuts.into_iter().map(|(_, time)| time).collect();
    }

    fn bake_lights(&mut self) {
        if self.motion.lights.is_empty() {
            return;
        }
        let keys = sorted_unique_keys(&self.motion.lights.iter().collect::<Vec<_>>());
        self.stats.light_keys = keys.len() as u32;
        // MMD light keys interpolate linearly: the keys go in as they are.
        let mut color = BakedTrack::new(3);
        let mut rotation = BakedTrack::new(4);
        let mut previous = Quat::IDENTITY;
        for key in keys {
            let time = key.frame as f32 / VMD_FRAMES_PER_SECOND;
            color.push(time, &key.color, false);
            let mut turn = axes::mmd_light_travel_to_rotation(key.direction);
            if turn.dot(previous) < 0.0 {
                turn = -turn;
            }
            previous = turn;
            rotation.push(time, &[turn.w, turn.x, turn.y, turn.z], false);
        }
        for (track, field) in [
            (color, "DirectionalLight.Color"),
            (rotation, "Transform.Rotation"),
        ] {
            let property = TargetProperty::EntityField;
            add_channel(
                &mut self.clip,
                &track,
                property,
                Interpolation::Linear,
                0,
                field,
            );
        }
    }

    fn bake_ik(&mut self) {
        for (name, raw_keys) in keys_by_name(&self.motion.iks, |key| &key.name) {
            let Some(bone) = self.binding.ik_bones_by_name.get(&name) else {
                self.stats.unmatched_bones.push(bytes_to_hex(&name));
                continue;
            };
            let mut track = BakedTrack::new(1);
            for key in sorted_unique_keys(&raw_keys) {
                let enabled = if key.enabled { 1.0 } else { 0.0 };
                track.push(key.frame as f32 / VMD_FRAMES_PER_SECOND, &[enabled], false);
            }
            let property = TargetProperty::IkEnabled;
            let (index, name) = (bone.joint_index, &bone.joint_name);
            add_channel(
                &mut self.clip,
                &track,
                property,
                Interpolation::Step,
                index,
                name,
            );
            self.stats.ik_channels += 1;
        }
    }
}

fn camera_values(
    target: [f32; 3],
    rotation: [f32; 3],
    distance: f32,
    fov_deg: f32,
) -> [f32; CAMERA_ORBIT_ARITY as usize] {
    let orbit = axes::mmd_camera_to_engine(target, rotation, distance);
    let ([x, y, z], [pitch, yaw, roll]) = (orbit.target_m, orbit.orbit_angles_rad);
    [x, y, z, pitch, yaw, roll, orbit.distance_m, fov_deg]
}

pub fn bake_vmd_motion(
    vmd: &[u8],
    model_gltf_json: &[u8],
    options: &VmdCookOptions,
) -> Result<(AnimationClip, VmdCookStats)> {
    let motion = parse_vmd(vmd)?;
    let binding = bind_model(model_gltf_json)?;
    if !(options.sample_rate_hz >= 1.0 && options.sample_rate_hz <= 1000.0) {
        bail!("sample rate must be 1..1000 Hz");
    }
    let frames = (motion.bones.iter().map(Key::frame))
        .chain(motion.morphs.iter().map(Key::frame))
        .chain(motion.cameras.iter().map(Key::frame))
        .chain(motion.lights.iter().map(Key::frame))
        .chain(motion.iks.iter().map(Key::frame));
    let last_frame = frames.max().unwrap_or(0);
    if last_frame > MOST_FRAMES {
        bail!(
            "the motion has a key at frame {last_frame}; it can last {MOST_FRAMES} frames, a day"
        );
    }
    let clip = AnimationClip {
        clip_name: "vmd".to_owned(),
        duration_sec: last_frame as f32 / VMD_FRAMES_PER_SECOND,
        ..AnimationClip::default()
    };
    let times = tick_times(last_frame, options.sample_rate_hz);
    let mut baker = Baker {
        motion: &motion,
        binding: &binding,
        times,
        options,
        clip,
        stats: VmdCookStats::default(),
    };
    let model = if options.model_prefix.is_empty() {
        "model"
    } else {
        &options.model_prefix
    };
    baker.bake_bones();
    baker.bake_morphs(&files::cooked_mesh_key(model, 0));
    baker.bake_camera();
    baker.bake_lights();
    baker.bake_ik();
    if baker.clip.channel_target_names.len() >= 0xFFFF {
        return Err(Error::new(
            plana_core::error::ErrorCode::Unsupported,
            "too many channel targets",
        ));
    }
    Ok((baker.clip, baker.stats))
}

pub struct VmdCookSummary {
    pub key: String,
    pub duration_sec: f32,
    pub cut_times: Vec<f32>,
    pub stats: VmdCookStats,
    pub file: CookedFile,
}

pub fn cook_vmd_file(
    vmd: &Path,
    model: &Path,
    output: &Path,
    options: &VmdCookOptions,
) -> Result<VmdCookSummary> {
    for key in [&options.key, &options.model_prefix] {
        if !key.is_empty() {
            check_asset_key(key)?;
        }
    }
    let vmd_bytes = read_file(vmd).context("cannot open motion")?;
    let model_bytes = read_file(model).context("cannot open model")?;
    let resolved = VmdCookOptions {
        model_prefix: files::resolve_model_prefix(&options.model_prefix, model),
        ..options.clone()
    };
    let (mut clip, stats) =
        bake_vmd_motion(&vmd_bytes, &model_bytes, &resolved).context(path_text(vmd))?;
    clip.clip_name = path_text(Path::new(vmd.file_stem().unwrap_or_default()));

    let rate = format!("{:.6}", resolved.sample_rate_hz);
    let source = [
        &vmd_bytes,
        &model_bytes,
        resolved.model_prefix.as_bytes(),
        rate.as_bytes(),
    ]
    .concat();
    let cooked = cook_animation_data(&clip, format::content_hash(&source))?;
    let key = if options.key.is_empty() {
        format!("engine://motions/{}", files::file_name_text(vmd))
    } else {
        options.key.clone()
    };
    let file =
        files::write_cooked_asset(output, &key, AssetKind::Animation, &cooked, options.force)?;
    Ok(VmdCookSummary {
        key,
        duration_sec: clip.duration_sec,
        cut_times: clip.cut_times,
        stats,
        file,
    })
}
