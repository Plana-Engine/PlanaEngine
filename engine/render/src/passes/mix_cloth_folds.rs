//! Draws the folds of each garment for its pose, from the examples that the cook made.

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{Gpu, RenderPipeline, RenderRecipe, StorageBuffer};

use super::draw_fullscreen;
use crate::cloth_folds::ClothFoldTable;
use crate::gpu_types::{GpuFoldPart, MixClothFoldsPushConstants};

pub struct MixClothFolds {
    pipeline: RenderPipeline,
    part_starts: StorageBuffer<u32>,
    parts: StorageBuffer<GpuFoldPart>,
}

impl MixClothFolds {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        Ok(Self {
            pipeline: gpu.render_pipeline(&RenderRecipe {
                targets: &[Some(wgpu::TextureFormat::Rgba8Unorm.into())],
                ..RenderRecipe::fullscreen("MixClothFolds", "FragmentMain")
            })?,
            part_starts: StorageBuffer::new(gpu, "fold tiles"),
            parts: StorageBuffer::new(gpu, "parts of folds"),
        })
    }

    pub fn record(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        folds: &mut ClothFoldTable,
    ) -> Result<()> {
        let (mut starts, mut parts) = (vec![0], Vec::new());
        let mixes: Vec<_> = folds
            .undrawn()
            .map(|mix| {
                let first_tile = starts.len() as u32 - 1;
                mix.list_parts(&mut starts, &mut parts);
                (mix, first_tile)
            })
            .collect();
        if mixes.is_empty() {
            return Ok(());
        }
        self.part_starts.write(gpu, &starts);
        self.parts.write(gpu, &parts);
        for (mix, first_tile) in mixes {
            let reads = [
                ("Atlas", (&mix.garment.atlas).into()),
                ("PartStart", (&self.part_starts.buffer).into()),
                ("Part", (&self.parts.buffer).into()),
            ];
            let own = self.pipeline.bind(gpu, &reads)?;
            let constants = MixClothFoldsPushConstants { first_tile };
            draw_fullscreen(encoder, mix.target, &self.pipeline, &own, &constants);
        }
        folds.note_drawn();
        Ok(())
    }
}
