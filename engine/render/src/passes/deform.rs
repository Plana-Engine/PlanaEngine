//! Moves the vertices of characters by their bones and morph targets, so that every later pass and ray reads them like
//! any other mesh.

use std::ops::Range;
use std::sync::Arc;

use plana_core::error::Result;
use plana_core::math::Mat4;
use plana_rhi::OWN_GROUP;
use plana_rhi::wgpu;
use plana_rhi::{ComputePipeline, Gpu, ShaderEntry, StorageBuffer};

use crate::deform_jobs::{DeformJobs, job_sets};
use crate::geometry::Geometry;
use crate::gpu_types::{
    BlendPosesPushConstants, DEFORM_GROUPS_PER_ROW, DeformPushConstants, GpuActiveMorphChannel,
    GpuDeformJob, GpuDeformJobSet, GpuDeformedVertex,
};
use crate::scene::{BonePaletteList, Poses, RenderScene};

pub const GROUP_SIZE: u32 = 64;

/// The poses of a tick stay on the GPU for as long as frames need them.
struct TickPalette {
    list: Option<Arc<BonePaletteList>>,
    matrices: StorageBuffer<Mat4>,
}

pub struct Deform {
    blend_poses: ComputePipeline,
    move_vertices: ComputePipeline,
    tick_palettes: Vec<TickPalette>,
    /// The blended poses of this frame, then those of the last one.
    bones: StorageBuffer<Mat4>,
    jobs: StorageBuffer<GpuDeformJob>,
    job_sets: StorageBuffer<GpuDeformJobSet>,
    morphs: StorageBuffer<GpuActiveMorphChannel>,
    /// What moved vertices need besides an ordinary vertex.
    pub moved: StorageBuffer<GpuDeformedVertex>,
    /// Where the moved vertices lie among all vertices.
    place: Range<u32>,
}

impl Deform {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        let pipeline = |module| gpu.compute_pipeline(&ShaderEntry::new(module, "ComputeMain"));
        Ok(Self {
            blend_poses: pipeline("BlendPoses")?,
            move_vertices: pipeline("DeformMesh")?,
            tick_palettes: Vec::new(),
            bones: StorageBuffer::new(gpu, "bones"),
            jobs: StorageBuffer::new(gpu, "deform jobs"),
            job_sets: StorageBuffer::new(gpu, "deform job sets"),
            morphs: StorageBuffer::new(gpu, "active morphs"),
            moved: StorageBuffer::new(gpu, "moved vertices"),
            place: 0..0,
        })
    }

    /// Room for the moved vertices of this frame. Returns the first.
    pub fn reserve(&mut self, gpu: &Gpu, geometry: &mut Geometry, count: u32) -> Result<u32> {
        if count > self.place.len() as u32 {
            // A crowd that grows by one character a tick does not move every tick.
            let larger = geometry.vertices.allocate(gpu, count + count / 2)?;
            geometry
                .vertices
                .free(std::mem::replace(&mut self.place, larger));
        }
        self.moved.reserve(gpu, count as usize);
        Ok(self.place.start)
    }

    pub fn record(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        geometry: &Geometry,
        scene: &RenderScene,
        work: &DeformJobs,
    ) -> Result<()> {
        let poses = [&scene.poses, &scene.previous_poses];
        let is_needed = |list: &Arc<BonePaletteList>| {
            let lists = poses.iter().copied().flatten();
            lists
                .flat_map(|poses| [&poses.from, &poses.to])
                .any(|needed| Arc::ptr_eq(needed, list))
        };
        for palette in &mut self.tick_palettes {
            if !palette.list.as_ref().is_some_and(is_needed) {
                palette.list = None;
            }
        }
        if work.jobs.is_empty() {
            return Ok(());
        }
        let (sets, group_count) = job_sets(&work.jobs);
        self.jobs.write(gpu, &work.jobs);
        self.job_sets.write(gpu, &sets);
        self.morphs.write(gpu, &work.morphs);
        let count = |poses: &Option<Poses>| poses.as_ref().map_or(0, Poses::matrix_count);
        self.bones
            .reserve(gpu, (count(poses[0]) + count(poses[1])) as usize);

        let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
            label: Some("deform"),
            timestamp_writes: None,
        });
        if let Some(current) = poses[0] {
            self.blend(gpu, &mut pass, current, 0)?;
        }
        if let Some(previous) = poses[1] {
            self.blend(gpu, &mut pass, previous, count(poses[0]))?;
        }
        let group = self.move_vertices.bind(
            gpu,
            &[
                ("BonePalette", (&self.bones.buffer).into()),
                ("JobSet", (&self.job_sets.buffer).into()),
                ("Job", (&self.jobs.buffer).into()),
                ("Vertex", (&geometry.vertices.buffer).into()),
                ("ActiveMorph", (&self.morphs.buffer).into()),
                ("MorphDelta", (&geometry.morph_deltas.buffer).into()),
                ("ExtraVertex", (&geometry.extra_vertices.buffer).into()),
                ("SkinVertex", (&geometry.skin_vertices.buffer).into()),
                ("DeformedVertex", (&self.moved.buffer).into()),
            ],
        )?;
        pass.set_pipeline(&self.move_vertices.pipeline);
        pass.set_bind_group(OWN_GROUP, &group, &[]);
        let constants = DeformPushConstants {
            group_count,
            set_count: sets.len() as u32,
        };
        pass.set_immediates(0, bytemuck::bytes_of(&constants));
        // All jobs at once: wgpu lets each dispatch wait for the one before it when both write the same buffer.
        let rows = group_count.div_ceil(DEFORM_GROUPS_PER_ROW);
        pass.dispatch_workgroups(group_count.min(DEFORM_GROUPS_PER_ROW), rows, 1);
        Ok(())
    }

    /// Poses lie between two ticks. The result goes behind the first `output_base` matrices.
    fn blend(
        &mut self,
        gpu: &Gpu,
        pass: &mut wgpu::ComputePass<'_>,
        poses: &Poses,
        output_base: u32,
    ) -> Result<()> {
        let matrix_count = poses.matrix_count();
        if matrix_count == 0 {
            return Ok(());
        }
        let (from, to) = (
            self.upload_palette(gpu, &poses.from),
            self.upload_palette(gpu, &poses.to),
        );
        let palette = |at: usize| (&self.tick_palettes[at].matrices.buffer).into();
        let group = self.blend_poses.bind(
            gpu,
            &[
                ("From", palette(from)),
                ("To", palette(to)),
                ("Output", (&self.bones.buffer).into()),
            ],
        )?;
        let constants = BlendPosesPushConstants {
            output_base,
            matrix_count,
            alpha: poses.alpha,
        };
        pass.set_pipeline(&self.blend_poses.pipeline);
        pass.set_bind_group(OWN_GROUP, &group, &[]);
        pass.set_immediates(0, bytemuck::bytes_of(&constants));
        pass.dispatch_workgroups(matrix_count.div_ceil(GROUP_SIZE), 1, 1);
        Ok(())
    }

    /// The place of its buffer in `tick_palettes`.
    fn upload_palette(&mut self, gpu: &Gpu, list: &Arc<BonePaletteList>) -> usize {
        let is_same = |palette: &TickPalette| {
            let known = palette.list.as_ref();
            known.is_some_and(|known| Arc::ptr_eq(known, list))
        };
        if let Some(at) = self.tick_palettes.iter().position(is_same) {
            return at;
        }
        let free = self
            .tick_palettes
            .iter()
            .position(|palette| palette.list.is_none());
        let at = free.unwrap_or_else(|| {
            self.tick_palettes.push(TickPalette {
                list: None,
                matrices: StorageBuffer::new(gpu, "bones of a tick"),
            });
            self.tick_palettes.len() - 1
        });
        let palette = &mut self.tick_palettes[at];
        palette.matrices.write(gpu, &list.matrices);
        palette.list = Some(Arc::clone(list));
        at
    }
}
