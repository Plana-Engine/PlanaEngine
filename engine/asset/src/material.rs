//! A material as it is loaded.

use std::ops::{Index, IndexMut};

use crate::format::{AssetKind, Container, MaterialRecord, TextureSlot, chunk};
use crate::metadata::read_metadata;
use plana_core::error::Result;
use plana_core::reflect::NamedEnum;
use plana_core::uuid::Uuid;

pub const MAX_MATERIAL_LAYERS: usize = 4;

/// The texture of each slot.
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct TexturePaths([Option<String>; TextureSlot::ALL.len()]);

impl TexturePaths {
    /// The slots that have a texture.
    pub fn iter(&self) -> impl Iterator<Item = (TextureSlot, &str)> {
        let slots = TextureSlot::ALL.iter().map(|&(_, slot)| slot);
        slots
            .zip(&self.0)
            .filter_map(|(slot, path)| Some((slot, path.as_deref()?)))
    }
}

impl Index<TextureSlot> for TexturePaths {
    type Output = Option<String>;
    fn index(&self, slot: TextureSlot) -> &Option<String> {
        &self.0[slot as usize]
    }
}

impl IndexMut<TextureSlot> for TexturePaths {
    fn index_mut(&mut self, slot: TextureSlot) -> &mut Option<String> {
        &mut self.0[slot as usize]
    }
}

#[derive(Clone, Debug, Default)]
pub struct Material {
    pub logical_path: String,
    pub source_name: String,
    /// `None` for one that was not read from a cooked file.
    pub content_hash: Option<Uuid>,
    pub record: MaterialRecord,
    pub textures: TexturePaths,
    pub custom_shader: Option<String>,
    /// The folds of the garment, for `cloth_folds::ClothFolds`.
    pub cloth_folds: Option<String>,
    /// Whole materials that the custom shader mixes. Only the material of a terrain has them.
    pub layer_materials: [String; MAX_MATERIAL_LAYERS],
}

impl Material {
    pub fn read(logical_path: &str, bytes: &[u8]) -> Result<Self> {
        let container = Container::open(bytes, &[AssetKind::Material])?;
        let mut material = Self {
            logical_path: logical_path.to_owned(),
            content_hash: Some(container.content_hash()),
            record: container.record(chunk::MATERIAL_HEADER)?,
            ..Self::default()
        };
        if let Some(meta) = container
            .chunk(chunk::JSON_METADATA)
            .filter(|bytes| !bytes.is_empty())
        {
            read_metadata(meta, |meta| {
                let given = |path: &String| !path.is_empty();
                material.source_name = meta.get_or_default("source_name")?;
                meta.object("textures", |textures| {
                    for &(name, slot) in TextureSlot::ALL {
                        material.textures[slot] = textures.get(name)?.filter(given);
                    }
                    Ok(())
                })?;
                material.custom_shader = meta.get("custom_shader_path")?.filter(given);
                material.cloth_folds = meta.get("cloth_folds_path")?.filter(given);
                let layers: Vec<String> = meta.get_or_default("layer_material_paths")?;
                for (layer, path) in material.layer_materials.iter_mut().zip(layers) {
                    *layer = path;
                }
                Ok(())
            })?;
        }
        Ok(material)
    }
}
