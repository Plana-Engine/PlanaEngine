//! The meshes, materials and textures that the GPU has, and when they come and go.

use std::ops::Range;
use std::sync::Arc;

use plana_asset::asset_manager::AssetManager;
use plana_asset::lease::{Lease, LoadState};
use plana_asset::texture::Texture;
use plana_asset::water_flow::RiverBanks;
use plana_core::asset_path::{AssetPath, PathKind};
use plana_core::engine_assets::CLOUD_TOWERS_TEXTURE;
use plana_core::error::Result;
use plana_core::string_id::StringId;
use plana_rhi::{Gpu, wgpu};

use crate::arena::{Arena, BufferFill};
use crate::cloth_folds::{ClothFoldTable, ShownFolds};
use crate::geometry::{Geometry, Winding};
use crate::gpu_types::GpuMeshCopy;
use crate::instances::{InstanceLists, pack_mesh_copy};
use crate::materials::MaterialTable;
use crate::meshes::{DrawnMesh, MeshCache, MeshSize, MeshTargets};
use crate::passes::sky_light::SkyTextures;
use crate::scene::{MaterialOverrides, MeshCopies, Poses, SkinnedBones};
use crate::settings::EnvironmentSettings;
use crate::textures::{TextureDetail, TextureTable, mip_choices, try_create_texture, upload};
use crate::uploads::{UploadBudget, UploadPace, Uploads, Urgency};

/// How many assets the GPU has, and how often one was brought there.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct GpuAssetCounts {
    pub meshes: usize,
    pub textures: usize,
    pub uploads: u64,
}

pub struct GpuAssets {
    pub geometry: Geometry,
    pub materials: MaterialTable,
    pub textures: TextureTable,
    pub cloth_folds: ClothFoldTable,
    /// The places of the meshes that stand in many places.
    pub copies: Arena<GpuMeshCopy>,
    copies_in_use: Vec<(Arc<MeshCopies>, Range<u32>)>,
    /// With the places of the textures with their heights, none for banks that the GPU cannot hold.
    banks_in_use: Vec<(Arc<RiverBanks>, Option<u32>)>,
    /// With its place in the table of textures, only while skies are drawn from it.
    sky_panorama: Option<(Lease<Texture>, u32)>,
    pub instance_lists: InstanceLists,
    meshes: MeshCache,
    budget: UploadBudget,
    frame: u64,
    use_mark: u64,
}

/// What the meshes of a level need while it is played.
#[derive(Clone, Copy, Debug)]
pub enum Room {
    /// Little more than its first picture.
    WholeLevel,
    /// Much more: it starts at its edge, and its parts come and go in other places of the buffers.
    LevelInParts,
}

impl GpuAssets {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        Ok(Self {
            geometry: Geometry::new(gpu)?,
            materials: MaterialTable::new(gpu),
            textures: TextureTable::new(gpu),
            cloth_folds: ClothFoldTable::default(),
            copies: Arena::new(gpu, "mesh copies", wgpu::BufferUsages::empty(), 1024),
            copies_in_use: Vec::new(),
            banks_in_use: Vec::new(),
            sky_panorama: None,
            instance_lists: InstanceLists::default(),
            meshes: MeshCache::default(),
            budget: UploadBudget::default(),
            frame: 0,
            use_mark: 0,
        })
    }

    /// Returns what `Geometry::begin_frame` does.
    #[must_use]
    pub fn begin_frame(
        &mut self,
        gpu: &Gpu,
        overrides: &Arc<MaterialOverrides>,
        pace: UploadPace,
    ) -> Vec<Range<u32>> {
        self.frame += 1;
        self.budget.begin_frame(pace);
        let freed_indices = self.geometry.begin_frame(gpu);
        self.copies.begin_frame(gpu);
        self.cloth_folds.begin_frame();
        for (_, range) in self
            .copies_in_use
            .extract_if(.., |(copies, _)| Arc::strong_count(copies) == 1)
        {
            self.copies.free(range);
        }
        for (_, texture) in self
            .banks_in_use
            .extract_if(.., |(banks, _)| Arc::strong_count(banks) == 1)
        {
            texture.inspect(|&texture| self.textures.remove(texture));
        }
        self.materials.begin_frame(self.frame, overrides);
        self.textures.begin_frame();
        freed_indices
    }

    /// Makes room for what a level brings in while it is played, as long as nobody sees that it takes time.
    pub fn leave_room(&mut self, gpu: &Gpu, room: Room) {
        let times_used = match room {
            Room::WholeLevel => 4.0 / 3.0,
            Room::LevelInParts => 2.5,
        };
        self.geometry.leave_room(gpu, times_used);
        self.copies.leave_room(gpu, times_used);
    }

    pub fn counts(&self) -> GpuAssetCounts {
        GpuAssetCounts {
            meshes: self.meshes.count(),
            textures: self.textures.count(),
            uploads: self.budget.upload_count,
        }
    }

    /// The buffers that the meshes share.
    pub fn mesh_buffers(&self, gpu: &Gpu) -> Vec<BufferFill> {
        let mut fills = self.geometry.fills(gpu).to_vec();
        fills.push(self.copies.fill(gpu));
        fills
    }

    pub fn largest_meshes(&self, most: usize) -> Vec<MeshSize> {
        self.meshes.largest(most)
    }

    pub fn has_uploaded(&self) -> bool {
        self.budget.frame_bytes > 0
    }

    /// Something that this frame needs is still loading, or has to wait for the next frame.
    pub fn has_assets_left(&self) -> bool {
        self.budget.has_assets_left
    }

    /// Brings the textures to the size in which the objects of this frame show them. Once these have all told their
    /// needs, and before anything is recorded that reads a texture.
    pub fn stream_textures(&mut self, gpu: &Gpu, assets: &AssetManager, urgency: Urgency) {
        self.materials.tell_needs(&mut self.textures);
        let used_by_others = gpu
            .used_memory_bytes()
            .saturating_sub(self.textures.streamed_bytes());
        let available_bytes = gpu.memory_limit_bytes.saturating_sub(used_by_others);
        let mut uploads = Uploads {
            gpu,
            assets,
            budget: &mut self.budget,
            urgency,
        };
        self.textures.stream(&mut uploads, available_bytes);
    }

    /// None while nothing of the mesh is on the GPU.
    pub fn mesh(
        &mut self,
        gpu: &Gpu,
        assets: &AssetManager,
        path: StringId,
        material: Option<StringId>,
        winding: Winding,
        urgency: Urgency,
    ) -> Option<DrawnMesh> {
        let mut uploads = Uploads {
            gpu,
            assets,
            budget: &mut self.budget,
            urgency,
        };
        let mut targets = MeshTargets {
            geometry: &mut self.geometry,
            materials: &mut self.materials,
            textures: &mut self.textures,
        };
        let marks = (self.frame, self.use_mark);
        self.meshes
            .draw(&mut uploads, &mut targets, path, material, winding, marks)
    }

    /// The index of a material by its path.
    pub fn material(
        &mut self,
        gpu: &Gpu,
        assets: &AssetManager,
        path: &str,
        urgency: Urgency,
    ) -> u32 {
        let mut uploads = Uploads {
            gpu,
            assets,
            budget: &mut self.budget,
            urgency,
        };
        self.materials
            .find_or_load(&mut uploads, &mut self.textures, path)
    }

    /// The place of a texture in the table; none while nothing of it is on the GPU.
    pub fn texture(
        &mut self,
        gpu: &Gpu,
        assets: &AssetManager,
        path: &str,
        urgency: Urgency,
    ) -> Option<u32> {
        let mut uploads = Uploads {
            gpu,
            assets,
            budget: &mut self.budget,
            urgency,
        };
        self.textures
            .find_or_load(&mut uploads, path, TextureDetail::Whole)
    }

    /// A panorama is not on the GPU yet.
    pub fn sky_textures(
        &mut self,
        gpu: &Gpu,
        assets: &AssetManager,
        environment: &EnvironmentSettings,
        urgency: Urgency,
    ) -> SkyTextures {
        let mut textures = SkyTextures::default();
        if environment.sky_atmosphere.is_some() {
            if environment.cloud_cover > 0.0 {
                textures.cloud_towers = self.texture(gpu, assets, CLOUD_TOWERS_TEXTURE, urgency);
            }
        } else if let Some(path) = &environment.sky_texture_path {
            let panorama = assets.load::<Texture>(path.as_str());
            if urgency == Urgency::Now {
                panorama.wait();
            }
            self.budget.has_assets_left |= panorama.state() == LoadState::Loading;
            textures.panorama = Some(panorama).filter(|panorama| panorama.get().is_some());
        }
        textures
    }

    /// The place of the panorama of a sky, which stays until `free_sky_panorama`. None while it is not on the GPU.
    pub fn sky_panorama(
        &mut self,
        gpu: &Gpu,
        assets: &AssetManager,
        panorama: &Lease<Texture>,
        urgency: Urgency,
    ) -> Option<u32> {
        let known = self.sky_panorama.as_ref();
        if let Some((_, place)) = known.filter(|(known, _)| known == panorama) {
            return Some(*place);
        }
        let texture = panorama.get()?;
        let mut uploads = Uploads {
            gpu,
            assets,
            budget: &mut self.budget,
            urgency,
        };
        if !uploads.take(texture.mips.iter().map(|mip| mip.pixels.len()).sum()) {
            return None;
        }
        self.free_sky_panorama();
        mip_choices(gpu, texture)
            .inspect_err(|error| log::warn!("The panorama of the sky is not shown: {error}"))
            .ok()?;
        let texture = upload(gpu, texture, 0);
        let place = self.textures.add(&texture)?;
        self.sky_panorama = Some((panorama.clone(), place));
        Some(place)
    }

    pub fn free_sky_panorama(&mut self) {
        if let Some((_, place)) = self.sky_panorama.take() {
            self.textures.remove(place);
        }
    }

    /// The folds of a garment for a pose: what the shader needs of them. None for a material without folds, and while
    /// nothing of them is on the GPU.
    pub fn cloth_folds(
        &mut self,
        gpu: &Gpu,
        assets: &AssetManager,
        material_index: u32,
        (poses, bones): (&Poses, SkinnedBones),
        urgency: Urgency,
    ) -> Option<ShownFolds> {
        let path = self.materials.cloth_folds(material_index)?;
        let mut uploads = Uploads {
            gpu,
            assets,
            budget: &mut self.budget,
            urgency,
        };
        self.cloth_folds
            .mix(&mut uploads, &mut self.textures, path, poses, bones)
    }

    /// The first place of the copies in their list; none when the GPU has no room for them. They stay as long as
    /// someone else holds them.
    pub fn mesh_copies(&mut self, gpu: &Gpu, copies: &Arc<MeshCopies>) -> Option<u32> {
        let mut known = self.copies_in_use.iter();
        if let Some((_, range)) = known.find(|(known, _)| Arc::ptr_eq(known, copies)) {
            return Some(range.start);
        }
        let packed: Vec<_> = copies.copies.iter().map(pack_mesh_copy).collect();
        let range = self
            .copies
            .upload(gpu, &packed)
            .inspect_err(|error| log::error!("{error}"))
            .ok()?;
        let first = range.start;
        self.copies_in_use.push((Arc::clone(copies), range));
        Some(first)
    }

    /// The place of the texture with their heights. They stay as long as someone else holds them.
    fn river_banks(&mut self, gpu: &Gpu, banks: &Arc<RiverBanks>) -> Option<u32> {
        let mut known = self.banks_in_use.iter();
        if let Some((_, texture)) = known.find(|(known, _)| Arc::ptr_eq(known, banks)) {
            return *texture;
        }
        let [width, height] = banks.cell_count;
        let heights = bytemuck::cast_slice(&banks.wet_heights);
        let format = wgpu::TextureFormat::R32Float;
        let index = try_create_texture(gpu, "river banks", (width, height), format, &[heights])
            .inspect_err(|error| log::error!("The banks of a river stay dry: {error}"))
            .ok()
            .and_then(|texture| self.textures.add(&texture));
        self.banks_in_use.push((Arc::clone(banks), index));
        index
    }

    pub fn free_meshes(&mut self, meshes: &[StringId]) {
        self.meshes.free(&mut self.geometry, meshes);
    }

    /// `free_unused` frees what no frame draws from here on.
    pub fn mark_all_unused(&mut self) {
        self.use_mark += 1;
        self.materials.mark_all_unused();
        self.textures.mark_all_unused();
        self.cloth_folds.mark_all_unused();
    }

    /// `still_named`: paths that stay, with everything under them. Returns how much was freed.
    pub fn free_unused(&mut self, still_named: &[String]) -> usize {
        let is_kept = |path: &str| {
            still_named.iter().any(|named| {
                let under = path.strip_prefix(named.as_str());
                under.is_some_and(|under| under.is_empty() || under.starts_with('/'))
            })
        };
        let Self {
            geometry,
            materials,
            textures,
            cloth_folds,
            meshes,
            ..
        } = self;
        // Meshes that stay keep their materials, and those their textures.
        meshes.free_unused(geometry, self.use_mark, is_kept, |path| {
            materials.keep(path);
        }) + materials.free_unused(is_kept, |path| textures.keep(path))
            + cloth_folds.free_unused(textures, is_kept)
            + textures.free_unused(is_kept)
    }
}

/// Finds the textures of lights and decals. Those name a place in the table as a number above 0; 0 is no texture.
pub struct SlotFinder<'a> {
    pub assets: &'a mut GpuAssets,
    pub gpu: &'a Gpu,
    pub manager: &'a AssetManager,
    pub urgency: Urgency,
}

impl SlotFinder<'_> {
    /// None while the texture is not on the GPU.
    pub fn texture<K: PathKind>(&mut self, path: Option<&AssetPath<K>>) -> Option<f32> {
        let Some(path) = path else {
            return Some(0.0);
        };
        self.assets
            .texture(self.gpu, self.manager, path.as_str(), self.urgency)
            .map(slot_of)
    }

    /// None when the GPU cannot hold the banks.
    pub fn river_banks(&mut self, banks: &Arc<RiverBanks>) -> Option<f32> {
        self.assets.river_banks(self.gpu, banks).map(slot_of)
    }
}

fn slot_of(index: u32) -> f32 {
    (index + 1) as f32
}
