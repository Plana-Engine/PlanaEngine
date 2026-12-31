//! What the rays of a frame can hit: a structure for each mesh and one over all objects.

use std::collections::hash_map::Entry;
use std::ops::Range;

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{
    BindResource, Gpu, Pipeline, RayInstance, RayMesh, RayMeshMotion, RayScene, RayTriangles,
};
use rustc_hash::FxHashMap;

use crate::geometry::Geometry;
use crate::gpu_types::{
    GpuInstanceData, INSTANCE_FLAG_ALPHA_BLEND, INSTANCE_FLAG_ALPHA_MASK,
    INSTANCE_FLAG_CAST_SHADOW, INSTANCE_FLAG_DEFORMED, INSTANCE_FLAG_LIGHT_SOURCE,
    INSTANCE_FLAG_PARTICLE, RAY_MASK_LIGHT_SOURCE, RAY_MASK_MOVING, RAY_MASK_SHADOW_CASTER,
    RAY_MASK_SHADOW_CASTER_NO_LIGHT_SOURCE, RAY_MASK_STATIC,
};
use crate::instances::{Instances, ParticleMeshes};

const FRAMES_BEFORE_RELEASE: u64 = 60;
/// Of what is about to come into the picture. A fast graphics card builds this many in about half a millisecond.
const TRIANGLES_AHEAD_PER_FRAME: u32 = 16 * 1024;
/// Between two searches for meshes that nothing uses.
const FRAMES_BETWEEN_SEARCHES: u64 = 16;
/// In the shaders.
pub const GROUP: u32 = 4;

/// The same triangles share a structure, wherever their objects stand.
#[derive(Clone, Copy, PartialEq, Eq, Hash)]
struct Part {
    first_index: u32,
    index_count: u32,
    cut_out: bool,
    deformed: bool,
}

impl Part {
    fn new(instance: &GpuInstanceData) -> Self {
        Self {
            first_index: instance.first_index,
            index_count: instance.index_count,
            cut_out: instance.flags & INSTANCE_FLAG_ALPHA_MASK != 0,
            deformed: is_deformed(instance),
        }
    }
    fn of_triangles(triangles: &RayTriangles) -> Self {
        Self {
            first_index: triangles.first_index,
            index_count: triangles.index_count,
            cut_out: !triangles.opaque,
            deformed: false,
        }
    }
}

struct KnownMesh {
    mesh: RayMesh,
    last_used_frame: u64,
    /// It is new, or its vertices moved.
    to_build: bool,
}

impl KnownMesh {
    fn new(
        gpu: &Gpu,
        triangles: Vec<RayTriangles>,
        motion: RayMeshMotion,
        frame: u64,
    ) -> Result<Self> {
        Ok(Self {
            mesh: RayMesh::new(gpu, triangles, motion)?,
            last_used_frame: frame,
            to_build: true,
        })
    }
    fn is_unused(&self, frame: u64) -> bool {
        self.last_used_frame + FRAMES_BEFORE_RELEASE < frame
    }
}

fn triangles_of(part: &GpuInstanceData, vertex_count: u32) -> RayTriangles {
    RayTriangles {
        first_vertex: part.base_vertex as u32,
        vertex_count,
        first_index: part.first_index,
        index_count: part.index_count,
        opaque: part.flags & INSTANCE_FLAG_ALPHA_MASK == 0,
    }
}

/// Characters with the same parts each take a structure of their own, as they stand in different poses.
#[derive(Default)]
struct KnownMeshes {
    meshes: Vec<KnownMesh>,
    taken: usize,
}

/// What the group of the rays was made from.
#[derive(PartialEq)]
struct GroupSource {
    layout: wgpu::BindGroupLayout,
    scene_capacity: u32,
    vertices: wgpu::Buffer,
    indices: wgpu::Buffer,
}

pub struct SceneRays {
    scene: RayScene,
    /// Kept while it fits: making it takes longer than recording a pass.
    group: Option<(GroupSource, wgpu::BindGroup)>,
    /// Of things that keep their shape, which are most of a scene.
    rigid: FxHashMap<Part, KnownMesh>,
    has_new_rigid: bool,
    /// Of characters and of particles.
    meshes: FxHashMap<Vec<Part>, KnownMeshes>,
    /// The memory for the list of the next frame.
    placed: Vec<RayInstance>,
    /// Of each level of detail of the `Instances::particle_meshes`, one after the other.
    pub particle_mesh_addresses: Vec<u64>,
    /// In the last frame, without those that only follow a new pose.
    pub built_count: u32,
    frame: u64,
}

fn is_deformed(instance: &GpuInstanceData) -> bool {
    instance.flags & INSTANCE_FLAG_DEFORMED != 0
}

/// Which rays hit the instance.
fn ray_mask(instance: &GpuInstanceData) -> u8 {
    let light_source = instance.flags & INSTANCE_FLAG_LIGHT_SOURCE != 0;
    let mut mask = if is_deformed(instance) {
        RAY_MASK_MOVING
    } else if light_source {
        RAY_MASK_LIGHT_SOURCE
    } else {
        RAY_MASK_STATIC
    };
    if instance.flags & INSTANCE_FLAG_CAST_SHADOW != 0 {
        mask |= RAY_MASK_SHADOW_CASTER;
        if !light_source {
            mask |= RAY_MASK_SHADOW_CASTER_NO_LIGHT_SOURCE;
        }
    }
    mask as u8
}

/// Only the GPU knows where the particles are: the pass that moves them writes the transform of each living one.
/// They move like characters do, so the rays of light probes pass through them too.
fn hidden_particles<'a>(
    gpu: &'a Gpu,
    particles: &'a ParticleMeshes,
    mesh: &'a RayMesh,
) -> impl Iterator<Item = RayInstance> + 'a {
    const MASK: u32 =
        RAY_MASK_MOVING | RAY_MASK_SHADOW_CASTER | RAY_MASK_SHADOW_CASTER_NO_LIGHT_SOURCE;
    let instances = particles.instances.clone().step_by(particles.part_count);
    instances.map(move |first| RayInstance::hidden(gpu, first as u32, MASK as u8, mesh))
}

fn rows([x, y, z, origin]: [[f32; 4]; 4]) -> [[f32; 4]; 3] {
    std::array::from_fn(|row| [x[row], y[row], z[row], origin[row]])
}

/// Characters are only for rays that `hits_characters`.
fn is_hit(instance: &GpuInstanceData, hits_characters: bool) -> bool {
    instance.flags & (INSTANCE_FLAG_ALPHA_BLEND | INSTANCE_FLAG_PARTICLE) == 0
        && instance.index_count > 0
        && instance.first_copy == u32::MAX
        && (hits_characters || !is_deformed(instance))
}

/// The instances that the rays of light probes hit, with their masks.
pub fn hits_of_probes(instances: &Instances) -> impl Iterator<Item = (u32, u8)> {
    let instances = (0..).zip(&instances.data);
    let hits = instances.filter(|(_, instance)| is_hit(instance, false));
    hits.map(|(index, instance)| (index, ray_mask(instance)))
}

impl SceneRays {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        Ok(Self {
            scene: RayScene::new(gpu)?,
            group: None,
            rigid: FxHashMap::default(),
            has_new_rigid: false,
            meshes: FxHashMap::default(),
            placed: Vec::new(),
            particle_mesh_addresses: Vec::new(),
            built_count: 0,
            frame: 0,
        })
    }

    /// For the shaders that trace, of which `pipeline` is one.
    pub fn group<P>(
        &mut self,
        gpu: &Gpu,
        pipeline: &Pipeline<P>,
        geometry: &Geometry,
    ) -> Result<wgpu::BindGroup> {
        let layout = pipeline.shared_group(GROUP)?;
        let buffers = geometry.mesh_buffers();
        let made_from = GroupSource {
            layout: layout.layout.clone(),
            scene_capacity: self.scene.capacity(),
            vertices: buffers.vertices.clone(),
            indices: buffers.indices.clone(),
        };
        if let Some((known, group)) = &self.group
            && *known == made_from
        {
            return Ok(group.clone());
        }
        let resources = [
            ("Tlas", BindResource::from(self.scene.structure())),
            ("Vertices", buffers.vertices.into()),
            ("Indices", buffers.indices.into()),
        ];
        let group = layout.bind(gpu, "rays", &resources)?;
        self.group = Some((made_from, group.clone()));
        Ok(group)
    }

    /// Particles come first, in the order of `Instances::particle_meshes`.
    pub fn instances(&self) -> &wgpu::Buffer {
        self.scene.instances()
    }

    /// Puts the objects into the scene. Only shadow and reflection rays hit characters, so without them
    /// `hits_characters` saves the work.
    pub fn place(&mut self, gpu: &Gpu, instances: &Instances, hits_characters: bool) -> Result<()> {
        self.frame += 1;
        self.release_unused(gpu);
        let is_hit = |instance: &GpuInstanceData| is_hit(instance, hits_characters);
        // The parts of a character move together, so one structure holds them: hits add the number of the part.
        let share_structure = |a: &GpuInstanceData, b: &GpuInstanceData| {
            [a, b].map(|part| is_hit(part) && is_deformed(part)) == [true; 2]
                && ray_mask(a) == ray_mask(b)
                && a.camera_relative_model == b.camera_relative_model
        };
        self.particle_mesh_addresses.clear();
        let mut placed = std::mem::take(&mut self.placed);
        placed.clear();
        for particles in &instances.particle_meshes {
            let first = particles.instances.start;
            let mut parts = instances.data[first..first + particles.part_count].to_vec();
            for (level, lods) in particles.levels.iter().enumerate() {
                for (part, lod) in parts.iter_mut().zip(lods) {
                    part.first_index = lod.first_index;
                    part.index_count = lod.index_count;
                }
                let vertex_counts: Vec<_> = lods.iter().map(|lod| lod.vertex_count).collect();
                let mesh = self.find_mesh(gpu, &parts, &vertex_counts)?;
                let address = mesh.address();
                if level == 0 {
                    placed.extend(hidden_particles(gpu, particles, mesh));
                }
                self.particle_mesh_addresses.push(address);
            }
        }
        let mut first_instance = 0;
        for parts in instances.data.chunk_by(share_structure) {
            if is_hit(&parts[0]) {
                let vertex_counts = &instances.vertex_counts[first_instance..];
                let mesh = match parts {
                    [part] if !is_deformed(part) => self.find_rigid(gpu, part, vertex_counts[0])?,
                    _ => self.find_mesh(gpu, parts, vertex_counts)?,
                };
                placed.push(RayInstance::new(
                    rows(parts[0].camera_relative_model),
                    first_instance as u32,
                    ray_mask(&parts[0]),
                    mesh,
                ));
            }
            first_instance += parts.len();
        }
        self.prepare(gpu, &instances.coming)?;
        self.scene.place(gpu, &placed);
        self.placed = placed;
        Ok(())
    }

    /// A far mesh for many blocks takes the graphics card milliseconds, too long for the frame that first shows it.
    fn prepare(&mut self, gpu: &Gpu, coming: &[RayTriangles]) -> Result<()> {
        let mut triangles_left = i64::from(TRIANGLES_AHEAD_PER_FRAME);
        for triangles in coming.iter().filter(|part| part.index_count > 0) {
            match self.rigid.entry(Part::of_triangles(triangles)) {
                Entry::Occupied(known) => {
                    let known = known.into_mut();
                    known.last_used_frame = self.frame;
                    self.scene.make_smaller(gpu, &mut known.mesh)?;
                }
                Entry::Vacant(place) if triangles_left > 0 => {
                    triangles_left -= i64::from(triangles.index_count / 3);
                    self.has_new_rigid = true;
                    let motion = RayMeshMotion::Rigid;
                    place.insert(KnownMesh::new(gpu, vec![*triangles], motion, self.frame)?);
                }
                Entry::Vacant(_) => {}
            }
        }
        Ok(())
    }

    /// The commands go to the graphics card right after what `encoder` has recorded until now.
    pub fn build(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        geometry: &Geometry,
    ) -> Result<wgpu::CommandBuffer> {
        let has_new = std::mem::take(&mut self.has_new_rigid);
        let rigid = has_new.then(|| self.rigid.values_mut());
        let others = self.meshes.values_mut();
        let others = others.flat_map(|known| &mut known.meshes);
        let known = rigid.into_iter().flatten().chain(others);
        let to_build: Vec<_> = known
            .filter_map(|known| std::mem::take(&mut known.to_build).then_some(&mut known.mesh))
            .collect();
        let new = to_build.iter().filter(|mesh| !mesh.is_built());
        self.built_count = new.count() as u32;
        self.scene
            .build(gpu, encoder, geometry.mesh_buffers(), to_build)
    }

    fn find_rigid(
        &mut self,
        gpu: &Gpu,
        part: &GpuInstanceData,
        vertex_count: u32,
    ) -> Result<&RayMesh> {
        let known = match self.rigid.entry(Part::new(part)) {
            Entry::Occupied(known) => known.into_mut(),
            Entry::Vacant(place) => {
                self.has_new_rigid = true;
                let triangles = vec![triangles_of(part, vertex_count)];
                let motion = RayMeshMotion::Rigid;
                place.insert(KnownMesh::new(gpu, triangles, motion, self.frame)?)
            }
        };
        known.last_used_frame = self.frame;
        self.scene.make_smaller(gpu, &mut known.mesh)?;
        Ok(&known.mesh)
    }

    fn find_mesh(
        &mut self,
        gpu: &Gpu,
        parts: &[GpuInstanceData],
        vertex_counts: &[u32],
    ) -> Result<&RayMesh> {
        let deformed = is_deformed(&parts[0]);
        let known = self
            .meshes
            .entry(parts.iter().map(Part::new).collect())
            .or_default();
        let place = if deformed { known.taken } else { 0 };
        known.taken += 1;
        if let Some(found) = known.meshes.get_mut(place) {
            found.last_used_frame = self.frame;
            if deformed {
                let first_vertices = parts.iter().map(|part| part.base_vertex as u32);
                found.mesh.move_vertices(first_vertices);
                found.to_build = true;
            }
        } else {
            let triangles = parts
                .iter()
                .zip(vertex_counts)
                .map(|(part, &vertex_count)| triangles_of(part, vertex_count))
                .collect();
            let motion = if deformed {
                RayMeshMotion::Deforming
            } else {
                RayMeshMotion::Rigid
            };
            let new = KnownMesh::new(gpu, triangles, motion, self.frame)?;
            known.meshes.push(new);
        }
        let mesh = &mut known.meshes[place].mesh;
        self.scene.make_smaller(gpu, mesh)?;
        Ok(mesh)
    }

    /// Releases the meshes whose triangles lay at these places among the indices.
    pub fn forget_triangles(&mut self, gpu: &Gpu, freed_indices: &[Range<u32>]) {
        if freed_indices.is_empty() {
            return;
        }
        let is_freed = |part: &Part| {
            let mut freed = freed_indices.iter();
            freed.any(|range| range.contains(&part.first_index))
        };
        let gone = self
            .meshes
            .extract_if(|parts, _| parts.iter().any(is_freed));
        let gone = gone.flat_map(|(_, known)| known.meshes);
        let gone_rigid = self.rigid.extract_if(|part, _| is_freed(part));
        let released: Vec<_> = gone.chain(gone_rigid.map(|(_, known)| known)).collect();
        if !released.is_empty() {
            gpu.release_after_use(released);
        }
    }

    fn release_unused(&mut self, gpu: &Gpu) {
        let is_unused = |known: &mut KnownMesh| known.is_unused(self.frame);
        let mut released = Vec::new();
        if self.frame.is_multiple_of(FRAMES_BETWEEN_SEARCHES) {
            let unused = self.rigid.extract_if(|_, known| is_unused(known));
            released.extend(unused.map(|(_, known)| known));
        }
        self.meshes.retain(|_, known| {
            known.taken = 0;
            released.extend(known.meshes.extract_if(.., is_unused));
            !known.meshes.is_empty()
        });
        if !released.is_empty() {
            gpu.release_after_use(released);
        }
    }
}
