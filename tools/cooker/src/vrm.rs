//! What VRM files say beyond glTF: humanoid bones, expressions and MToon materials; and the avatar made from it.

use std::collections::BTreeMap;

use crate::format::AlphaMode;
use crate::humanoid::{
    Avatar, BONE_COUNT, BoneId, BoneMapping, Expression, ExpressionPreset, MorphBind,
    lower_letters_and_digits,
};
use crate::sidecar::BoneOverride;
use plana_asset::skeleton::{Joint, Skeleton};
use plana_core::bail;
use plana_core::bytes::read_pod;
use plana_core::error::{Result, ResultContext};
use plana_core::json::Json;
use plana_core::math::{FloatExt, Mat4, Vec3, extract_rotation};
use plana_core::reader::{JsonObjectReader, read_object_allowing_unknown};
use plana_core::srgb;

#[derive(Clone, Debug)]
pub struct MaterialHint {
    pub is_mtoon: bool,
    pub alpha_mode: Option<AlphaMode>,
    pub alpha_cutoff: f32,
    pub double_sided: Option<bool>,
    pub shading_shift: f32,
    pub shade_color: Option<Vec3>,
    pub shade_multiply_texture: Option<usize>,
}

impl Default for MaterialHint {
    fn default() -> Self {
        Self {
            is_mtoon: false,
            alpha_mode: None,
            alpha_cutoff: 0.5,
            double_sided: None,
            shading_shift: 0.0,
            shade_color: None,
            shade_multiply_texture: None,
        }
    }
}

/// What a file names as the holder of a morph target.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum MorphOwner {
    /// VRM 1.0
    Node(usize),
    /// VRM 0.x
    Mesh(usize),
}

#[derive(Clone, Debug)]
pub struct RawMorphBind {
    pub owner: MorphOwner,
    pub morph_target: usize,
    pub weight_scale: f32,
}

#[derive(Clone, Debug, Default)]
pub struct RawExpression {
    pub preset: Option<ExpressionPreset>,
    pub custom_name: String,
    pub is_binary: bool,
    pub morph_binds: Vec<RawMorphBind>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum VrmVersion {
    /// 0.x
    V0,
    /// 1.0
    V1,
}

/// The glTF node of each bone that the file names.
pub type BoneNodes = [Option<usize>; BONE_COUNT];

pub struct VrmMetadata {
    /// `None` for a file without VRM's extension.
    pub version: Option<VrmVersion>,
    pub bone_nodes: BoneNodes,
    pub material_hints: Vec<MaterialHint>,
    pub mesh_morph_names: Vec<Vec<String>>,
    pub mesh_default_morph_weights: Vec<Vec<f32>>,
    pub expressions: Vec<RawExpression>,
}

impl Default for VrmMetadata {
    fn default() -> Self {
        Self {
            version: None,
            bone_nodes: [None; BONE_COUNT],
            material_hints: Vec::new(),
            mesh_morph_names: Vec::new(),
            mesh_default_morph_weights: Vec::new(),
            expressions: Vec::new(),
        }
    }
}

/// What the extension `VRMC_vrm` or `VRM` says.
struct VrmExtension {
    version: VrmVersion,
    bone_nodes: BoneNodes,
    expressions: Vec<RawExpression>,
    /// By glTF material, where they replace the hint from the material itself.
    material_hints: Vec<Option<MaterialHint>>,
}

/// Returns the JSON of a .gltf, or the JSON chunk of a .glb.
pub fn extract_raw_gltf_json(gltf_or_glb: &[u8]) -> Result<Json> {
    const JSON_CHUNK_OFFSET: usize = 20;
    if gltf_or_glb.is_empty() {
        bail!("the glTF file is empty");
    }
    let header: Option<[u32; 5]> = read_pod(gltf_or_glb, 0);
    let text = match header {
        Some([0x4654_6C67, 2, _, json_bytes, 0x4E4F_534A]) => {
            let rest = &gltf_or_glb[JSON_CHUNK_OFFSET..];
            let Some(json) = rest.get(..json_bytes as usize) else {
                bail!("the GLB JSON chunk runs past the end of the file");
            };
            json
        }
        _ => gltf_or_glb,
    };
    let parsed = Json::parse(text).context("the glTF JSON does not parse")?;
    if !parsed.is_object() {
        bail!("the glTF JSON is not an object");
    }
    Ok(parsed)
}

/// The index of a node, mesh or texture. Some exporters write -1 for none.
pub(crate) fn read_index(reader: &JsonObjectReader, key: &str) -> Result<Option<usize>> {
    let index: Option<i32> = reader.get(key)?;
    Ok(index.and_then(|index| usize::try_from(index).ok()))
}

fn read_target_names(reader: &JsonObjectReader) -> Result<Vec<String>> {
    let names = reader.object("extras", |extras| extras.get_or_default("targetNames"))?;
    Ok(names.unwrap_or_default())
}

/// The names and default weights of a mesh's morph targets.
fn read_mesh_morphs(mesh: &JsonObjectReader) -> Result<(Vec<String>, Vec<f32>)> {
    let mut names = read_target_names(mesh)?;
    let primitives = mesh.array("primitives", |primitive| {
        let targets = primitive.find("targets");
        let count = targets.map_or(0, |targets| targets.elements().len());
        Ok((count, read_target_names(primitive)?))
    })?;
    let mut target_count = 0;
    for (count, primitive_names) in primitives {
        target_count = target_count.max(count);
        if names.is_empty() {
            names = primitive_names;
        }
    }
    target_count = target_count.max(names.len());
    for index in names.len()..target_count {
        names.push(format!("morph_{index}"));
    }
    let mut weights: Option<Vec<f32>> = mesh.get_nullable("weights")?;
    if let Some(weights) = &mut weights {
        weights.resize(target_count, 0.0);
    }
    Ok((names, weights.unwrap_or_default()))
}

/// glTF `materials[].extensions.VRMC_materials_mtoon` (VRM 1.0).
fn read_vrm1_material_hint(material: &JsonObjectReader) -> Result<MaterialHint> {
    let hint = material.object("extensions", |extensions| {
        extensions.object("VRMC_materials_mtoon", |mtoon| {
            Ok(MaterialHint {
                is_mtoon: true,
                shading_shift: mtoon.get_or_default("shadingShiftFactor")?,
                shade_color: mtoon.get_nullable("shadeColorFactor")?,
                shade_multiply_texture: mtoon
                    .object("shadeMultiplyTexture", |texture| {
                        read_index(texture, "index")
                    })?
                    .flatten(),
                ..MaterialHint::default()
            })
        })
    })?;
    Ok(hint.flatten().unwrap_or_default())
}

/// `None` for a bind that names no node or no morph target.
fn read_vrm1_morph_bind(bind: &JsonObjectReader) -> Result<Option<RawMorphBind>> {
    let node = read_index(bind, "node")?;
    let morph_target = read_index(bind, "index")?;
    let weight_scale = bind.get_or("weight", 1.0)?;
    Ok(node
        .zip(morph_target)
        .map(|(node, morph_target)| RawMorphBind {
            owner: MorphOwner::Node(node),
            morph_target,
            weight_scale,
        }))
}

fn read_vrm1_expressions(group: &JsonObjectReader, is_custom: bool) -> Result<Vec<RawExpression>> {
    let mut expressions = Vec::new();
    for name in group.keys() {
        let read = group.object(name, |expression| {
            let is_binary = expression.get_or_default("isBinary")?;
            let binds = expression.array("morphTargetBinds", read_vrm1_morph_bind)?;
            Ok(RawExpression {
                preset: ExpressionPreset::parse(name).filter(|_| !is_custom),
                custom_name: name.clone(),
                is_binary,
                morph_binds: binds.into_iter().flatten().collect(),
            })
        })?;
        expressions.extend(read.filter(|read| {
            !read.morph_binds.is_empty() || read.preset == Some(ExpressionPreset::Neutral)
        }));
    }
    Ok(expressions)
}

fn read_vrm1_bones(bones: &JsonObjectReader) -> Result<BoneNodes> {
    let mut nodes = [None; BONE_COUNT];
    for key in bones.keys() {
        if let Some(bone) = BoneId::parse(key) {
            nodes[bone as usize] = bones
                .object(key, |bone| read_index(bone, "node"))?
                .flatten();
        }
    }
    Ok(nodes)
}

/// `extensions.VRMC_vrm` (VRM 1.0): humanoid bone nodes and expressions.
fn read_vrm1(vrm: &JsonObjectReader) -> Result<VrmExtension> {
    let bone_nodes = vrm.object("humanoid", |humanoid| {
        humanoid.object("humanBones", read_vrm1_bones)
    })?;
    let expressions = vrm.object("expressions", |groups| {
        let preset = groups.object("preset", |group| read_vrm1_expressions(group, false))?;
        let custom = groups.object("custom", |group| read_vrm1_expressions(group, true))?;
        Ok(preset.into_iter().chain(custom).flatten().collect())
    })?;
    Ok(VrmExtension {
        version: VrmVersion::V1,
        bone_nodes: bone_nodes.flatten().unwrap_or([None; BONE_COUNT]),
        expressions: expressions.unwrap_or_default(),
        material_hints: Vec::new(),
    })
}

/// `None` for a bind that names no mesh or no morph target.
fn read_vrm0_morph_bind(bind: &JsonObjectReader) -> Result<Option<RawMorphBind>> {
    // VRM 0.x stores the weight as a 0..100 percentage.
    const PERCENT: f32 = 0.01;
    let mesh = read_index(bind, "mesh")?;
    let morph_target = read_index(bind, "index")?;
    let weight_percent = bind.get_or("weight", 100.0_f32)?;
    Ok(mesh
        .zip(morph_target)
        .map(|(mesh, morph_target)| RawMorphBind {
            owner: MorphOwner::Mesh(mesh),
            morph_target,
            weight_scale: weight_percent * PERCENT,
        }))
}

fn read_vrm0_blend_shape_group(group: &JsonObjectReader) -> Result<RawExpression> {
    let preset_name: String = group.get_or_default("presetName")?;
    let custom_name = group.get_or("name", preset_name.clone())?;
    let is_binary = group.get_or_default("isBinary")?;
    let binds = group.array("binds", read_vrm0_morph_bind)?;
    Ok(RawExpression {
        preset: ExpressionPreset::parse(&preset_name)
            .or_else(|| ExpressionPreset::parse(&custom_name)),
        custom_name,
        is_binary,
        morph_binds: binds.into_iter().flatten().collect(),
    })
}

/// VRM 0.x stores where the step from shade to light begins, so a lower shift is lit more; the engine reads the VRM
/// 1.0 meaning, where a higher shift is lit more. Same formula as `UniVRM`'s `MToon10Migrator`.
fn to_vrm1_shading_shift(shade_shift: f32, shade_toony: f32) -> f32 {
    let fully_lit = 1.0_f32.lerp(shade_shift, shade_toony);
    (-(fully_lit + shade_shift) * 0.5).clamp(-1.0, 1.0)
}

/// `extensions.VRM.materialProperties[]` (VRM 0.x MToon); `None` for an entry whose shader is another.
fn read_vrm0_material(material: &JsonObjectReader) -> Result<Option<MaterialHint>> {
    let shader: String = material.get_or_default("shader")?;
    if !shader.contains("MToon") {
        return Ok(None);
    }
    let mut hint = MaterialHint {
        is_mtoon: true,
        ..MaterialHint::default()
    };
    let (mut shade_shift, mut shade_toony) = (0.0, 0.9);
    material.object("floatProperties", |float| {
        shade_shift = float.get_or("_ShadeShift", shade_shift)?;
        shade_toony = float.get_or("_ShadeToony", shade_toony)?;
        match float.get::<f32>("_BlendMode")?.map(|mode| mode as i32) {
            Some(1) => {
                hint.alpha_mode = Some(AlphaMode::Mask);
                hint.alpha_cutoff = float.get_or("_Cutoff", hint.alpha_cutoff)?;
            }
            Some(2 | 3) => hint.alpha_mode = Some(AlphaMode::Blend),
            _ => {}
        }
        let cull_mode = float.get::<f32>("_CullMode")?.map(|mode| mode as i32);
        hint.double_sided = cull_mode.filter(|&mode| mode >= 0).map(|mode| mode == 0);
        Ok(())
    })?;
    hint.shading_shift = to_vrm1_shading_shift(shade_shift, shade_toony);
    material.object("vectorProperties", |vector| {
        let shade: Vec<f32> = vector.get_or_default("_ShadeColor")?;
        // VRM 0.x MToon colors are authored in sRGB (gamma) space.
        let to_linear = |value: f32| srgb::to_linear(value.clamp(0.0, 1.0));
        if let [r, g, b, ..] = shade[..] {
            hint.shade_color = Some(Vec3::new(to_linear(r), to_linear(g), to_linear(b)));
        }
        Ok(())
    })?;
    material.object("textureProperties", |texture| {
        hint.shade_multiply_texture = read_index(texture, "_ShadeTexture")?;
        Ok(())
    })?;
    Ok(Some(hint))
}

fn read_vrm0_bones(humanoid: &JsonObjectReader) -> Result<BoneNodes> {
    let named = humanoid.array("humanBones", |entry| {
        let bone: String = entry.get_or_default("bone")?;
        Ok((BoneId::parse_vrm0(&bone), read_index(entry, "node")?))
    })?;
    let mut nodes = [None; BONE_COUNT];
    for (bone, node) in named {
        if let (Some(bone), Some(node)) = (bone, node) {
            nodes[bone as usize] = Some(node);
        }
    }
    Ok(nodes)
}

/// `extensions.VRM` (VRM 0.x): humanoid bone nodes, blend shape groups and `MToon` material properties.
fn read_vrm0(vrm: &JsonObjectReader) -> Result<VrmExtension> {
    let bone_nodes = vrm.object("humanoid", read_vrm0_bones)?;
    let groups = vrm.object("blendShapeMaster", |master| {
        master.array("blendShapeGroups", read_vrm0_blend_shape_group)
    })?;
    let mut expressions = groups.unwrap_or_default();
    expressions.retain(|expression| !expression.morph_binds.is_empty());
    Ok(VrmExtension {
        version: VrmVersion::V0,
        bone_nodes: bone_nodes.unwrap_or([None; BONE_COUNT]),
        expressions,
        material_hints: vrm.array("materialProperties", read_vrm0_material)?,
    })
}

pub fn extract_vrm_metadata(gltf_json: &Json) -> Result<VrmMetadata> {
    // glTF and its VRM extensions carry many keys the cooker does not use.
    read_object_allowing_unknown(gltf_json, "", |gltf| {
        let morphs = gltf.array("meshes", read_mesh_morphs)?;
        let (mesh_morph_names, mesh_default_morph_weights) = morphs.into_iter().unzip();
        let mut meta = VrmMetadata {
            mesh_morph_names,
            mesh_default_morph_weights,
            material_hints: gltf.array("materials", read_vrm1_material_hint)?,
            ..VrmMetadata::default()
        };
        let extension = gltf.object("extensions", |extensions| {
            if extensions.has("VRMC_vrm") {
                extensions.object("VRMC_vrm", read_vrm1)
            } else {
                extensions.object("VRM", read_vrm0)
            }
        })?;
        if let Some(vrm) = extension.flatten() {
            meta.version = Some(vrm.version);
            meta.bone_nodes = vrm.bone_nodes;
            meta.expressions = vrm.expressions;
            for (hint, of_vrm) in meta.material_hints.iter_mut().zip(vrm.material_hints) {
                if let Some(of_vrm) = of_vrm {
                    *hint = of_vrm;
                }
            }
        }
        Ok(meta)
    })
}

fn apply_bone_overrides(
    overrides: &[BoneOverride],
    skeleton: &Skeleton,
    bind_model: &[Mat4],
    avatar: &mut Avatar,
) -> Result<()> {
    for wanted in overrides {
        avatar.bones[wanted.bone as usize] = BoneMapping::default();
        if wanted.joint_name.is_empty() {
            continue;
        }
        let Some(joint) = skeleton.find_joint(&wanted.joint_name) else {
            bail!(
                "humanoid_bones.{} names '{}', which is not a bone of the model",
                wanted.bone.vrm_name(),
                wanted.joint_name
            );
        };
        for other in &mut avatar.bones {
            if other.joint_index == Some(joint) {
                *other = BoneMapping::default();
            }
        }
        let slot = &mut avatar.bones[wanted.bone as usize];
        slot.joint_index = Some(joint);
        slot.joint_name.clone_from(&wanted.joint_name);
        slot.bind_model_rotation = extract_rotation(&bind_model[joint as usize]);
    }
    if !overrides.is_empty() {
        for slot in &mut avatar.bones {
            slot.t_pose_model_rotation = slot.bind_model_rotation;
        }
    }
    Ok(())
}

/// Whether the model already faces the engine's forward, as VRM 0.x and some Mixamo exports do: its left arm or leg
/// lies on -X. Every other glTF model faces +Z and is turned.
pub fn humanoid_faces_negative_z(
    meta: &VrmMetadata,
    overrides: &[BoneOverride],
    node_names: &[String],
    node_global_bind: &[Mat4],
) -> bool {
    const CLEARLY_APART_M: f32 = 0.02;
    match meta.version {
        Some(VrmVersion::V0) => return true,
        Some(VrmVersion::V1) => return false,
        None => {}
    }
    if node_names.len() != node_global_bind.len() || node_names.is_empty() {
        return false;
    }
    let joints = node_names
        .iter()
        .map(|name| Joint {
            name: name.clone(),
            ..Joint::default()
        })
        .collect();
    let probe = Skeleton {
        joints,
        ..Skeleton::default()
    };
    let mut avatar = Avatar::from_joint_names(&probe);
    if apply_bone_overrides(overrides, &probe, node_global_bind, &mut avatar).is_err() {
        return false; // build_avatar reports the wrong name.
    }
    // How far the left bone is on +X of the right one: positive for a model that faces +Z.
    let left_to_right_x = |left: BoneId, right: BoneId| {
        let place_x = |bone| {
            let node = avatar.joint_index(bone)?;
            Some(node_global_bind[node as usize].w_axis.x)
        };
        place_x(left)
            .zip(place_x(right))
            .map_or(0.0, |(left, right)| left - right)
    };
    let arms = left_to_right_x(BoneId::LeftUpperArm, BoneId::RightUpperArm);
    if arms.abs() > CLEARLY_APART_M {
        return arms < 0.0;
    }
    left_to_right_x(BoneId::LeftUpperLeg, BoneId::RightUpperLeg) < -CLEARLY_APART_M
}

/// A mesh without triangles has no path.
#[derive(Clone, Default)]
pub struct CookedGltfMesh {
    pub logical_path: Option<String>,
    pub morph_names: Vec<String>,
}

impl CookedGltfMesh {
    pub fn path_text(&self) -> &str {
        self.logical_path.as_deref().unwrap_or_default()
    }
}

fn map_explicit_bones(
    meta: &VrmMetadata,
    skeleton: &Skeleton,
    node_to_joint: &BTreeMap<usize, u32>,
    bind_model: &[Mat4],
    avatar: &mut Avatar,
) {
    if meta.bone_nodes.iter().all(Option::is_none) {
        return;
    }
    for (slot, &node) in avatar.bones.iter_mut().zip(&meta.bone_nodes) {
        let joint = node.and_then(|node| node_to_joint.get(&node));
        *slot = match joint {
            Some(&joint) if (joint as usize) < skeleton.joints.len() => {
                BoneMapping::to_joint(skeleton, bind_model, joint as usize)
            }
            _ => BoneMapping::default(),
        };
    }
}

fn find_bound_mesh(bind: &RawMorphBind, node_to_mesh: &[Option<usize>]) -> Option<usize> {
    match bind.owner {
        MorphOwner::Mesh(mesh) => Some(mesh),
        MorphOwner::Node(node) => *node_to_mesh.get(node)?,
    }
}

fn cook_morph_bind(
    raw: &RawMorphBind,
    meshes: &[CookedGltfMesh],
    node_to_mesh: &[Option<usize>],
) -> Option<MorphBind> {
    let mesh = meshes.get(find_bound_mesh(raw, node_to_mesh)?)?;
    let mesh_path = mesh.logical_path.clone()?;
    let morph_name = if mesh.morph_names.is_empty() {
        String::new()
    } else {
        mesh.morph_names.get(raw.morph_target)?.clone()
    };
    Some(MorphBind {
        mesh_path,
        morph_name,
        morph_index: Some(raw.morph_target as u32),
        weight_scale: raw.weight_scale,
    })
}

fn bind_vrm_expressions(
    meta: &VrmMetadata,
    meshes: &[CookedGltfMesh],
    node_to_mesh: &[Option<usize>],
    avatar: &mut Avatar,
) {
    for raw in &meta.expressions {
        let binds = raw
            .morph_binds
            .iter()
            .filter_map(|bind| cook_morph_bind(bind, meshes, node_to_mesh));
        let expression = Expression {
            preset: raw.preset,
            custom_name: raw.custom_name.clone(),
            is_binary: raw.is_binary,
            morph_binds: binds.collect(),
        };
        if !expression.morph_binds.is_empty()
            || expression.preset == Some(ExpressionPreset::Neutral)
        {
            avatar.expressions.push(expression);
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Side {
    Left,
    Right,
}

/// The side in "eyeBlinkLeft" and "Eye_Blink_L".
fn side_of_morph(morph_name: &str) -> Option<Side> {
    let name = morph_name.to_ascii_lowercase();
    let words: Vec<&str> = name
        .split(|letter: char| !letter.is_ascii_alphanumeric())
        .collect();
    let has = |whole: &str, short: &str| name.contains(whole) || words.contains(&short);
    if has("left", "l") {
        Some(Side::Left)
    } else {
        has("right", "r").then_some(Side::Right)
    }
}

/// 0 for a morph of the whole face, more for one of a part of it, such as `Fcl_EYE_Joy` beside `Fcl_ALL_Joy`.
fn partness_of_morph(morph_name: &str) -> u32 {
    let name = lower_letters_and_digits(morph_name);
    let regions = ["brow", "brw", "eye", "mouth", "mth", "cheek"];
    let is_of_region = regions.iter().any(|region| name.contains(region));
    let is_of_side = side_of_morph(morph_name).is_some();
    u32::from(is_of_region) + 2 * u32::from(is_of_side)
}

/// Reads the morph names of common exporters without case and separators: whole names first, then words in them.
fn match_common_morph_name(morph_name: &str) -> Option<ExpressionPreset> {
    use ExpressionPreset as P;
    const WHOLE_NAMES: [(P, &[&str]); 7] = [
        (P::BlinkLeft, &["blinkl", "winkleft"]),
        (P::BlinkRight, &["blinkr", "winkright"]),
        (P::Aa, &["jawopen", "vrcva", "visemeaa", "mouthopen"]),
        (P::Ih, &["vrcvih", "visemeih"]),
        (P::Ou, &["vrcvou", "visemeou"]),
        (P::Ee, &["vrcvee", "visemeee"]),
        (P::Oh, &["vrcvoh", "visemeoh"]),
    ];
    const WORDS: [(P, &[&str]); 4] = [
        (P::Happy, &["smile", "happy", "joy"]),
        (P::Angry, &["angry", "browdown"]),
        (P::Sad, &["sad", "frown", "sorrow"]),
        (P::Surprised, &["surprise", "wide"]),
    ];
    let name = lower_letters_and_digits(morph_name);
    if let Some(direct) = P::parse(&name) {
        return Some(direct);
    }
    if let Some((preset, _)) = WHOLE_NAMES
        .iter()
        .find(|(_, names)| names.contains(&name.as_str()))
    {
        return Some(*preset);
    }
    if name.contains("blink") {
        return Some(match side_of_morph(morph_name) {
            None => P::Blink,
            Some(Side::Left) => P::BlinkLeft,
            Some(Side::Right) => P::BlinkRight,
        });
    }
    WORDS
        .iter()
        .find(|(_, words)| words.iter().any(|word| name.contains(word)))
        .map(|(preset, _)| *preset)
}

fn bind_expressions_by_morph_name(meshes: &[CookedGltfMesh], avatar: &mut Avatar) {
    for mesh in meshes {
        let Some(mesh_path) = &mesh.logical_path else {
            continue;
        };
        let names = mesh.morph_names.iter().enumerate();
        let found: Vec<_> = names
            .filter_map(|(morph, name)| Some((morph, name, match_common_morph_name(name)?)))
            .collect();
        for &(morph, morph_name, preset) in &found {
            // A morph of the whole face moves what those of its parts move.
            let partness = partness_of_morph(morph_name);
            let has_a_wider_one = found
                .iter()
                .any(|&(_, other, of)| of == preset && partness_of_morph(other) < partness);
            if has_a_wider_one {
                continue;
            }
            let bind = MorphBind {
                mesh_path: mesh_path.clone(),
                morph_name: morph_name.clone(),
                morph_index: Some(morph as u32),
                weight_scale: 1.0,
            };
            match avatar
                .expressions
                .iter_mut()
                .find(|expression| expression.preset == Some(preset))
            {
                Some(expression) => expression.morph_binds.push(bind),
                None => avatar.expressions.push(Expression {
                    preset: Some(preset),
                    custom_name: preset.vrm_name().to_owned(),
                    is_binary: false,
                    morph_binds: vec![bind],
                }),
            }
        }
    }
    if avatar.expression(ExpressionPreset::Blink).is_none() {
        let sides = [ExpressionPreset::BlinkLeft, ExpressionPreset::BlinkRight];
        let of_sides = sides.iter().filter_map(|&side| avatar.expression(side));
        let morph_binds: Vec<_> = of_sides
            .flat_map(|expression| expression.morph_binds.clone())
            .collect();
        if !morph_binds.is_empty() {
            avatar.expressions.push(Expression {
                preset: Some(ExpressionPreset::Blink),
                custom_name: "blink".to_owned(),
                is_binary: false,
                morph_binds,
            });
        }
    }
}

pub struct AvatarInput<'a> {
    pub skeleton: &'a Skeleton,
    pub meta: &'a VrmMetadata,
    pub node_to_joint: &'a BTreeMap<usize, u32>,
    pub meshes: &'a [CookedGltfMesh],
    pub node_to_mesh: &'a [Option<usize>],
    pub turned_to_engine_forward: bool,
    pub bone_overrides: &'a [BoneOverride],
}

/// Bones come from the overrides, else the VRM humanoid, else joint names. Fails when an override names no joint.
pub fn build_avatar(input: &AvatarInput) -> Result<Avatar> {
    let AvatarInput { skeleton, meta, .. } = *input;
    let mut avatar = Avatar::from_joint_names(skeleton);
    avatar.turned_to_engine_forward = input.turned_to_engine_forward;
    let bind_model = skeleton.bind_model_matrices();
    map_explicit_bones(
        meta,
        skeleton,
        input.node_to_joint,
        &bind_model,
        &mut avatar,
    );
    apply_bone_overrides(input.bone_overrides, skeleton, &bind_model, &mut avatar)?;
    avatar.measure_heights(&bind_model);
    // The bind pose of a VRM model is a T-pose.
    if meta.version.is_none() {
        avatar.calibrate_t_pose(&bind_model);
    }
    avatar.sockets.clear();
    avatar.add_default_sockets();
    if meta.expressions.is_empty() {
        bind_expressions_by_morph_name(input.meshes, &mut avatar);
    } else {
        bind_vrm_expressions(meta, input.meshes, input.node_to_mesh, &mut avatar);
    }
    Ok(avatar)
}
