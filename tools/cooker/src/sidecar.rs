//! `<source file>.cook.json`: what the cook of a model or an image needs that the file cannot say.

use std::collections::BTreeMap;

use crate::format::{MaterialRecord, TextureSlot};
use crate::texture::TextureSemantic;
use plana_asset::cloth_folds::Fabric;
use plana_asset::fracture::FractureMaterial;
use plana_asset::humanoid::BoneId;
use plana_asset::material_rule::{apply_material_rule, is_material_rule_field};
use plana_core::error::{Result, ResultContext};
use plana_core::json::Json;
use plana_core::reader::{JsonObjectReader, read_object};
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
    pub look_fields: Json,
    /// Gives the garment folds that follow the pose.
    pub fabric: Option<Fabric>,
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

/// Lets the model break into pieces.
#[derive(Clone, Copy, Debug)]
pub struct FractureRule {
    pub material: FractureMaterial,
    /// For a hollow model, such as a barrel, that does not show its inside. None = solid.
    pub wall_thickness_m: Option<f32>,
}

#[derive(Clone, Default)]
pub struct CookSidecar {
    pub outline_normals: bool,
    pub materials: Vec<MaterialRule>,
    pub humanoid_bones: Vec<BoneOverride>,
    pub fracture: Option<FractureRule>,
}

fn read_rule(rule: &JsonObjectReader) -> Result<MaterialRule> {
    let name = rule.get_nullable("name")?;
    let pattern = rule.get_or("match", "*".to_owned())?;
    if name.is_some() && rule.has("match") {
        return Err(rule.error("match", "cannot be used together with name"));
    }
    let mut texture_files = BTreeMap::new();
    for texture in &SIDECAR_TEXTURES {
        let file: Option<String> = rule.get(texture.slot.name())?;
        if let Some(file) = file.filter(|file| !file.is_empty()) {
            texture_files.insert(texture.slot, file);
        }
    }
    let mut look_fields = Json::object();
    for key in rule.keys().filter(|key| is_material_rule_field(key)) {
        if let Some(value) = rule.find(key) {
            look_fields.set(key, value.clone());
        }
    }
    Ok(MaterialRule {
        name,
        pattern,
        texture_files,
        look_fields,
        fabric: rule.get("fabric")?,
    })
}

fn read_fracture(fracture: &JsonObjectReader) -> Result<FractureRule> {
    let wall_thickness_m: Option<f32> = fracture.get("wall_thickness_m")?;
    if wall_thickness_m.is_some_and(|wall| wall <= 0.0) {
        return Err(fracture.error("wall_thickness_m", "must be more than 0"));
    }
    Ok(FractureRule {
        material: fracture.required("material")?,
        wall_thickness_m,
    })
}

fn read_humanoid_bones(bones: &JsonObjectReader) -> Result<Vec<BoneOverride>> {
    let mut overrides: Vec<BoneOverride> = Vec::new();
    for key in bones.keys() {
        let Some(bone) = BoneId::parse(key) else {
            return Err(bones.error(
                key,
                "is not a humanoid bone name (VRM 1.0, such as leftUpperArm)",
            ));
        };
        let joint_name: String = bones.required(key)?;
        if overrides.iter().any(|other| other.bone == bone) {
            return Err(bones.error(key, "names a bone given twice"));
        }
        if !joint_name.is_empty() && overrides.iter().any(|other| other.joint_name == joint_name) {
            return Err(bones.error(key, "uses the joint of another bone"));
        }
        overrides.push(BoneOverride { bone, joint_name });
    }
    Ok(overrides)
}

pub fn parse_cook_sidecar(text: &[u8]) -> Result<CookSidecar> {
    const NAME: &str = "cook sidecar";
    let root = Json::parse(text).context("not valid JSON")?;
    let parsed = read_object(&root, NAME, |sidecar| {
        let outline_normals = sidecar.get_or_default("outline_normals")?;
        // Table sizes convert_pmx_to_gltf.py writes for people; the cooker reads the rig from the glTF itself.
        sidecar.skip("mmd");
        Ok(CookSidecar {
            outline_normals,
            materials: sidecar.array("materials", read_rule)?,
            humanoid_bones: sidecar
                .object("humanoid_bones", read_humanoid_bones)?
                .unwrap_or_default(),
            fracture: sidecar.object("fracture", read_fracture)?,
        })
    })?;
    for (index, rule) in parsed.materials.iter().enumerate() {
        let path = format!("{NAME}.materials[{index}]");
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
    read_object(&root, "image cook sidecar", |sidecar| {
        Ok(ImageCookSidecar {
            unrelated_channels: sidecar.get_or_default("unrelated_channels")?,
        })
    })
}
