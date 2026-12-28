//! Draws the folds of each garment for its pose, from the examples that the cook made.

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, RenderPipeline, RenderRecipe, StorageBuffer};

use super::draw_fullscreen;
use crate::cloth_folds::ClothFoldTable;
use crate::gpu_types::{GpuFoldWeight, MixClothFoldsPushConstants};

pub struct MixClothFolds {
    pipeline: RenderPipeline,
    weights: StorageBuffer<GpuFoldWeight>,
}

impl MixClothFolds {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        Ok(Self {
            pipeline: gpu.render_pipeline(&RenderRecipe {
                targets: &[Some(wgpu::TextureFormat::Rgba8Unorm.into())],
                ..RenderRecipe::fullscreen("MixClothFolds", "FragmentMain")
            })?,
            weights: StorageBuffer::new(gpu, "weights of fold examples"),
        })
    }

    pub fn record(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        folds: &ClothFoldTable,
    ) -> Result<()> {
        let weights: Vec<_> = folds
            .changed()
            .flat_map(|mix| mix.weights.iter().copied())
            .collect();
        if weights.is_empty() {
            return Ok(());
        }
        self.weights.write(gpu, &weights);
        let mut first_weight = 0;
        for mix in folds.changed() {
            let garment = mix.garment;
            let reads = [
                ("Atlas", (&garment.atlas).into()),
                ("EntryStart", (&garment.entry_starts.buffer).into()),
                ("Entry", (&garment.entries.buffer).into()),
                ("Weight", (&self.weights.buffer).into()),
            ];
            let own = self.pipeline.bind(gpu, 3, &reads)?;
            let constants = MixClothFoldsPushConstants { first_weight };
            draw_fullscreen(encoder, mix.target, &self.pipeline, &own, &constants);
            first_weight += mix.weights.len() as u32;
        }
        Ok(())
    }
}
