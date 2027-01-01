use std::collections::BTreeSet;
use std::sync::Arc;

use plana_asset::builtin_primitives::{CHECKER_MATERIAL_PATH, GRID_MATERIAL_PATH};
use plana_asset::format::{AlphaMode, MaterialRecord, TextureSlot};
use plana_asset::material::Material;
use plana_rhi::{Gpu, StorageBuffer, wgpu};
use rustc_hash::FxHashMap;

use crate::gpu_types::{
    GpuMaterialData, INVALID_BINDLESS_INDEX, MATERIAL_FLAG_ALPHA_BLEND, MATERIAL_FLAG_ALPHA_MASK,
    MATERIAL_FLAG_DOUBLE_SIDED, MATERIAL_FLAG_LOCAL_GRID,
};
use crate::scene::{MaterialOverrides, RenderScene};
use crate::textures::{BuiltinTexture, TextureDetail, TextureTable};
use crate::uploads::{AssetInUse, LookedUp, Uploads};

/// Places of the materials that the engine makes itself.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BuiltinMaterial {
    Solid,
    Checker,
    /// A checker anchored to the mesh with squares measured in meters.
    Grid,
}

struct CachedMaterial {
    asset: AssetInUse<Material>,
    index: u32,
    /// What the entry in the table was last made from.
    made_from: Option<Arc<Material>>,
    last_use: u64,
}

struct Entry {
    data: GpuMaterialData,
    /// `None` for a builtin one.
    path: Option<Arc<str>>,
    looked_up: LookedUp,
    custom_shader: Option<String>,
    cloth_folds: Option<String>,
    /// The most that an object of this frame asked for.
    pixels_per_uv: f32,
}

/// All materials that something draws, by the index that instances name.
pub struct MaterialTable {
    entries: Vec<Entry>,
    cached: FxHashMap<String, CachedMaterial>,
    free: Vec<u32>,
    buffer: StorageBuffer<GpuMaterialData>,
    /// Goes up with every change.
    pub revision: u64,
    uploaded_revision: u64,
    overrides: Arc<MaterialOverrides>,
    /// The paths of those that look like `BuiltinMaterial::Solid` in this frame.
    left_out: BTreeSet<String>,
    frame: u64,
    use_mark: u64,
}

impl MaterialTable {
    pub fn new(gpu: &Gpu) -> Self {
        let solid = GpuMaterialData {
            pbr_factors: [0.05, 0.55, 1.0, 0.5],
            ..plain_white()
        };
        let checker = GpuMaterialData {
            albedo_bindless_index: BuiltinTexture::Checker as u32,
            ..solid
        };
        let grid = GpuMaterialData {
            material_flags: MATERIAL_FLAG_LOCAL_GRID,
            ..checker
        };
        // In the order of `BuiltinMaterial`.
        let builtin = [solid, checker, grid].map(|data| Entry {
            data,
            path: None,
            looked_up: LookedUp::default(),
            custom_shader: None,
            cloth_folds: None,
            pixels_per_uv: 0.0,
        });
        Self {
            entries: builtin.into(),
            cached: FxHashMap::default(),
            free: Vec::new(),
            buffer: StorageBuffer::new(gpu, "materials"),
            revision: 1,
            uploaded_revision: 0,
            overrides: Arc::default(),
            left_out: BTreeSet::new(),
            frame: 0,
            use_mark: 0,
        }
    }

    pub fn begin_frame(&mut self, frame: u64, scene: &RenderScene) {
        self.frame = frame;
        self.overrides = Arc::clone(&scene.material_overrides);
        let left_out = scene.left_out.as_ref();
        self.left_out = left_out.map_or_else(BTreeSet::new, |it| it.materials.clone());
        for entry in &mut self.entries {
            entry.pixels_per_uv = 0.0;
        }
    }

    /// Something in this frame shows the material this large: one unit of its texture coordinates covers that many
    /// pixels.
    pub fn need(&mut self, index: u32, pixels_per_uv: f32) {
        let entry = &mut self.entries[index as usize];
        entry.pixels_per_uv = entry.pixels_per_uv.max(pixels_per_uv);
    }

    /// Tells the textures how large this frame shows them.
    pub fn tell_needs(&self, textures: &mut TextureTable) {
        for entry in self
            .entries
            .iter()
            .filter(|entry| entry.pixels_per_uv > 0.0)
        {
            // Surface code lays textures over a surface as it likes.
            let has_own_places = entry.custom_shader.is_some();
            let pixels_per_uv = if has_own_places {
                f32::INFINITY
            } else {
                entry.pixels_per_uv
            };
            need_textures(textures, &entry.data, pixels_per_uv);
            let layers = entry.data.layer_materials.iter();
            for layer in layers.filter_map(|&layer| self.entries.get(layer as usize)) {
                need_textures(textures, &layer.data, f32::INFINITY);
            }
        }
    }

    /// The paths of those that an object of this frame has.
    pub fn drawn_paths(&self) -> impl Iterator<Item = &str> {
        let entries = self.entries.iter();
        let drawn = entries.filter(|entry| entry.pixels_per_uv > 0.0);
        drawn.filter_map(|entry| entry.path.as_deref())
    }

    pub fn mark_all_unused(&mut self) {
        self.use_mark += 1;
    }

    pub fn get(&self, index: u32) -> &GpuMaterialData {
        &self.entries[index as usize].data
    }

    pub fn custom_shader(&self, index: u32) -> Option<&str> {
        self.entries[index as usize].custom_shader.as_deref()
    }

    /// The path of the folds of a garment.
    pub fn cloth_folds(&self, index: u32) -> Option<&str> {
        self.entries[index as usize].cloth_folds.as_deref()
    }

    /// Writes the changes of this frame.
    pub fn upload(&mut self, gpu: &Gpu) {
        if std::mem::replace(&mut self.uploaded_revision, self.revision) != self.revision {
            let data: Vec<_> = self.entries.iter().map(|entry| entry.data).collect();
            self.buffer.write(gpu, &data);
        }
    }

    /// As of the last `upload`.
    pub fn uploaded(&self) -> &wgpu::Buffer {
        &self.buffer.buffer
    }

    /// The index of a material, which looks plain white until it is loaded.
    pub fn find_or_load(
        &mut self,
        uploads: &mut Uploads<'_>,
        textures: &mut TextureTable,
        path: &str,
    ) -> u32 {
        match path {
            "" => return BuiltinMaterial::Solid as u32,
            CHECKER_MATERIAL_PATH => return BuiltinMaterial::Checker as u32,
            GRID_MATERIAL_PATH => return BuiltinMaterial::Grid as u32,
            _ => {}
        }
        if !self.cached.contains_key(path) {
            let index = self.add_entry(path);
            let cached = CachedMaterial {
                asset: AssetInUse::new(uploads.assets, path),
                index,
                made_from: None,
                last_use: self.use_mark,
            };
            self.cached.insert(path.to_owned(), cached);
        }
        let Some(cached) = self.cached.get_mut(path) else {
            return BuiltinMaterial::Solid as u32;
        };
        let index = cached.index;
        cached.last_use = self.use_mark;
        let entry = &mut self.entries[index as usize];
        if entry.looked_up.is_enough_for(self.frame, uploads.urgency) {
            return index;
        }
        // Before the layers are looked up, so that materials that name each other end here.
        entry.looked_up = LookedUp::at(self.frame, uploads.urgency);
        cached.asset.update(uploads, path);
        let Some(material) = cached.asset.get().cloned() else {
            return index;
        };
        cached.made_from = Some(Arc::clone(&material));
        if self.left_out.contains(path) {
            let data = self.entries[BuiltinMaterial::Solid as usize].data;
            self.change(index, &data, None, None);
            return index;
        }

        let overrides = Arc::clone(&self.overrides);
        let record = overrides
            .get(path)
            .map_or(&material.record, |material| &material.record);
        let mut data = gpu_material(uploads, textures, &material, record);
        for (layer, path) in data
            .layer_materials
            .iter_mut()
            .zip(&material.layer_materials)
        {
            if !path.is_empty() {
                *layer = self.find_or_load(uploads, textures, path);
            }
        }
        let (shader, folds) = (&material.custom_shader, &material.cloth_folds);
        self.change(index, &data, shader.as_ref(), folds.as_ref());
        index
    }

    fn change(
        &mut self,
        index: u32,
        data: &GpuMaterialData,
        custom_shader: Option<&String>,
        cloth_folds: Option<&String>,
    ) {
        let entry = &mut self.entries[index as usize];
        if entry.custom_shader.as_ref() != custom_shader {
            entry.custom_shader = custom_shader.cloned();
        }
        if entry.cloth_folds.as_ref() != cloth_folds {
            entry.cloth_folds = cloth_folds.cloned();
        }
        if entry.data != *data {
            entry.data = *data;
            self.revision += 1;
        }
    }

    /// Does for an index from an earlier frame what `find_or_load` does for its path. The index is good until
    /// `free_unused`.
    pub fn refresh(&mut self, uploads: &mut Uploads<'_>, textures: &mut TextureTable, index: u32) {
        let entry = &self.entries[index as usize];
        if let Some(path) = &entry.path
            && !entry.looked_up.is_enough_for(self.frame, uploads.urgency)
        {
            let path = Arc::clone(path);
            self.find_or_load(uploads, textures, &path);
        }
    }

    fn add_entry(&mut self, path: &str) -> u32 {
        self.revision += 1;
        let entry = Entry {
            data: plain_white(),
            path: Some(path.into()),
            looked_up: LookedUp::default(),
            custom_shader: None,
            cloth_folds: None,
            pixels_per_uv: 0.0,
        };
        if let Some(index) = self.free.pop() {
            self.entries[index as usize] = entry;
            return index;
        }
        self.entries.push(entry);
        self.entries.len() as u32 - 1
    }

    /// Marks a material as drawn, as something that stays on the GPU uses it.
    pub fn keep(&mut self, path: &str) {
        if let Some(cached) = self.cached.get_mut(path) {
            cached.last_use = self.use_mark;
        }
    }

    /// As `MeshCache::free_unused`, with the textures of what stays.
    pub fn free_unused(
        &mut self,
        is_kept: impl Fn(&str) -> bool,
        mut keep_texture: impl FnMut(&str),
    ) -> usize {
        let before = self.cached.len();
        self.cached.retain(|path, cached| {
            let stays = cached.last_use == self.use_mark || is_kept(path);
            if stays {
                let textures = cached
                    .made_from
                    .iter()
                    .flat_map(|material| material.textures.iter());
                textures.for_each(|(_, path)| keep_texture(path));
            } else {
                self.free.push(cached.index);
            }
            stays
        });
        before - self.cached.len()
    }
}

fn need_textures(textures: &mut TextureTable, data: &GpuMaterialData, pixels_per_uv: f32) {
    let on_mesh = [
        data.albedo_bindless_index,
        data.normal_bindless_index,
        data.orm_bindless_index,
        data.emissive_bindless_index,
        data.custom_bindless_index,
        data.toon_control_bindless_index,
    ];
    for texture in on_mesh {
        textures.need(texture, pixels_per_uv);
    }
    let detail = pixels_per_uv / data.detail_uv_scale.abs();
    textures.need(data.detail_bindless_index, detail);
    // The coordinates of these are no places on the mesh, or their exact values count.
    let looked_up = [
        data.ramp_bindless_index,
        data.face_sdf_bindless_index,
        data.mat_cap_bindless_index,
        data.custom_mask_bindless_index,
    ];
    for texture in looked_up {
        textures.need(texture, f32::INFINITY);
    }
}

fn plain_white() -> GpuMaterialData {
    GpuMaterialData {
        albedo_bindless_index: BuiltinTexture::White as u32,
        normal_bindless_index: BuiltinTexture::FlatNormal as u32,
        orm_bindless_index: BuiltinTexture::NeutralOrm as u32,
        emissive_bindless_index: BuiltinTexture::Black as u32,
        custom_bindless_index: BuiltinTexture::White as u32,
        ..Default::default()
    }
}

/// The reflectance at right angles of a surface that is no metal, and the strength at grazing angles.
fn dielectric_specular(record: &MaterialRecord) -> [f32; 4] {
    // An index of refraction of 0 stands for a surface that reflects everything.
    let from_ior = if record.ior == 0.0 {
        1.0
    } else {
        let ior = record.ior.max(1.0);
        ((ior - 1.0) / (ior + 1.0)).powi(2)
    };
    let strength = record.specular_factor.clamp(0.0, 1.0);
    let [red, green, blue] = record
        .specular_color
        .map(|color| (from_ior * color.max(0.0)).min(1.0) * strength);
    [red, green, blue, strength]
}

fn gpu_material(
    uploads: &mut Uploads<'_>,
    textures: &mut TextureTable,
    material: &Material,
    record: &MaterialRecord,
) -> GpuMaterialData {
    const MIN_ROUGHNESS: f32 = 0.045;
    let mut texture = |slot: TextureSlot, fallback: u32| {
        let path = material.textures[slot].as_deref();
        path.map_or(fallback, |path| {
            textures
                .find_or_load(uploads, path, TextureDetail::AsSeen)
                .unwrap_or(if slot == TextureSlot::Emissive {
                    // While the texture loads the material does not glow.
                    BuiltinTexture::Black as u32
                } else {
                    fallback
                })
        })
    };
    let flag = |set, flag| if set { flag } else { 0 };
    let [red, green, blue] = record.emissive_nits;
    GpuMaterialData {
        base_color_factor: record.base_color,
        emissive_nits_and_normal_scale: [red, green, blue, record.normal_scale],
        pbr_factors: [
            record.metallic,
            record.roughness.clamp(MIN_ROUGHNESS, 1.0),
            record.occlusion_strength,
            record.alpha_cutoff,
        ],
        albedo_bindless_index: texture(TextureSlot::Albedo, BuiltinTexture::White as u32),
        normal_bindless_index: texture(TextureSlot::Normal, BuiltinTexture::FlatNormal as u32),
        orm_bindless_index: texture(TextureSlot::Orm, BuiltinTexture::NeutralOrm as u32),
        // Without a texture the factor stands alone.
        emissive_bindless_index: texture(TextureSlot::Emissive, BuiltinTexture::White as u32),
        custom_bindless_index: texture(TextureSlot::Custom, BuiltinTexture::White as u32),
        ramp_bindless_index: texture(TextureSlot::Ramp, INVALID_BINDLESS_INDEX),
        face_sdf_bindless_index: texture(TextureSlot::FaceSdf, INVALID_BINDLESS_INDEX),
        mat_cap_bindless_index: texture(TextureSlot::MatCap, INVALID_BINDLESS_INDEX),
        detail_bindless_index: texture(TextureSlot::Detail, INVALID_BINDLESS_INDEX),
        toon_control_bindless_index: texture(TextureSlot::ToonControl, INVALID_BINDLESS_INDEX),
        custom_mask_bindless_index: texture(TextureSlot::CustomMask, INVALID_BINDLESS_INDEX),
        shading_model: record.shading_model as u32,
        material_flags: flag(
            record.alpha_mode == AlphaMode::Mask,
            MATERIAL_FLAG_ALPHA_MASK,
        ) | flag(record.double_sided != 0, MATERIAL_FLAG_DOUBLE_SIDED)
            | flag(
                record.alpha_mode == AlphaMode::Blend,
                MATERIAL_FLAG_ALPHA_BLEND,
            ),
        part_role: record.part_role as u32,
        custom_params: record.custom_params,
        toon_params: record.toon_params,
        shade_color_factor: record.shade_color,
        outline_color: record.outline_color,
        toon_flags: record.toon_flags,
        dielectric_specular: dielectric_specular(record),
        clearcoat_and_relief: [
            record.clearcoat[0].clamp(0.0, 1.0),
            record.clearcoat[1].clamp(MIN_ROUGHNESS, 1.0),
            record.relief_depth_m,
            0.0,
        ],
        detail_uv_scale: record.detail_uv_scale,
        detail_strength: record.detail_strength,
        wind_bend: record.wind_bend,
        wind_flutter_m: record.wind_flutter_m,
        translucency: record.translucency.clamp(0.0, 1.0),
        shading_shift: record.shading_shift,
        skin_under_fabric: record.skin_under_fabric,
        ..Default::default()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn is_specular(record: MaterialRecord, expected: [f32; 4]) -> bool {
        let mut pairs = dielectric_specular(&record).into_iter().zip(expected);
        pairs.all(|(a, b)| (a - b).abs() < 1e-6)
    }

    #[test]
    fn a_surface_that_is_no_metal_reflects_by_its_index_of_refraction() {
        let defaults = MaterialRecord::default();
        assert!(is_specular(defaults, [0.04, 0.04, 0.04, 1.0]));
        let water = MaterialRecord {
            ior: 1.33,
            specular_factor: 0.5,
            specular_color: [1.0, 0.5, 0.0],
            ..defaults
        };
        let at_right_angles = (0.33_f32 / 2.33).powi(2);
        let expected = [at_right_angles * 0.5, at_right_angles * 0.25, 0.0, 0.5];
        assert!(is_specular(water, expected));
        let mirror = MaterialRecord {
            ior: 0.0,
            ..defaults
        };
        assert!(is_specular(mirror, [1.0; 4]));
    }
}
