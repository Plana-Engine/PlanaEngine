//! What VRM files say beyond glTF: humanoid bones, expressions and MToon materials; and the avatar made from it.

use std::collections::BTreeMap;

use crate::format::AlphaMode;
use crate::humanoid::{
    Avatar, BONE_COUNT, BoneId, BoneMapping, Expression, ExpressionPreset, MorphBind,
    lower_letters_and_digits,
};
use crate::sidecar::BoneOverride;
use crate::skeleton::{Joint, Skeleton};
use plana_core::bail;
use plana_core::error::{Result, ResultContext};
use plana_core::json::Json;
use plana_core::math::{Mat4, Vec3, extract_rotation};
use plana_core::reader::JsonObjectReader;

#[derive(Clone, Debug)]
pub struct MaterialHint {
    pub is_mtoon: bool,
    pub alpha_mode: Option<AlphaMode>,
    pub alpha_cutoff: f32,
    pub double_sided: Option<bool>,
    pub shading_shift: f32,
    pub shading_toony: f32,
    pub shade_color: Option<Vec3>,
    pub shade_multiply_texture: i32,
}

impl Default for MaterialHint {
    fn default() -> Self {
        Self {
            is_mtoon: false,
            alpha_mode: None,
            alpha_cutoff: 0.5,
            double_sided: None,
            shading_shift: 0.0,
            shading_toony: 0.0,
            shade_color: None,
            shade_multiply_texture: -1,
        }
    }
}

impl MaterialHint {
    pub fn shade_luminance(&self) -> f32 {
        self.shade_color.map_or(0.0, |color| {
            0.2126 * color.x + 0.7152 * color.y + 0.0722 * color.z
        })
    }
}

#[derive(Clone, Debug)]
struct RawMorphBind {
    node: i32,
    mesh: i32,
    morph_target: i32,
    weight_scale: f32,
}

impl Default for RawMorphBind {
    fn default() -> Self {
        Self {
            node: -1,
            mesh: -1,
            morph_target: -1,
            weight_scale: 1.0,
        }
    }
}

#[derive(Clone, Debug, Default)]
struct RawExpression {
    preset: Option<ExpressionPreset>,
    custom_name: String,
    is_binary: bool,
    morph_binds: Vec<RawMorphBind>,
}

pub struct VrmMetadata {
    pub is_vrm0: bool,
    pub is_vrm1: bool,
    /// The glTF node of each bone; -1 when the file names none.
    pub bone_nodes: [i32; BONE_COUNT],
    pub material_hints: Vec<MaterialHint>,
    pub mesh_morph_names: Vec<Vec<String>>,
    pub mesh_default_morph_weights: Vec<Vec<f32>>,
    expressions: Vec<RawExpression>,
}

impl Default for VrmMetadata {
    fn default() -> Self {
        Self {
            is_vrm0: false,
            is_vrm1: false,
            bone_nodes: [-1; BONE_COUNT],
            material_hints: Vec::new(),
            mesh_morph_names: Vec::new(),
            mesh_default_morph_weights: Vec::new(),
            expressions: Vec::new(),
        }
    }
}

/// Returns the JSON of a .gltf, or the JSON chunk of a .glb.
pub fn extract_raw_gltf_json(gltf_or_glb: &[u8]) -> Result<Json> {
    const JSON_CHUNK_OFFSET: usize = 20;
    if gltf_or_glb.is_empty() {
        bail!("the glTF file is empty");
    }
    let header: Option<[u32; 5]> = crate::format::read_pod(gltf_or_glb, 0);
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

fn read_target_names(reader: &mut JsonObjectReader, names: &mut Vec<String>) {
    reader.read_object("extras", |extras| extras.read("targetNames", names));
}

/// The names and default weights of a mesh's morph targets.
fn read_mesh_morphs(reader: &mut JsonObjectReader) -> (Vec<String>, Vec<f32>) {
    let mut target_count = 0;
    let mut names: Vec<String> = Vec::new();
    read_target_names(reader, &mut names);
    let mut primitives: Vec<(usize, Vec<String>)> = Vec::new();
    reader.read_array("primitives", |primitive| {
        let count = primitive
            .find("targets")
            .map_or(0, |targets| targets.elements().len());
        let mut names = Vec::new();
        read_target_names(primitive, &mut names);
        primitives.push((count, names));
    });
    let weights: Option<Vec<f32>> = reader.read_optional("weights");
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
    let weights = weights.map_or(Vec::new(), |mut weights| {
        weights.resize(target_count, 0.0);
        weights
    });
    (names, weights)
}

/// glTF `materials[].extensions.VRMC_materials_mtoon` (VRM 1.0).
fn read_vrm1_material_hint(reader: &mut JsonObjectReader) -> MaterialHint {
    let mut out = MaterialHint::default();
    reader.read_object("extensions", |extensions| {
        extensions.read_object("VRMC_materials_mtoon", |mtoon| {
            out.is_mtoon = true;
            out.shading_toony = 0.9;
            mtoon.read("shadingShiftFactor", &mut out.shading_shift);
            mtoon.read("shadingToonyFactor", &mut out.shading_toony);
            out.shade_color = mtoon.read_optional("shadeColorFactor");
            mtoon.read_object("shadeMultiplyTexture", |texture| {
                texture.read("index", &mut out.shade_multiply_texture);
            });
        });
    });
    out
}

fn read_vrm1_expressions(
    group: &mut JsonObjectReader,
    is_custom: bool,
    expressions: &mut Vec<RawExpression>,
) {
    for name in group.keys() {
        let mut hint = RawExpression {
            preset: if is_custom {
                None
            } else {
                ExpressionPreset::parse(name)
            },
            custom_name: name.clone(),
            ..RawExpression::default()
        };
        group.read_object(name, |expression| {
            expression.read("isBinary", &mut hint.is_binary);
            expression.read_array("morphTargetBinds", |bind| {
                let mut parsed = RawMorphBind::default();
                bind.read("node", &mut parsed.node);
                bind.read("index", &mut parsed.morph_target);
                bind.read("weight", &mut parsed.weight_scale);
                if parsed.node >= 0 && parsed.morph_target >= 0 {
                    hint.morph_binds.push(parsed);
                }
            });
        });
        if !hint.morph_binds.is_empty() || hint.preset == Some(ExpressionPreset::Neutral) {
            expressions.push(hint);
        }
    }
}

/// `extensions.VRMC_vrm` (VRM 1.0): humanoid bone nodes and expressions.
fn read_vrm1(reader: &mut JsonObjectReader, meta: &mut VrmMetadata) {
    meta.is_vrm1 = true;
    reader.read_object("humanoid", |humanoid| {
        humanoid.read_object("humanBones", |bones| {
            for key in bones.keys() {
                if let Some(bone_id) = BoneId::parse(key) {
                    bones.read_object(key, |bone| {
                        bone.read("node", &mut meta.bone_nodes[bone_id as usize])
                    });
                }
            }
        });
    });
    reader.read_object("expressions", |expressions| {
        expressions.read_object("preset", |group| {
            read_vrm1_expressions(group, false, &mut meta.expressions)
        });
        expressions.read_object("custom", |group| {
            read_vrm1_expressions(group, true, &mut meta.expressions)
        });
    });
}

fn read_vrm0_blend_shape_group(reader: &mut JsonObjectReader) -> RawExpression {
    let mut out = RawExpression::default();
    let mut preset_name = String::new();
    reader.read("presetName", &mut preset_name);
    out.custom_name.clone_from(&preset_name);
    reader.read("name", &mut out.custom_name);
    out.preset =
        ExpressionPreset::parse(&preset_name).or_else(|| ExpressionPreset::parse(&out.custom_name));
    reader.read("isBinary", &mut out.is_binary);
    reader.read_array("binds", |bind| {
        // VRM 0.x stores the weight as a 0..100 percentage.
        let mut parsed = RawMorphBind {
            weight_scale: 100.0,
            ..RawMorphBind::default()
        };
        bind.read("mesh", &mut parsed.mesh);
        bind.read("index", &mut parsed.morph_target);
        bind.read("weight", &mut parsed.weight_scale);
        parsed.weight_scale *= 0.01;
        if parsed.mesh >= 0 && parsed.morph_target >= 0 {
            out.morph_binds.push(parsed);
        }
    });
    out
}

/// C++ `std::lerp`.
fn lerp(a: f32, b: f32, t: f32) -> f32 {
    if (a <= 0.0 && b >= 0.0) || (a >= 0.0 && b <= 0.0) {
        return t * b + (1.0 - t) * a;
    }
    if t == 1.0 {
        return b;
    }
    let x = a + t * (b - a);
    if (t > 1.0) == (b > a) {
        if b < x { x } else { b }
    } else if x < b {
        x
    } else {
        b
    }
}

/// VRM 0.x stores where the step from shade to light begins, so a lower shift is lit more; the engine reads the VRM
/// 1.0 meaning, where a higher shift is lit more. Same formula as `UniVRM`'s `MToon10Migrator`.
fn store_as_vrm1_shade_step(shade_shift: f32, shade_toony: f32, hint: &mut MaterialHint) {
    let fully_lit = lerp(1.0, shade_shift, shade_toony);
    hint.shading_shift = (-(fully_lit + shade_shift) * 0.5).clamp(-1.0, 1.0);
    hint.shading_toony = ((2.0 - (fully_lit - shade_shift)) * 0.5).clamp(0.0, 1.0);
}

/// `extensions.VRM.materialProperties[]` (VRM 0.x MToon); only entries whose shader names MToon change the hint.
fn read_vrm0_material(reader: &mut JsonObjectReader) -> MaterialHint {
    let mut hint = MaterialHint::default();
    let mut shader = String::new();
    reader.read("shader", &mut shader);
    if !shader.contains("MToon") {
        return hint;
    }
    hint.is_mtoon = true;
    let mut shade_shift = 0.0;
    let mut shade_toony = 0.9;
    reader.read_object("floatProperties", |float| {
        float.read("_ShadeShift", &mut shade_shift);
        float.read("_ShadeToony", &mut shade_toony);
        let mut blend_mode = -1.0_f32;
        float.read("_BlendMode", &mut blend_mode);
        match blend_mode as i32 {
            1 => {
                hint.alpha_mode = Some(AlphaMode::Mask);
                float.read("_Cutoff", &mut hint.alpha_cutoff);
            }
            2 | 3 => hint.alpha_mode = Some(AlphaMode::Blend),
            _ => {}
        }
        let mut cull_mode = -1.0_f32;
        float.read("_CullMode", &mut cull_mode);
        if cull_mode as i32 >= 0 {
            hint.double_sided = Some(cull_mode as i32 == 0);
        }
    });
    store_as_vrm1_shade_step(shade_shift, shade_toony, &mut hint);
    reader.read_object("vectorProperties", |vector| {
        let mut shade: Vec<f32> = Vec::new();
        vector.read("_ShadeColor", &mut shade);
        if shade.len() >= 3 {
            // VRM 0.x MToon colors are authored in sRGB (gamma) space.
            let to_linear = |value: f32| value.clamp(0.0, 1.0).powf(2.2);
            hint.shade_color = Some(Vec3::new(
                to_linear(shade[0]),
                to_linear(shade[1]),
                to_linear(shade[2]),
            ));
        }
    });
    reader.read_object("textureProperties", |texture| {
        texture.read("_ShadeTexture", &mut hint.shade_multiply_texture);
    });
    hint
}

/// `extensions.VRM` (VRM 0.x): humanoid bone nodes, blend shape groups and `MToon` material properties.
fn read_vrm0(reader: &mut JsonObjectReader, meta: &mut VrmMetadata) {
    meta.is_vrm0 = true;
    reader.read_object("humanoid", |humanoid| {
        humanoid.read_array("humanBones", |entry| {
            let mut bone = String::new();
            let mut node = -1;
            entry.read("bone", &mut bone);
            entry.read("node", &mut node);
            if let (Some(bone), true) = (BoneId::parse_vrm0(&bone), node >= 0) {
                meta.bone_nodes[bone as usize] = node;
            }
        });
    });
    reader.read_object("blendShapeMaster", |master| {
        master.read_array("blendShapeGroups", |group| {
            let parsed = read_vrm0_blend_shape_group(group);
            if !parsed.morph_binds.is_empty() {
                meta.expressions.push(parsed);
            }
        });
    });
    // Material properties line up with glTF materials[]; extra entries are ignored. A VRM 0.x MToon entry replaces the
    // hint read from the glTF material.
    let mut properties = Vec::new();
    reader.read_array("materialProperties", |material| {
        properties.push(read_vrm0_material(material))
    });
    for (hint, property) in meta.material_hints.iter_mut().zip(properties) {
        if property.is_mtoon {
            *hint = property;
        }
    }
}

pub fn extract_vrm_metadata(gltf_json: &Json) -> Result<VrmMetadata> {
    // glTF and its VRM extensions carry many keys the cooker does not use.
    let mut gltf = JsonObjectReader::allowing_unknown(gltf_json, "");
    let mut meta = VrmMetadata {
        is_vrm0: false,
        is_vrm1: false,
        bone_nodes: [-1; BONE_COUNT],
        material_hints: Vec::new(),
        mesh_morph_names: Vec::new(),
        mesh_default_morph_weights: Vec::new(),
        expressions: Vec::new(),
    };
    gltf.read_array("meshes", |mesh| {
        let (names, weights) = read_mesh_morphs(mesh);
        meta.mesh_morph_names.push(names);
        meta.mesh_default_morph_weights.push(weights);
    });
    gltf.read_array("materials", |material| {
        meta.material_hints.push(read_vrm1_material_hint(material))
    });
    gltf.read_object("extensions", |extensions| {
        if extensions.has("VRMC_vrm") {
            extensions.read_object("VRMC_vrm", |vrm| read_vrm1(vrm, &mut meta));
        } else {
            extensions.read_object("VRM", |vrm| read_vrm0(vrm, &mut meta));
        }
    });
    gltf.finish()?;
    Ok(meta)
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
        let joint = skeleton.find_joint(&wanted.joint_name);
        if joint < 0 {
            bail!(
                "humanoid_bones.{} names '{}', which is not a bone of the model",
                wanted.bone.vrm_name(),
                wanted.joint_name
            );
        }
        for other in &mut avatar.bones {
            if other.joint_index == joint {
                *other = BoneMapping::default();
            }
        }
        let slot = &mut avatar.bones[wanted.bone as usize];
        slot.joint_index = joint;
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
    if meta.is_vrm0 {
        return true;
    }
    if meta.is_vrm1 || node_names.len() != node_global_bind.len() || node_names.is_empty() {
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
        let (left, right) = (avatar.joint_index(left), avatar.joint_index(right));
        if left < 0 || right < 0 {
            return 0.0;
        }
        node_global_bind[left as usize].0[3].x - node_global_bind[right as usize].0[3].x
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
    pub logical_path: String,
    pub morph_names: Vec<String>,
}

fn map_explicit_bones(
    meta: &VrmMetadata,
    skeleton: &Skeleton,
    node_to_joint: &BTreeMap<usize, u32>,
    bind_model: &[Mat4],
    avatar: &mut Avatar,
) {
    if meta.bone_nodes.iter().all(|&node| node < 0) {
        return;
    }
    for (slot, &node) in avatar.bones.iter_mut().zip(&meta.bone_nodes) {
        let joint = usize::try_from(node)
            .ok()
            .and_then(|node| node_to_joint.get(&node));
        *slot = match joint {
            Some(&joint) if (joint as usize) < skeleton.joints.len() => {
                BoneMapping::to_joint(skeleton, bind_model, joint as usize)
            }
            _ => BoneMapping::default(),
        };
    }
}

fn cook_morph_bind(
    raw: &RawMorphBind,
    meshes: &[CookedGltfMesh],
    node_to_mesh: &[i32],
) -> Option<MorphBind> {
    let mut mesh_index = raw.mesh;
    if mesh_index < 0 && raw.node >= 0 && (raw.node as usize) < node_to_mesh.len() {
        mesh_index = node_to_mesh[raw.node as usize];
    }
    let mesh = meshes.get(usize::try_from(mesh_index).ok()?)?;
    let morph_target = usize::try_from(raw.morph_target).ok()?;
    if mesh.logical_path.is_empty() {
        return None;
    }
    let morph_name = if mesh.morph_names.is_empty() {
        String::new()
    } else {
        mesh.morph_names.get(morph_target)?.clone()
    };
    Some(MorphBind {
        mesh_path: mesh.logical_path.clone(),
        morph_name,
        morph_index: raw.morph_target,
        weight_scale: raw.weight_scale,
    })
}

fn bind_vrm_expressions(
    meta: &VrmMetadata,
    meshes: &[CookedGltfMesh],
    node_to_mesh: &[i32],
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

/// Reads the morph names of common exporters without case and separators: whole names first, then words in them.
fn match_common_morph_name(morph_name: &str) -> Option<ExpressionPreset> {
    use ExpressionPreset as P;
    const WHOLE_NAMES: [(P, &[&str]); 7] = [
        (P::BlinkLeft, &["eyeblinkleft", "blinkl", "winkleft"]),
        (P::BlinkRight, &["eyeblinkright", "blinkr", "winkright"]),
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
    if name.contains("blink") && !name.contains("left") && !name.contains("right") {
        return Some(P::Blink);
    }
    WORDS
        .iter()
        .find(|(_, words)| words.iter().any(|word| name.contains(word)))
        .map(|(preset, _)| *preset)
}

fn bind_expressions_by_morph_name(meshes: &[CookedGltfMesh], avatar: &mut Avatar) {
    for mesh in meshes.iter().filter(|mesh| !mesh.logical_path.is_empty()) {
        for (morph, morph_name) in mesh.morph_names.iter().enumerate() {
            let Some(preset) = match_common_morph_name(morph_name) else {
                continue;
            };
            let bind = MorphBind {
                mesh_path: mesh.logical_path.clone(),
                morph_name: morph_name.clone(),
                morph_index: morph as i32,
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
    pub node_to_mesh: &'a [i32],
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
    let bind_pose_is_t_pose = meta.is_vrm0 || meta.is_vrm1;
    if !bind_pose_is_t_pose {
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
