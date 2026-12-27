use plana_rhi::{Gpu, StorageBuffer, wgpu};

use crate::gpu_types::GpuMaterialData;
use crate::textures::BuiltinTexture;

/// Places of the materials that the engine makes itself.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum BuiltinMaterial {
    Solid,
    Checker,
}

pub struct MaterialTable {
    materials: Vec<GpuMaterialData>,
    buffer: StorageBuffer<GpuMaterialData>,
}

impl MaterialTable {
    pub fn new(gpu: &Gpu) -> Self {
        let solid = GpuMaterialData {
            pbr_factors: [0.05, 0.55, 1.0, 0.5],
            albedo_bindless_index: BuiltinTexture::White as u32,
            normal_bindless_index: BuiltinTexture::FlatNormal as u32,
            orm_bindless_index: BuiltinTexture::NeutralOrm as u32,
            emissive_bindless_index: BuiltinTexture::Black as u32,
            custom_bindless_index: BuiltinTexture::White as u32,
            ..Default::default()
        };
        let checker = GpuMaterialData {
            albedo_bindless_index: BuiltinTexture::Checker as u32,
            ..solid
        };
        // In the order of `BuiltinMaterial`.
        let materials = vec![solid, checker];
        let mut buffer = StorageBuffer::new(gpu, "materials");
        buffer.write(gpu, &materials);
        Self { materials, buffer }
    }

    pub fn get(&self, index: u32) -> Option<&GpuMaterialData> {
        self.materials.get(index as usize)
    }

    pub fn buffer(&self) -> &wgpu::Buffer {
        &self.buffer.buffer
    }
}
