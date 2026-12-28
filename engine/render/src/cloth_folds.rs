//! The folds of clothes: which garments the GPU has, and one texture for each garment on the screen, into which
//! passes/mix_cloth_folds.rs mixes the examples that make up its pose.

use std::collections::HashMap;
use std::sync::Arc;

use plana_asset::cloth_folds::{
    ClothFolds, FOLD_ATLAS_TILES_PER_ROW, FOLD_SHOWN_TILES_PER_ROW, FOLD_TILE_INNER_TEXELS,
    FOLD_TILE_TEXELS, Fabric,
};
use plana_core::math::{Mat4, Quat, extract_rotation};
use plana_rhi::{Gpu, TargetTexture, wgpu};

use crate::gpu_types::{self, GpuFoldPart};
use crate::scene::{Poses, SkinnedBones};
use crate::textures::{TextureTable, create_texture};
use crate::uploads::{AssetInUse, Uploads};

const _: () = assert!(
    FOLD_TILE_TEXELS == gpu_types::FOLD_TILE_TEXELS
        && FOLD_TILE_INNER_TEXELS == gpu_types::FOLD_TILE_INNER_TEXELS
        && FOLD_SHOWN_TILES_PER_ROW == gpu_types::FOLD_SHOWN_TILES_PER_ROW
        && FOLD_ATLAS_TILES_PER_ROW == gpu_types::FOLD_ATLAS_TILES_PER_ROW
        && Fabric::Knit as u32 == gpu_types::FABRIC_KNIT
        && Fabric::Stocking as u32 == gpu_types::FABRIC_STOCKING
);

/// On the GPU.
pub struct Garment {
    folds: Arc<ClothFolds>,
    pub atlas: wgpu::TextureView,
}

impl Garment {
    fn new(gpu: &Gpu, folds: &Arc<ClothFolds>) -> Self {
        let rows = folds.header.tile_count / FOLD_ATLAS_TILES_PER_ROW;
        let size = (
            FOLD_ATLAS_TILES_PER_ROW * FOLD_TILE_TEXELS,
            rows * FOLD_TILE_TEXELS,
        );
        let format = wgpu::TextureFormat::Bc7RgbaUnorm;
        let atlas = create_texture(gpu, &folds.logical_path, size, format, &[&folds.atlas]);
        Self {
            atlas: atlas.create_view(&wgpu::TextureViewDescriptor::default()),
            folds: Arc::clone(folds),
        }
    }
}

struct CachedGarment {
    asset: AssetInUse<ClothFolds>,
    on_gpu: Option<Arc<Garment>>,
    /// The places of the shown tiles, in the table of textures.
    places: Option<u32>,
    last_use: u64,
}

/// The folds of one garment as they are now.
struct MixedFolds {
    target: TargetTexture,
    tile_count: u32,
    /// In the table of textures.
    index: u32,
    /// The garment and how much of each example.
    made_from: Option<(Arc<Garment>, Vec<f32>)>,
    /// Its texture shows them.
    is_drawn: bool,
}

/// What the shader needs of a garment, by the places in the table of textures.
#[derive(Clone, Copy)]
pub struct ShownFolds {
    pub texture: u32,
    pub places: u32,
    pub fabric: Fabric,
}

/// What `MixClothFolds` has to draw.
pub struct FoldMix<'a> {
    pub garment: &'a Garment,
    weights: &'a [f32],
    pub target: &'a wgpu::TextureView,
}

impl FoldMix<'_> {
    /// Adds what the pose takes from the examples, and for each tile where that ends.
    pub fn list_parts(&self, ends: &mut Vec<u32>, parts: &mut Vec<GpuFoldPart>) {
        let folds = &self.garment.folds;
        for tile in folds.entry_starts.windows(2) {
            for entry in &folds.entries[tile[0] as usize..tile[1] as usize] {
                let example = (entry >> 24) as usize;
                if self.weights[example] > 0.0 {
                    parts.push(GpuFoldPart {
                        weight: self.weights[example],
                        group: folds.examples[example].pose.group() as u32,
                        atlas_tile: entry & 0xFF_FFFF,
                    });
                }
            }
            ends.push(parts.len() as u32);
        }
    }
}

/// Whether nobody could tell the folds of two poses apart.
fn look_alike(weights: &[f32], others: &[f32]) -> bool {
    const SMALLEST_SEEN: f32 = 0.05;
    let both = weights.iter().zip(others);
    both.map(|(a, b)| (a - b).abs()).sum::<f32>() < SMALLEST_SEEN
}

#[derive(Default)]
pub struct ClothFoldTable {
    garments: HashMap<String, CachedGarment>,
    /// Those of this frame come first.
    mixed: Vec<MixedFolds>,
    used: usize,
    use_mark: u64,
}

fn upload_places(gpu: &Gpu, textures: &mut TextureTable, folds: &ClothFolds) -> Option<u32> {
    let row = folds.header.tiles_per_row;
    let size = (row, row * folds.header.layer_count);
    let bytes: Vec<u8> = folds
        .places
        .iter()
        .flat_map(|place| place.to_le_bytes())
        .collect();
    let format = wgpu::TextureFormat::Rg8Unorm;
    textures.add(&create_texture(
        gpu,
        &folds.logical_path,
        size,
        format,
        &[&bytes],
    ))
}

/// How far the bones of an object are turned from where its mesh rests.
fn bone_turn(poses: &Poses, bones: SkinnedBones, joint: u32) -> Quat {
    let matrix_of = |matrices: &[Mat4]| {
        let index = bones.offset + joint.min(bones.count - 1);
        matrices.get(index as usize).copied().unwrap_or_default()
    };
    let from = extract_rotation(&matrix_of(&poses.from.matrices));
    from.slerp(
        extract_rotation(&matrix_of(&poses.to.matrices)),
        poses.alpha,
    )
}

impl ClothFoldTable {
    pub fn begin_frame(&mut self) {
        self.used = 0;
    }

    pub fn mark_all_unused(&mut self) {
        self.use_mark += 1;
    }

    fn find_or_load(
        &mut self,
        uploads: &mut Uploads<'_>,
        textures: &mut TextureTable,
        path: &str,
    ) -> Option<(Arc<Garment>, u32)> {
        if !self.garments.contains_key(path) {
            let new = CachedGarment {
                asset: AssetInUse::new(uploads.assets, path),
                on_gpu: None,
                places: None,
                last_use: self.use_mark,
            };
            self.garments.insert(path.to_owned(), new);
        }
        let cached = self.garments.get_mut(path)?;
        cached.last_use = self.use_mark;
        cached.asset.update(uploads, path);
        if !cached.asset.is_uploaded
            && let Some(folds) = cached.asset.get()
            && textures.has_room()
            && uploads.take(folds.atlas.len())
        {
            let places = upload_places(uploads.gpu, textures, folds)?;
            if let Some(old) = cached.places.replace(places) {
                textures.remove(old);
            }
            cached.on_gpu = Some(Arc::new(Garment::new(uploads.gpu, folds)));
            cached.asset.is_uploaded = true;
        }
        Some((cached.on_gpu.clone()?, cached.places?))
    }

    /// Asks for the folds of a garment in this frame. None while nothing of them is on the GPU.
    pub fn mix(
        &mut self,
        uploads: &mut Uploads<'_>,
        textures: &mut TextureTable,
        path: &str,
        poses: &Poses,
        bones: SkinnedBones,
    ) -> Option<ShownFolds> {
        let (garment, places) = self.find_or_load(uploads, textures, path)?;
        let folds = &garment.folds;
        let weights = folds.weigh_examples(|joint| bone_turn(poses, bones, joint));
        let (fabric, tile_count) = (folds.header.fabric, folds.header.shown_tile_count);
        let shown = |texture| ShownFolds {
            texture,
            places,
            fabric,
        };
        // The parts of a garment share its folds.
        let shows_this = |mixed: &MixedFolds| {
            let made_from = mixed.made_from.as_ref();
            made_from.is_some_and(|(known, last)| {
                Arc::ptr_eq(known, &garment) && look_alike(last, &weights)
            })
        };
        if let Some(mixed) = self.mixed[..self.used]
            .iter()
            .find(|mixed| shows_this(mixed))
        {
            return Some(shown(mixed.index));
        }
        // Garments come in the same order as in the last frame most of the time, and find their folds again.
        let free = &self.mixed[self.used..];
        let found = free.iter().position(shows_this);
        let found = found.or_else(|| free.iter().position(|mixed| mixed.tile_count == tile_count));
        let place = found.map_or(self.mixed.len(), |found| self.used + found);
        if place == self.mixed.len() {
            let rows = tile_count / FOLD_SHOWN_TILES_PER_ROW;
            let size = (
                FOLD_SHOWN_TILES_PER_ROW * FOLD_TILE_TEXELS,
                rows * FOLD_TILE_TEXELS,
            );
            let format = wgpu::TextureFormat::Rgba8Unorm;
            let target = uploads.gpu.target("folds of a garment", size, format);
            self.mixed.push(MixedFolds {
                index: textures.add(&target.texture)?,
                target,
                tile_count,
                made_from: None,
                is_drawn: false,
            });
        }
        let is_up_to_date = self.mixed[place].is_drawn && shows_this(&self.mixed[place]);
        self.mixed.swap(self.used, place);
        let mixed = &mut self.mixed[self.used];
        self.used += 1;
        if !is_up_to_date {
            mixed.is_drawn = false;
            mixed.made_from = Some((garment, weights));
        }
        Some(shown(mixed.index))
    }

    /// The folds of this frame that are still to be drawn.
    pub fn undrawn(&self) -> impl Iterator<Item = FoldMix<'_>> {
        let used = self.mixed[..self.used].iter();
        used.filter(|mixed| !mixed.is_drawn).filter_map(|mixed| {
            let (garment, weights) = mixed.made_from.as_ref()?;
            Some(FoldMix {
                garment,
                weights,
                target: &mixed.target.view,
            })
        })
    }

    pub fn note_drawn(&mut self) {
        for mixed in &mut self.mixed[..self.used] {
            mixed.is_drawn = true;
        }
    }

    /// As `MeshCache::free_unused`.
    pub fn free_unused(
        &mut self,
        textures: &mut TextureTable,
        is_kept: impl Fn(&str) -> bool,
    ) -> usize {
        for mixed in self.mixed.drain(self.used..) {
            textures.remove(mixed.index);
        }
        let before = self.garments.len();
        self.garments.retain(|path, cached| {
            let stays = cached.last_use == self.use_mark || is_kept(path);
            if !stays && let Some(places) = cached.places {
                textures.remove(places);
            }
            stays
        });
        before - self.garments.len()
    }
}
