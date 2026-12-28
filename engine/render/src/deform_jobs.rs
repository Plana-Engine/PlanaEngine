//! Which vertices bones and morph targets move in a frame. The GPU does the work: see passes/deform.rs.

use std::ops::Range;

use plana_asset::format::vertex_flag;
use plana_asset::mesh::Mesh;

use crate::geometry::MeshPart;
use crate::gpu_types::{
    GpuActiveMorphChannel, GpuDeformJob, GpuDeformJobSet,
};
use crate::passes::deform::GROUP_SIZE;
use crate::scene::{MorphWeight, Poses, RenderScene, SceneObject};

/// The bones of an object in the matrices of the frame: those of this frame, then those of the last one.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct Pose {
    first_bone: u32,
    previous_first_bone: u32,
    bone_count: u32,
}

impl Pose {
    /// None for a part without bones.
    pub fn of(object: &SceneObject, part: &MeshPart, scene: &RenderScene) -> Option<Self> {
        let bones = object.bones?;
        let matrix_count = scene.poses.as_ref().map_or(0, Poses::matrix_count);
        let has_bones = part.vertex_flags & vertex_flag::HAS_SKINNING != 0
            && bones.count > 0
            && bones.offset + bones.count <= matrix_count;
        has_bones.then(|| Self {
            first_bone: bones.offset,
            previous_first_bone: bones
                .previous_offset
                .map_or(bones.offset, |offset| matrix_count + offset),
            bone_count: bones.count,
        })
    }
}

const MIN_MORPH_WEIGHT: f32 = 1.0e-4;

fn find_morph_target(source: &MorphWeight, mesh: &Mesh) -> Option<u32> {
    let names = &mesh.morph_names;
    let named = names
        .iter()
        .position(|name| !source.target_name.is_empty() && *name == source.target_name);
    let target = named.map(|at| at as u32).or(source.target_index)?;
    (target < mesh.header.morph_target_count).then_some(target)
}

/// The weights that the mesh has by itself, with those of the scene written over them.
fn active_morphs(mesh: &Mesh, scene_weights: &[MorphWeight]) -> Vec<GpuActiveMorphChannel> {
    let target_count = mesh.header.morph_target_count as usize;
    let mut active: Vec<_> = (0..)
        .zip(mesh.default_morph_weights.iter().take(target_count))
        .filter(|(_, weight)| weight.is_finite())
        .map(|(target_index, &weight)| GpuActiveMorphChannel {
            target_index,
            weight,
            previous_weight: weight,
            ..Default::default()
        })
        .collect();
    for source in scene_weights {
        let Some(target_index) = find_morph_target(source, mesh) else {
            continue;
        };
        if !source.weight.is_finite() || !source.previous_weight.is_finite() {
            continue;
        }
        let channel = GpuActiveMorphChannel {
            target_index,
            weight: source.weight.clamp(-2.0, 2.0),
            previous_weight: source.previous_weight.clamp(-2.0, 2.0),
            ..Default::default()
        };
        match active
            .iter_mut()
            .find(|known| known.target_index == target_index)
        {
            Some(known) => *known = channel,
            None => active.push(channel),
        }
    }
    active.retain(|channel| {
        channel.weight.abs() > MIN_MORPH_WEIGHT || channel.previous_weight.abs() > MIN_MORPH_WEIGHT
    });
    active
}

#[derive(Default)]
pub struct DeformJobs {
    pub jobs: Vec<GpuDeformJob>,
    pub morphs: Vec<GpuActiveMorphChannel>,
    pub vertex_count: u32,
    /// Where the vertices of the sea go, which a pass of its own moves.
    pub sea_vertex_base: Option<u32>,
    /// The same for the snow on the ground.
    pub snow_vertex_base: Option<u32>,
}

/// A mesh of many small parts is moved at once when its vertices lie next to each other.
fn continues(previous: &GpuDeformJob, next: &GpuDeformJob) -> bool {
    let count = previous.vertex_count;
    let expected = GpuDeformJob {
        source_vertex_base: previous.source_vertex_base + count,
        deformed_vertex_base: previous.deformed_vertex_base + count,
        vertex_count: next.vertex_count,
        extra_vertex_base: if next.has_outline_normal == 0 {
            next.extra_vertex_base
        } else {
            previous.extra_vertex_base + count
        },
        skin_vertex_base: if next.bone_count == 0 {
            next.skin_vertex_base
        } else {
            previous.skin_vertex_base + count
        },
        ..*previous
    };
    let expected = if next.active_morph_count == 0 {
        GpuDeformJob {
            morph_delta_base: next.morph_delta_base,
            morph_vertex_stride: next.morph_vertex_stride,
            active_morph_offset: next.active_morph_offset,
            ..expected
        }
    } else {
        GpuDeformJob {
            morph_delta_base: previous.morph_delta_base + count,
            ..expected
        }
    };
    *next == expected
}

/// Tells the shader which workgroup moves which vertices. Returns also how many workgroups there are.
pub fn job_sets(jobs: &[GpuDeformJob]) -> (Vec<GpuDeformJobSet>, u32) {
    let groups_of = |job: &GpuDeformJob| job.vertex_count.div_ceil(GROUP_SIZE);
    let mut sets = Vec::new();
    let (mut first_group, mut first_job) = (0, 0);
    for same_size in jobs.chunk_by(|a, b| groups_of(a) == groups_of(b)) {
        let groups_per_job = groups_of(&same_size[0]);
        let job_count = same_size.len() as u32;
        if groups_per_job > 0 {
            sets.push(GpuDeformJobSet {
                first_group,
                groups_per_job,
                first_job,
            });
        }
        first_group += groups_per_job * job_count;
        first_job += job_count;
    }
    (sets, first_group)
}

impl DeformJobs {
    /// The active morph targets of an object, the same for all parts of its mesh.
    pub fn add_morphs(&mut self, mesh: &Mesh, scene_weights: &[MorphWeight]) -> Range<u32> {
        let first = self.morphs.len() as u32;
        self.morphs.extend(active_morphs(mesh, scene_weights));
        first..self.morphs.len() as u32
    }

    /// Returns the place of the moved vertices among those of the frame.
    pub fn add(
        &mut self,
        part: &MeshPart,
        vertex_count: u32,
        pose: Option<Pose>,
        morphs: Range<u32>,
    ) -> u32 {
        const OUTLINE_NORMAL: u32 = vertex_flag::HAS_EXTRA_STREAM | vertex_flag::HAS_OUTLINE_NORMAL;
        let place = self.vertex_count;
        let mut job = GpuDeformJob {
            source_vertex_base: part.base_vertex,
            deformed_vertex_base: place,
            vertex_count,
            extra_vertex_base: part.extra_vertex_base,
            has_outline_normal: u32::from(part.vertex_flags & OUTLINE_NORMAL == OUTLINE_NORMAL),
            morph_delta_base: part.morph.delta_base,
            morph_vertex_stride: part.morph.vertex_stride,
            active_morph_offset: morphs.start,
            active_morph_count: morphs.len() as u32,
            ..Default::default()
        };
        if let Some(pose) = pose {
            job.skin_vertex_base = part.skin_vertex_base;
            job.bone_palette_offset = pose.first_bone;
            job.previous_bone_palette_offset = pose.previous_first_bone;
            job.bone_count = pose.bone_count;
        }
        self.vertex_count += vertex_count;
        match self.jobs.last_mut() {
            Some(last) if continues(last, &job) => last.vertex_count += vertex_count,
            _ => self.jobs.push(job),
        }
        place
    }

    /// Room for vertices that a pass of its own makes. Returns their place among those of the frame.
    pub fn add_room(&mut self, vertex_count: u32) -> u32 {
        let place = self.vertex_count;
        self.vertex_count += vertex_count;
        place
    }

    /// Gives the moved vertices their place in the vertex buffer. Jobs of the same size stand together afterwards.
    pub fn place(&mut self, first_vertex: u32) {
        for job in &mut self.jobs {
            job.output_vertex_base = first_vertex + job.deformed_vertex_base;
        }
        self.jobs.sort_by_key(|job| job.vertex_count);
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn every_job_gets_workgroups_for_all_its_vertices() {
        let jobs = [0, 1, 64, 65, 128, 1000].map(|vertex_count| GpuDeformJob {
            vertex_count,
            ..Default::default()
        });
        let (sets, group_count) = job_sets(&jobs);
        let sets: Vec<_> = sets
            .iter()
            .map(|set| (set.first_group, set.groups_per_job, set.first_job))
            .collect();
        assert_eq!(sets, [(0, 1, 1), (2, 2, 3), (6, 16, 5)]);
        assert_eq!(group_count, 22);
    }
}
