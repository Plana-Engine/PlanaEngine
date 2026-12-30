//! What the engine asks the cooker for: one mesh in place of many things that are seen from far away.

use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Mat4, Vec2, Vec4};
use plana_core::reader::{JsonObjectReader, read_object};
use plana_core::uuid::Uuid;

use crate::format::{SCHEMA_VERSION, content_hash};

/// Another number for another way to merge: nothing that was merged before counts then.
const WAY_TO_MERGE: u32 = 3;

/// A mesh where one thing stands.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct FarPart {
    /// In `FarMeshDescription::meshes`.
    pub mesh: u32,
    /// In `FarMeshDescription::materials`, in place of the mesh's own.
    pub material: Option<u32>,
    pub tint: Vec4,
    pub uv_scale: Vec2,
    pub to_far_mesh: Mat4,
}

#[derive(Clone, Debug, Default, PartialEq)]
pub struct FarMeshDescription {
    /// How far its surface may lie from where it really is.
    pub allowed_error_m: f32,
    /// The keys of cooked meshes, or the paths of builtin ones.
    pub meshes: Vec<String>,
    /// Paths; empty for the plain material of a builtin mesh.
    pub materials: Vec<String>,
    pub parts: Vec<FarPart>,
}

impl FarPart {
    fn numbers(&self) -> [f32; 22] {
        let mut numbers = [0.0; 22];
        numbers[..4].copy_from_slice(&self.tint.to_array());
        numbers[4..6].copy_from_slice(&self.uv_scale.to_array());
        numbers[6..].copy_from_slice(&self.to_far_mesh.to_cols_array());
        numbers
    }
    fn from_numbers(mesh: u32, material: Option<u32>, numbers: &[f32; 22]) -> Self {
        let [r, g, b, a, u, v, columns @ ..] = numbers;
        Self {
            mesh,
            material,
            tint: Vec4::new(*r, *g, *b, *a),
            uv_scale: Vec2::new(*u, *v),
            to_far_mesh: Mat4::from_cols_array(columns),
        }
    }
}

impl FarMeshDescription {
    /// The same for the same mesh. `file_of` names what a mesh is made of now.
    pub fn hash(&self, file_of: impl Fn(&str) -> String) -> Uuid {
        let mut bytes = Vec::with_capacity(self.parts.len() * 96);
        let mut add = |number: u32| bytes.extend_from_slice(&number.to_le_bytes());
        for number in [WAY_TO_MERGE, SCHEMA_VERSION, self.allowed_error_m.to_bits()] {
            add(number);
        }
        for part in &self.parts {
            add(part.mesh);
            add(part.material.map_or(0, |material| material + 1));
            for number in part.numbers() {
                add(number.to_bits());
            }
        }
        let files = self.meshes.iter().map(|mesh| file_of(mesh));
        for name in files.chain(self.materials.iter().cloned()) {
            bytes.extend_from_slice(name.as_bytes());
            bytes.push(0);
        }
        content_hash(&bytes)
    }

    fn to_json(&self) -> Json {
        let mut parts = Json::array();
        for part in &self.parts {
            let mut packed = Json::from(vec![Json::from(part.mesh), Json::from(part.material)]);
            for number in part.numbers() {
                packed.push(number);
            }
            parts.push(packed);
        }
        json_object! {
            "allowed_error_m": self.allowed_error_m,
            "meshes": self.meshes.clone(),
            "materials": self.materials.clone(),
            "parts": parts,
        }
    }

    fn read(reader: &JsonObjectReader) -> Result<Self> {
        let meshes: Vec<String> = reader.required("meshes")?;
        let materials: Vec<String> = reader.required("materials")?;
        reader.skip("parts");
        let wrong = || reader.error("parts", "each is [mesh, material, 22 numbers]");
        let parts = reader.find("parts").map_or(&[][..], Json::elements);
        let read_part = |part: &Json| {
            let [mesh, material, numbers @ ..] = part.elements() else {
                return None;
            };
            let numbers: Option<Vec<f32>> = numbers.iter().map(Json::as_f32).collect();
            let material = match material {
                none if none.is_null() => None,
                material => Some(material.as_u32()?),
            };
            let part = FarPart::from_numbers(
                mesh.as_u32()?,
                material,
                numbers?.as_slice().try_into().ok()?,
            );
            let is_known = (part.mesh as usize) < meshes.len()
                && material.is_none_or(|it| (it as usize) < materials.len());
            is_known.then_some(part)
        };
        let parts: Option<Vec<_>> = parts.iter().map(read_part).collect();
        Ok(Self {
            allowed_error_m: reader.required("allowed_error_m")?,
            parts: parts.ok_or_else(wrong)?,
            meshes,
            materials,
        })
    }
}

/// The file that one run of the cooker reads.
#[derive(Clone, Debug, Default, PartialEq)]
pub struct FarMeshOrder {
    /// The keys of all merged meshes of the level start with this.
    pub key_start: String,
    /// Those that stay in the manifest: the ones of an earlier state of the level leave it.
    pub all_keys: Vec<String>,
    /// Where the cooked meshes that the wanted ones are made of lie on the disk.
    pub cooked_files: Vec<(String, String)>,
    pub wanted: Vec<(String, FarMeshDescription)>,
}

impl FarMeshOrder {
    pub fn to_json(&self) -> Json {
        let mut files = Json::object();
        for (key, file) in &self.cooked_files {
            files.set(key, file.as_str());
        }
        let mut wanted = Json::object();
        for (key, description) in &self.wanted {
            wanted.set(key, description.to_json());
        }
        json_object! {
            "key_start": self.key_start.as_str(),
            "all_keys": self.all_keys.clone(),
            "cooked_files": files,
            "wanted": wanted,
        }
    }

    pub fn parse(root: &Json) -> Result<Self> {
        read_object(root, "far meshes", |order| {
            let cooked_files = order.object("cooked_files", |files| {
                let read = |key: &String| Ok((key.clone(), files.required(key)?));
                files.keys().map(read).collect::<Result<Vec<_>>>()
            })?;
            let wanted = order.object("wanted", |wanted| {
                let read = |key: &String| {
                    let description = wanted.object(key, FarMeshDescription::read)?;
                    Ok((key.clone(), description.unwrap_or_default()))
                };
                wanted.keys().map(read).collect::<Result<Vec<_>>>()
            })?;
            Ok(Self {
                key_start: order.required("key_start")?,
                all_keys: order.required("all_keys")?,
                cooked_files: cooked_files.unwrap_or_default(),
                wanted: wanted.unwrap_or_default(),
            })
        })
    }
}
