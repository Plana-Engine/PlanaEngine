//! What rays are traced against: a structure for each mesh, and one over all objects of a scene.

use std::sync::{Arc, OnceLock};

use bytemuck::{Pod, Zeroable};
use plana_core::error::Result;
use wgpu::{AccelerationStructureFlags, AccelerationStructureGeometryFlags, BufferUses};

use crate::device::{Gpu, StorageBuffer};
use crate::vulkan;

/// Triangles in the shared buffers of all meshes.
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub struct RayTriangles {
    pub first_vertex: u32,
    pub vertex_count: u32,
    pub first_index: u32,
    pub index_count: u32,
    /// Otherwise the shader decides at each hit whether the ray goes on.
    pub opaque: bool,
}

/// The buffers that all meshes lie in, with the position at the start of each vertex.
#[derive(Clone, Copy)]
pub struct MeshBuffers<'a> {
    pub vertices: &'a wgpu::Buffer,
    pub vertex_bytes: u64,
    /// Of `u32`.
    pub indices: &'a wgpu::Buffer,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RayMeshMotion {
    Rigid,
    /// Can be refitted.
    Deforming,
}

impl RayMeshMotion {
    pub(crate) fn flags(self) -> AccelerationStructureFlags {
        match self {
            Self::Rigid => {
                AccelerationStructureFlags::PREFER_FAST_TRACE
                    | AccelerationStructureFlags::ALLOW_COMPACTION
            }
            // Refitted every frame, which costs more than its rays would gain from a better structure.
            Self::Deforming => {
                AccelerationStructureFlags::PREFER_FAST_BUILD
                    | AccelerationStructureFlags::ALLOW_UPDATE
            }
        }
    }
}

/// How many bytes a structure needs, which only the graphics card knows, after the build.
pub(crate) struct MeasuredBytes {
    pub buffer: wgpu::Buffer,
    /// Set when the CPU can read the buffer. `None` until it asked for that.
    readable: Option<Arc<OnceLock<()>>>,
}

impl MeasuredBytes {
    fn new(gpu: &Gpu) -> Result<Self> {
        Ok(Self {
            buffer: vulkan::size_buffer(&gpu.device)?,
            readable: None,
        })
    }

    /// Asks at the first call, which must come after the commands of the build were submitted.
    fn read(&mut self) -> Option<u64> {
        let Some(readable) = &self.readable else {
            let readable = Arc::new(OnceLock::new());
            self.readable = Some(Arc::clone(&readable));
            self.buffer
                .map_async(wgpu::MapMode::Read, .., move |mapped| {
                    if mapped.is_ok() {
                        readable.get_or_init(|| ());
                    }
                });
            return None;
        };
        readable.get()?;
        let bytes = self.buffer.get_mapped_range(..).ok()?;
        Some(bytemuck::pod_read_unaligned(&bytes))
    }
}

pub struct RayMesh {
    pub(crate) structure: Arc<vulkan::MeshStructure>,
    pub(crate) triangles: Vec<RayTriangles>,
    pub(crate) motion: RayMeshMotion,
    /// Until it was made smaller.
    pub(crate) measured: Option<MeasuredBytes>,
    bytes: vulkan::StructureBytes,
    pub(crate) is_built: bool,
}

impl RayMesh {
    /// Rays may meet it only after a `RayScene::build` with it.
    pub fn new(gpu: &Gpu, triangles: Vec<RayTriangles>, motion: RayMeshMotion) -> Result<Self> {
        let bytes = vulkan::bytes_of_mesh(&gpu.device, &triangles, motion);
        let is_measured = motion == RayMeshMotion::Rigid;
        let structure = vulkan::MeshStructure::new(&gpu.device, bytes.structure, is_measured)?;
        Ok(Self {
            structure: Arc::new(structure),
            triangles,
            motion,
            measured: is_measured.then(|| MeasuredBytes::new(gpu)).transpose()?,
            bytes,
            is_built: false,
        })
    }

    /// What the last two words of a `RayInstance` hold, for shaders that write one.
    pub fn address(&self) -> u64 {
        self.structure.address
    }

    /// Whether it was in a `RayScene::build`.
    pub fn is_built(&self) -> bool {
        self.is_built
    }

    /// Whether a build only moves the structure to where the vertices are now, far cheaper than a new one.
    fn is_refitted(&self) -> bool {
        self.is_built && self.motion == RayMeshMotion::Deforming
    }

    /// Where the parts lie in this frame, before a refit.
    pub fn move_vertices(&mut self, first_vertices: impl IntoIterator<Item = u32>) {
        for (part, first_vertex) in self.triangles.iter_mut().zip(first_vertices) {
            part.first_vertex = first_vertex;
        }
    }
}

impl RayTriangles {
    pub(crate) fn flags(&self) -> AccelerationStructureGeometryFlags {
        if self.opaque {
            AccelerationStructureGeometryFlags::OPAQUE
        } else {
            AccelerationStructureGeometryFlags::empty()
        }
    }
}

/// An object as the graphics card reads it, so shaders can write it too.
#[repr(C)]
#[derive(Clone, Copy, Debug, Pod, Zeroable)]
pub struct RayInstance {
    /// Three rows of four.
    pub transform: [[f32; 4]; 3],
    index_and_mask: u32,
    offset_and_flags: u32,
    mesh_address: u64,
}

impl RayInstance {
    /// Shaders get `index` from a hit. A ray meets the object if it shares a bit with `mask`.
    pub fn new(transform: [[f32; 4]; 3], index: u32, mask: u8, mesh: &RayMesh) -> Self {
        const BOTH_SIDES: u32 = 1;
        Self {
            transform,
            index_and_mask: (index & 0x00FF_FFFF) | u32::from(mask) << 24,
            offset_and_flags: BOTH_SIDES << 24,
            mesh_address: mesh.address(),
        }
    }

    /// No ray meets it until a shader has written its transform.
    pub fn hidden(gpu: &Gpu, index: u32, mask: u8, mesh: &RayMesh) -> Self {
        // Mesa's software driver numbers such instances but leaves out their data, and a ray to them crashes.
        const FAR_AWAY_AND_TINY: [[f32; 4]; 3] = [
            [1e-3, 0.0, 0.0, 0.0],
            [0.0, 1e-3, 0.0, -1e5],
            [0.0, 0.0, 1e-3, 0.0],
        ];
        let transform = match gpu.adapter.device_type {
            wgpu::DeviceType::Cpu => FAR_AWAY_AND_TINY,
            _ => [[f32::NAN, 0.0, 0.0, 0.0], [0.0; 4], [0.0; 4]],
        };
        Self::new(transform, index, mask, mesh)
    }
}

const MOST_COPIES_AT_ONCE: usize = 64;
/// More structures than fit into this are built one group after the other.
const SCRATCH_BYTES_AT_ONCE: u64 = 32 * 1024 * 1024;
/// More than any graphics card asks for.
const SCRATCH_ALIGNMENT_BYTES: u64 = 256;

pub struct RayScene {
    structure: wgpu::Tlas,
    capacity: u32,
    scratch_bytes: u64,
    instances: StorageBuffer<RayInstance>,
    instance_count: u32,
    scratch: wgpu::Buffer,
    /// For the next `build`.
    copies: Vec<vulkan::SmallerCopy>,
    /// Of the last `build`.
    made_copies: Vec<vulkan::SmallerCopy>,
}

fn scene_structure(gpu: &Gpu, capacity: u32) -> wgpu::Tlas {
    gpu.device.create_tlas(&wgpu::CreateTlasDescriptor {
        label: Some("ray scene"),
        max_instances: capacity,
        flags: vulkan::SCENE_FLAGS,
        update_mode: wgpu::AccelerationStructureUpdateMode::Build,
    })
}

impl RayScene {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        let capacity = 256;
        let scratch_bytes = vulkan::scratch_bytes_of_scene(&gpu.device, capacity);
        Ok(Self {
            structure: scene_structure(gpu, capacity),
            capacity,
            scratch_bytes,
            instances: StorageBuffer::with_usage(
                gpu,
                "ray instances",
                wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::TLAS_INPUT,
            ),
            instance_count: 0,
            scratch: vulkan::scratch_buffer(&gpu.device, scratch_bytes)?,
            copies: Vec::new(),
            made_copies: Vec::new(),
        })
    }

    pub fn structure(&self) -> &wgpu::Tlas {
        &self.structure
    }

    /// How many objects fit in. When it changes, `structure` is another one.
    pub fn capacity(&self) -> u32 {
        self.capacity
    }

    /// Shaders may write transforms and meshes into it between `place` and `build`.
    pub fn instances(&self) -> &wgpu::Buffer {
        &self.instances.buffer
    }

    /// Moves a rigid mesh into less memory once the graphics card has told how much it needs. Its address changes, so
    /// this comes before the `RayInstance`s of the frame.
    pub fn make_smaller(&mut self, gpu: &Gpu, mesh: &mut RayMesh) -> Result<()> {
        if !mesh.is_built || self.copies.len() >= MOST_COPIES_AT_ONCE {
            return Ok(());
        }
        let Some(bytes) = mesh.measured.as_mut().and_then(MeasuredBytes::read) else {
            return Ok(());
        };
        mesh.measured = None;
        let to = Arc::new(vulkan::MeshStructure::new(&gpu.device, bytes, false)?);
        let from = std::mem::replace(&mut mesh.structure, Arc::clone(&to));
        self.copies.push(vulkan::SmallerCopy { from, to });
        Ok(())
    }

    /// The objects of the next `build`. Their meshes must live until they are given to `Gpu::release_after_use`.
    pub fn place(&mut self, gpu: &Gpu, instances: &[RayInstance]) {
        if !self.made_copies.is_empty() {
            gpu.release_after_use(std::mem::take(&mut self.made_copies));
        }
        self.instance_count = instances.len() as u32;
        if self.instance_count > self.capacity {
            self.capacity = self.instance_count.next_power_of_two();
            let larger = scene_structure(gpu, self.capacity);
            gpu.release_after_use(std::mem::replace(&mut self.structure, larger));
            self.scratch_bytes = vulkan::scratch_bytes_of_scene(&gpu.device, self.capacity);
        }
        self.instances.write(gpu, instances);
    }

    /// To be submitted right after what `encoder` has recorded until now.
    pub fn build(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        buffers: MeshBuffers<'_>,
        meshes: Vec<&mut RayMesh>,
    ) -> Result<wgpu::CommandBuffer> {
        let measured = |mesh: &&mut RayMesh| Some(mesh.measured.as_ref()?.buffer.clone());
        let sizes: Vec<_> = meshes.iter().filter_map(measured).collect();
        let (groups, group_bytes) = in_groups(meshes);
        let wanted_bytes = group_bytes.max(self.scratch_bytes);
        if wanted_bytes > self.scratch.size() {
            let scratch = vulkan::scratch_buffer(&gpu.device, wanted_bytes)?;
            gpu.release_after_use(std::mem::replace(&mut self.scratch, scratch));
        }
        let mesh_input = BufferUses::BOTTOM_LEVEL_ACCELERATION_STRUCTURE_INPUT;
        let scene_input = BufferUses::TOP_LEVEL_ACCELERATION_STRUCTURE_INPUT;
        let transitions = [
            (buffers.vertices, mesh_input),
            (buffers.indices, mesh_input),
            (&self.instances.buffer, scene_input),
        ];
        let sizes = sizes.iter().map(|size| (size, BufferUses::COPY_DST));
        encoder.transition_resources(
            transitions
                .into_iter()
                .chain(sizes)
                .map(|(buffer, state)| wgpu::BufferTransition { buffer, state }),
            std::iter::empty(),
        );
        let commands = vulkan::build_ray_scene(
            &gpu.device,
            buffers,
            &self.copies,
            groups,
            vulkan::SceneBuild {
                structure: &mut self.structure,
                instances: &self.instances.buffer,
                instance_count: self.instance_count,
            },
            &self.scratch,
        );
        self.made_copies.append(&mut self.copies);
        Ok(commands)
    }
}

/// Shares out the scratch memory. Returns also how much of it the largest group needs.
fn in_groups(meshes: Vec<&mut RayMesh>) -> (Vec<Vec<vulkan::MeshBuild<'_>>>, u64) {
    let mut groups: Vec<Vec<vulkan::MeshBuild<'_>>> = Vec::new();
    let (mut used_bytes, mut largest_bytes) = (0, 0);
    for mesh in meshes {
        let refits = mesh.is_refitted();
        let bytes = if refits {
            mesh.bytes.scratch_of_refit
        } else {
            mesh.bytes.scratch_of_build
        }
        .next_multiple_of(SCRATCH_ALIGNMENT_BYTES);
        if groups.is_empty() || used_bytes + bytes > SCRATCH_BYTES_AT_ONCE {
            groups.push(Vec::new());
            used_bytes = 0;
        }
        if let Some(group) = groups.last_mut() {
            group.push(vulkan::MeshBuild {
                mesh,
                refits,
                scratch_offset: used_bytes,
            });
        }
        used_bytes += bytes;
        largest_bytes = largest_bytes.max(used_bytes);
    }
    (groups, largest_bytes)
}
