//! Leaves out what stands behind something else. What was visible in the last frame is drawn first, and its depth
//! shows which of the others are hidden; what comes into sight is drawn after that.

use plana_core::error::Result;
use plana_rhi::OWN_GROUP;
use plana_rhi::wgpu;
use plana_rhi::{BindResource, ComputePipeline, Gpu, ShaderEntry, StorageBuffer};

use super::SharedGroups;
use super::culling::Culling;
use crate::draw_lists::{DrawList, Moment, SurfaceKind};
use crate::frustum::Frustum;
use crate::globals::FrameView;
use crate::gpu_types::{
    DepthPyramidBuildPushConstants, DepthPyramidSource, GpuOcclusionCullParams,
    OCCLUSION_PHASE_EARLY, OCCLUSION_PHASE_LATE, OCCLUSION_STAT_LATE_DRAWN,
    OCCLUSION_STAT_OCCLUDED, OcclusionCullPushConstants, columns,
};

/// Of the opaque instances inside the view.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct OcclusionCounts {
    pub hidden: u32,
    /// Were hidden in the frame before.
    pub came_into_sight: u32,
}

/// The farthest depth of ever larger squares of the picture, all levels in one buffer.
struct DepthPyramid {
    levels: Vec<PyramidLevel>,
    texels: u32,
}

#[derive(Clone, Copy)]
struct PyramidLevel {
    offset: u32,
    size: [u32; 2],
}

const MAX_LEVELS: usize = 16;

impl DepthPyramid {
    /// Down to a single texel.
    fn of_picture((width, height): (u32, u32)) -> Self {
        let mut levels = Vec::new();
        let mut size = [width, height];
        let mut texels = 0;
        while levels.len() < MAX_LEVELS && (levels.is_empty() || size != [1, 1]) {
            size = size.map(|side| side.div_ceil(2));
            levels.push(PyramidLevel {
                offset: texels,
                size,
            });
            texels += size[0] * size[1];
        }
        Self { levels, texels }
    }
}

pub struct OcclusionCulling {
    build: ComputePipeline,
    cull: ComputePipeline,
    params: StorageBuffer<GpuOcclusionCullParams>,
    pyramid: StorageBuffer<f32>,
    /// Which instances the last frame did not see. New ones count as seen.
    hidden: StorageBuffer<u32>,
    counts: wgpu::Buffer,
}

impl OcclusionCulling {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        let pipeline = |entry| gpu.compute_pipeline(&ShaderEntry::new("OcclusionCulling", entry));
        Ok(Self {
            build: pipeline("BuildDepthPyramid")?,
            cull: pipeline("CullMain")?,
            params: StorageBuffer::new(gpu, "occlusion culling"),
            pyramid: StorageBuffer::new(gpu, "depth pyramid"),
            hidden: StorageBuffer::new(gpu, "hidden instances"),
            counts: gpu.device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("occlusion counts"),
                size: 2 * size_of::<u32>() as u64,
                usage: wgpu::BufferUsages::STORAGE
                    | wgpu::BufferUsages::COPY_DST
                    | wgpu::BufferUsages::COPY_SRC,
                mapped_at_creation: false,
            }),
        })
    }

    /// Lists what the last frame saw, after `culling` has started the lists of the frame.
    pub fn record_early(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        culling: &Culling,
        view: &FrameView,
    ) -> Result<()> {
        let instance_count = culling.instance_count();
        let pyramid = DepthPyramid::of_picture(view.size);
        let mut params = GpuOcclusionCullParams {
            frustum_planes: Frustum::new(&view.view_projection).to_arrays(),
            view_proj: columns(&view.view_projection),
            instance_count,
            indirect_slice_capacity: instance_count,
            depth_pyramid_level_count: pyramid.levels.len() as u32,
            depth_size: [view.size.0 as f32, view.size.1 as f32],
            depth_pyramid_base_size: pyramid.levels[0].size,
            first_early_view: DrawList::Surfaces(SurfaceKind::FIRST, Moment::Early).index(),
            first_late_view: DrawList::Surfaces(SurfaceKind::FIRST, Moment::Late).index(),
            ..Default::default()
        };
        for (index, level) in pyramid.levels.iter().enumerate() {
            params.depth_pyramid_level_offsets[index / 4][index % 4] = level.offset;
        }
        self.params.write(gpu, &[params]);
        self.pyramid.reserve(gpu, pyramid.texels as usize);
        self.hidden.reserve(gpu, instance_count as usize);
        encoder.clear_buffer(&self.counts, 0, None);
        let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
            label: Some("cull hidden, early"),
            ..Default::default()
        });
        self.record_cull(gpu, &mut pass, shared, culling, OCCLUSION_PHASE_EARLY)
    }

    /// Lists what the last frame did not see and this one does, by the depth of what `record_early` listed.
    pub fn record_late(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        culling: &Culling,
        depth: &wgpu::TextureView,
        size: (u32, u32),
    ) -> Result<()> {
        let own = [
            ("SourceDepth", depth.into()),
            ("DepthPyramid", (&self.pyramid.buffer).into()),
        ];
        let group = self.build.bind(gpu, &own)?;
        let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
            label: Some("cull hidden, late"),
            ..Default::default()
        });
        pass.set_pipeline(&self.build.pipeline);
        pass.set_bind_group(OWN_GROUP, &group, &[]);
        let mut source = PyramidLevel {
            offset: 0,
            size: size.into(),
        };
        let mut source_kind = DepthPyramidSource::SceneDepth;
        for target in DepthPyramid::of_picture(size).levels {
            let constants = DepthPyramidBuildPushConstants {
                source_offset: source.offset,
                target_offset: target.offset,
                source_size: source.size,
                target_size: target.size,
                source: source_kind,
                padding0: [0; 1],
            };
            let [x, y] = target.size.map(|side| side.div_ceil(8));
            pass.set_immediates(0, bytemuck::bytes_of(&constants));
            pass.dispatch_workgroups(x, y, 1);
            source = target;
            source_kind = DepthPyramidSource::PreviousLevel;
        }
        self.record_cull(gpu, &mut pass, shared, culling, OCCLUSION_PHASE_LATE)
    }

    fn record_cull(
        &self,
        gpu: &Gpu,
        pass: &mut wgpu::ComputePass<'_>,
        shared: &SharedGroups,
        culling: &Culling,
        phase: u32,
    ) -> Result<()> {
        let [draws, counts] = culling.lists();
        let own: [(_, BindResource<'_>); 6] = [
            ("DepthPyramid", (&self.pyramid.buffer).into()),
            ("Count", counts.into()),
            ("Indirect", draws.into()),
            ("Params", (&self.params.buffer).into()),
            ("Hidden", (&self.hidden.buffer).into()),
            ("Stats", (&self.counts).into()),
        ];
        let group = self.cull.bind(gpu, &own)?;
        shared.set_for_computing(pass, &self.cull);
        pass.set_bind_group(OWN_GROUP, &group, &[]);
        pass.set_immediates(0, bytemuck::bytes_of(&OcclusionCullPushConstants { phase }));
        pass.dispatch_workgroups(culling.instance_count().div_ceil(64), 1, 1);
        Ok(())
    }

    /// Of the last frame that ran it. Waits for that frame.
    pub fn read_counts(&self, gpu: &Gpu) -> Result<OcclusionCounts> {
        let bytes = gpu.read_buffer(&self.counts)?;
        let count = |place| bytemuck::pod_read_unaligned(&bytes[place as usize * 4..][..4]);
        Ok(OcclusionCounts {
            hidden: count(OCCLUSION_STAT_OCCLUDED),
            came_into_sight: count(OCCLUSION_STAT_LATE_DRAWN),
        })
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn a_depth_pyramid_ends_in_one_texel() {
        let pyramid = DepthPyramid::of_picture((5, 3));
        let levels: Vec<_> = pyramid.levels.iter().map(|l| (l.offset, l.size)).collect();
        assert_eq!(levels, [(0, [3, 2]), (6, [2, 1]), (8, [1, 1])]);
        assert_eq!(pyramid.texels, 9);
        assert_eq!(DepthPyramid::of_picture((1, 1)).levels.len(), 1);
    }
}
