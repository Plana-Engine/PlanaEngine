//! Lets the GPU write the draws of every list, without what its view does not see.

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::wgpu::util::DrawIndexedIndirectArgs;
use plana_rhi::{BindResource, ComputePipeline, Gpu, ShaderEntry};

use super::SharedGroups;
use crate::draw_lists::DrawList;
use crate::frustum::Frustum;
use crate::gpu_types::{CULL_FILTER_WITHOUT_LIGHT_SOURCES, CullPushConstants};

pub struct CullView {
    pub list: DrawList,
    pub frustum: Frustum,
    /// Without the meshes that a local light shines from.
    pub leaves_out_light_sources: bool,
}

pub struct Culling {
    pipeline: ComputePipeline,
    draws: wgpu::Buffer,
    counts: wgpu::Buffer,
    instance_count: u32,
}

fn draw_buffer(gpu: &Gpu, instances: u32) -> wgpu::Buffer {
    let draws = u64::from(instances.next_power_of_two()) * u64::from(DrawList::COUNT);
    gpu.device.create_buffer(&wgpu::BufferDescriptor {
        label: Some("draws"),
        size: draws * size_of::<DrawIndexedIndirectArgs>() as u64,
        usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::INDIRECT,
        mapped_at_creation: false,
    })
}

impl Culling {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        Ok(Self {
            pipeline: gpu.compute_pipeline(&ShaderEntry::new("CullInstances", "ComputeMain"))?,
            draws: draw_buffer(gpu, 64),
            counts: gpu.device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("draw counts"),
                size: u64::from(DrawList::COUNT) * 4,
                usage: wgpu::BufferUsages::STORAGE
                    | wgpu::BufferUsages::INDIRECT
                    | wgpu::BufferUsages::COPY_DST,
                mapped_at_creation: false,
            }),
            instance_count: 0,
        })
    }

    /// The draws of every list, and how many each has.
    pub fn lists(&self) -> [&wgpu::Buffer; 2] {
        [&self.draws, &self.counts]
    }

    pub fn instance_count(&self) -> u32 {
        self.instance_count
    }

    fn first_draw(&self, list: DrawList) -> u32 {
        list.index() * self.instance_count
    }

    /// With `enabled` off everything is drawn wherever it is.
    pub fn record(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        views: &[CullView],
        instance_count: u32,
        enabled: bool,
    ) -> Result<()> {
        self.instance_count = instance_count;
        encoder.clear_buffer(&self.counts, 0, None);
        if instance_count == 0 {
            return Ok(());
        }
        let needed = u64::from(instance_count) * u64::from(DrawList::COUNT);
        if self.draws.size() < needed * size_of::<DrawIndexedIndirectArgs>() as u64 {
            self.draws = draw_buffer(gpu, instance_count);
        }
        let own = [
            ("Count", BindResource::Buffer(&self.counts)),
            ("Indirect", BindResource::Buffer(&self.draws)),
        ];
        let own = self.pipeline.bind(gpu, 3, &own)?;
        let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor::default());
        pass.set_pipeline(&self.pipeline.pipeline);
        for (index, group) in shared.read_by(&self.pipeline) {
            pass.set_bind_group(index, group, &[]);
        }
        pass.set_bind_group(3, &own, &[]);
        for view in views {
            let mut filter_flags = view.list.cull_filter();
            if view.leaves_out_light_sources {
                filter_flags |= CULL_FILTER_WITHOUT_LIGHT_SOURCES;
            }
            let constants = CullPushConstants {
                frustum_planes: view.frustum.to_arrays(),
                instance_count,
                count_element_index: view.list.index(),
                indirect_base_offset: self.first_draw(view.list),
                filter_flags,
                culling_enabled: u32::from(enabled),
            };
            pass.set_immediates(0, bytemuck::bytes_of(&constants));
            pass.dispatch_workgroups(instance_count.div_ceil(64), 1, 1);
        }
        Ok(())
    }

    /// With the pipeline, its groups and the buffers of the meshes already set.
    pub fn draw(&self, pass: &mut wgpu::RenderPass<'_>, list: DrawList) {
        if self.instance_count == 0 {
            return;
        }
        let command_bytes = size_of::<DrawIndexedIndirectArgs>() as u64;
        pass.multi_draw_indexed_indirect_count(
            &self.draws,
            u64::from(self.first_draw(list)) * command_bytes,
            &self.counts,
            u64::from(list.index()) * 4,
            self.instance_count,
        );
    }
}
