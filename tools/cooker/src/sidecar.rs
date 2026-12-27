//! `<source file>.cook.json`: what the cook of a model or an image needs that the file cannot say.

use std::collections::BTreeMap;

use crate::face_shade::FaceShadeLandmarks;
use crate::format::{MaterialRecord, TextureSlot};
use crate::texture::TextureSemantic;
use plana_asset::humanoid::BoneId;
use plana_asset::material_rule::{apply_material_rule, is_material_rule_field};
use plana_core::error::{Result, ResultContext};
use plana_core::json::Json;
use plana_core::reader::JsonObjectReader;
use plana_core::reflect::NamedEnum;

pub struct SidecarTexture {
    pub slot: TextureSlot,
    pub semantic: TextureSemantic,
    pub has_mipmaps: bool,
}

/// The textures a sidecar can give a material, because glTF has no slot for them.
pub const SIDECAR_TEXTURES: [SidecarTexture; 5] = [
    SidecarTexture {
        slot: TextureSlot::Ramp,
        semantic: TextureSemantic::BaseColorSrgb,
        has_mipmaps: false,
    },
    SidecarTexture {
        slot: TextureSlot::FaceSdf,
        semantic: TextureSemantic::LinearData,
        has_mipmaps: false,
    },
    SidecarTexture {
        slot: TextureSlot::MatCap,
        semantic: TextureSemantic::BaseColorSrgb,
        has_mipmaps: false,
    },
    SidecarTexture {
        slot: TextureSlot::DetailNormal,
        semantic: TextureSemantic::NormalMapLinear,
        has_mipmaps: true,
    },
    SidecarTexture {
        slot: TextureSlot::ToonControl,
        semantic: TextureSemantic::LinearData,
        has_mipmaps: true,
    },
];

#[derive(Clone)]
pub struct MaterialRule {
    pub name: Option<String>,
    pub pattern: String,
    /// Image files beside the model, only for the slots of `SIDECAR_TEXTURES`.
    pub texture_files: BTreeMap<TextureSlot, String>,
    /// Draws the face shadow map instead of reading one.
    pub face_shade: Option<FaceShadeLandmarks>,
    /// Draws the control map of hair with this many locks around the head instead of reading one.
    pub hair_shade_locks: Option<u32>,
    pub look_fields: Json,
}

impl MaterialRule {
    /// Whether the material has the rule's name, or contains its pattern when it has no name ("*" fits all).
    pub fn fits(&self, material_name: &str) -> bool {
        match &self.name {
            Some(name) => name.eq_ignore_ascii_case(material_name),
            None => {
                self.pattern == "*"
                    || material_name
                        .to_ascii_lowercase()
                        .contains(&self.pattern.to_ascii_lowercase())
            }
        }
    }
}

/// The model's own joint for a standard bone; an empty name leaves the bone out.
#[derive(Clone, Debug)]
pub struct BoneOverride {
    pub bone: BoneId,
    pub joint_name: String,
}

#[derive(Clone, Default)]
pub struct CookSidecar {
    pub outline_normals: bool,
    pub materials: Vec<MaterialRule>,
    pub humanoid_bones: Vec<BoneOverride>,
}

fn read_rule(reader: &mut JsonObjectReader) -> MaterialRule {
    let mut rule = MaterialRule {
        name: reader.read_optional("Name"),
        pattern: "*".to_owned(),
        texture_files: BTreeMap::new(),
        face_shade: None,
        hair_shade_locks: reader.read_optional("HairShadeLocks"),
        look_fields: Json::object(),
    };
    reader.read("Match", &mut rule.pattern);
    if rule.name.is_some() && reader.has("Match") {
        reader.fail("Match", "cannot be used together with name");
    }
    for texture in &SIDECAR_TEXTURES {
        let mut file = String::new();
        reader.read(texture.slot.name(), &mut file);
        if !file.is_empty() {
            rule.texture_files.insert(texture.slot, file);
        }
    }
    reader.read_object("FaceShade", |heights| {
        let face = rule.face_shade.insert(FaceShadeLandmarks::default());
        heights.read("EyeHeightM", &mut face.eye_height_m);
        heights.read("NoseTipHeightM", &mut face.nose_tip_height_m);
        heights.read("MouthHeightM", &mut face.mouth_height_m);
        heights.read("ChinHeightM", &mut face.chin_height_m);
    });
    if rule.face_shade.is_some() && rule.texture_files.contains_key(&TextureSlot::FaceSdf) {
        reader.fail("FaceShade", "cannot be used together with FaceSdf");
    }
    let reads_control_map = rule.texture_files.contains_key(&TextureSlot::ToonControl);
    if rule.hair_shade_locks.is_some() && reads_control_map {
        reader.fail("HairShadeLocks", "cannot be used together with ToonControl");
    }
    for key in reader.keys().filter(|key| is_material_rule_field(key)) {
        if let Some(value) = reader.find(key) {
            rule.look_fields.set(key, value.clone());
        }
    }
    rule
}

fn read_humanoid_bones(reader: &mut JsonObjectReader, out: &mut Vec<BoneOverride>) {
    for key in reader.keys() {
        let Some(bone) = BoneId::parse(key) else {
            reader.fail(
                key,
                "is not a humanoid bone name (VRM 1.0, such as leftUpperArm)",
            );
            return;
        };
        let mut joint_name = String::new();
        reader.read(key, &mut joint_name);
        if out.iter().any(|other| other.bone == bone) {
            reader.fail(key, "names a bone given twice");
        }
        if !joint_name.is_empty() && out.iter().any(|other| other.joint_name == joint_name) {
            reader.fail(key, "uses the joint of another bone");
        }
        out.push(BoneOverride { bone, joint_name });
    }
}

pub fn parse_cook_sidecar(text: &[u8]) -> Result<CookSidecar> {
    let root = Json::parse(text).context("not valid JSON")?;
    let mut reader = JsonObjectReader::new(&root, "cook sidecar");
    let mut parsed = CookSidecar::default();
    reader.read("OutlineNormals", &mut parsed.outline_normals);
    // Table sizes convert_pmx_to_gltf.py writes for people; the cooker reads the rig from the glTF itself.
    reader.skip("Mmd");
    reader.read_array("Materials", |rule| parsed.materials.push(read_rule(rule)));
    reader.read_object("HumanoidBones", |bones| {
        read_humanoid_bones(bones, &mut parsed.humanoid_bones);
    });
    let rule_paths: Vec<_> = (0..parsed.materials.len())
        .map(|index| reader.element_path("Materials", index))
        .collect();
    reader.finish()?;
    for (rule, path) in parsed.materials.iter().zip(rule_paths) {
        apply_material_rule(&rule.look_fields, &MaterialRecord::default(), &path)?;
    }
    Ok(parsed)
}

/// The sidecar of an image of its own.
#[derive(Clone, Copy, Debug, Default)]
pub struct ImageCookSidecar {
    pub unrelated_channels: bool,
}

pub fn parse_image_cook_sidecar(text: &[u8]) -> Result<ImageCookSidecar> {
    let root = Json::parse(text).context("not valid JSON")?;
    let mut reader = JsonObjectReader::new(&root, "image cook sidecar");
    let mut parsed = ImageCookSidecar::default();
    reader.read("UnrelatedChannels", &mut parsed.unrelated_channels);
    reader.finish()?;
    Ok(parsed)
}
