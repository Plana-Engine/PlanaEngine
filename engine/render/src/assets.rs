//! The meshes, materials and textures that the GPU has, and when they come and go.

use std::ops::Range;
use std::sync::Arc;

use plana_asset::asset_manager::AssetManager;
use plana_core::error::Result;
use plana_core::string_id::StringId;
use plana_rhi::{Gpu, wgpu};

use crate::arena::Arena;
use crate::geometry::{Geometry, Winding};
use crate::gpu_types::GpuMeshCopy;
use crate::instances::pack_mesh_copy;
use crate::materials::MaterialTable;
use crate::meshes::{DrawnMesh, MeshCache, MeshTargets};
use crate::scene::{MaterialOverrides, MeshCopies};
use crate::textures::TextureTable;
use crate::uploads::{UploadBudget, Uploads, Urgency};

pub struct GpuAssets {
    pub geometry: Geometry,
    pub materials: MaterialTable,
    pub textures: TextureTable,
    /// The places of the meshes that stand in many places.
    pub copies: Arena<GpuMeshCopy>,
    copies_in_use: Vec<(Arc<MeshCopies>, Range<u32>)>,
    meshes: MeshCache,
    budget: UploadBudget,
    frame: u64,
    use_mark: u64,
}

impl GpuAssets {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        Ok(Self {
            geometry: Geometry::new(gpu)?,
            materials: MaterialTable::new(gpu),
            textures: TextureTable::new(gpu),
            copies: Arena::new(gpu, "mesh copies", wgpu::BufferUsages::empty(), 1024),
            copies_in_use: Vec::new(),
            meshes: MeshCache::default(),
            budget: UploadBudget::default(),
            frame: 0,
            use_mark: 0,
        })
    }

    pub fn begin_frame(&mut self, overrides: &Arc<MaterialOverrides>) {
        self.frame += 1;
        self.budget.begin_frame();
        self.geometry.begin_frame();
        self.copies.begin_frame();
        for (_, range) in self
            .copies_in_use
            .extract_if(.., |(copies, _)| Arc::strong_count(copies) == 1)
        {
            self.copies.free(range);
        }
        self.materials
            .begin_frame(self.frame, self.use_mark, overrides);
        self.textures.begin_frame(self.use_mark);
    }

    /// Something that this frame needs is still loading, or has to wait for the next frame.
    pub fn has_assets_left(&self) -> bool {
        self.budget.has_assets_left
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

    #[expect(
        dead_code,
        reason = "the decals and lights that are being ported read it"
    )]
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
        self.textures.find_or_load(&mut uploads, path)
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

    /// `free_unused` frees what no frame draws from here on.
    pub fn mark_all_unused(&mut self) {
        self.use_mark += 1;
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
            meshes,
            ..
        } = self;
        // Meshes that stay keep their materials, and those their textures.
        meshes.free_unused(geometry, self.use_mark, is_kept, |path| {
            materials.keep(path);
        }) + materials.free_unused(is_kept, |path| textures.keep(path))
            + textures.free_unused(is_kept)
    }
}
