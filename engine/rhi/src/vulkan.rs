//! The only place that talks to Vulkan. wgpu cannot refit what rays are traced against, or build it from objects that a
//! shader has placed, and takes SPIR-V as it is only on the caller's word.
#![allow(unsafe_code)]

use std::borrow::Cow;
use std::mem::ManuallyDrop;
use std::ops::Deref;
use std::sync::Arc;

use plana_core::error::{Error, ErrorCode, Result};
use wgpu::hal::api::Vulkan;
use wgpu::hal::{
    self, AccelerationStructureBuildMode, AccelerationStructureEntries, AccelerationStructureUses,
    CommandEncoder as _, Device as _,
};
use wgpu::{AccelerationStructureFlags, BufferUses};

use crate::rays::{MeshBuffers, RayMesh, RayMeshMotion, RayTriangles};
use crate::reflection::EntryPoint;

fn device_lost(error: impl std::fmt::Display) -> Error {
    Error::new(
        ErrorCode::DeviceLost,
        format!("The graphics device could not be opened: {error}"),
    )
}

pub fn open_device(
    adapter: &wgpu::Adapter,
    description: wgpu::DeviceDescriptor<'_>,
) -> Result<(wgpu::Device, wgpu::Queue)> {
    // SAFETY: ray queries, the one experimental feature, only run on structures that wgpu or this file has built.
    let experimental_features = unsafe { wgpu::ExperimentalFeatures::enabled() };
    pollster::block_on(adapter.request_device(&wgpu::DeviceDescriptor {
        experimental_features,
        ..description
    }))
    .map_err(device_lost)
}

/// Of the graphics card itself, or of what it shares with the CPU.
pub fn device_memory_bytes(adapter: &wgpu::Adapter) -> u64 {
    /// `VK_MEMORY_HEAP_DEVICE_LOCAL_BIT`
    const DEVICE_LOCAL: u32 = 1;
    // SAFETY: only asks for sizes.
    let heaps = unsafe {
        adapter.as_hal::<Vulkan>().map(|adapter| {
            let instance = adapter.shared_instance().raw_instance();
            instance.get_physical_device_memory_properties(adapter.raw_physical_device())
        })
    };
    let sizes = heaps.iter().flat_map(|heaps| {
        let heaps = &heaps.memory_heaps[..heaps.memory_heap_count as usize];
        heaps
            .iter()
            .filter(|heap| heap.flags.as_raw() & DEVICE_LOCAL != 0)
            .map(|heap| heap.size)
    });
    sizes.max().unwrap_or(u64::MAX)
}

/// `saved` is what `PipelineCache::get_data` gave in an earlier run, or empty.
pub fn create_pipeline_cache(device: &wgpu::Device, saved: &[u8]) -> wgpu::PipelineCache {
    // SAFETY: the file is only taken when its hash says that it is whole, and wgpu refuses the data of another graphics
    // card or driver.
    unsafe {
        device.create_pipeline_cache(&wgpu::PipelineCacheDescriptor {
            label: Some("pipelines"),
            data: (!saved.is_empty()).then_some(saved),
            fallback: true,
        })
    }
}

pub fn create_shader_module(
    device: &wgpu::Device,
    label: &str,
    spirv: &[u32],
    entry_points: &[EntryPoint],
) -> wgpu::ShaderModule {
    let entry_points: Vec<_> = entry_points
        .iter()
        .map(|entry| wgpu::PassthroughShaderEntryPoint {
            name: Cow::Borrowed(entry.name.as_str()),
            workgroup_size: entry.group_size,
        })
        .collect();
    // SAFETY: the words come from the Slang compiler, and `pipelines` makes the layouts from the same build.
    unsafe {
        device.create_shader_module_passthrough(wgpu::ShaderModuleDescriptorPassthrough {
            label: Some(label),
            entry_points: entry_points.into(),
            spirv: Some(Cow::Borrowed(spirv)),
            ..Default::default()
        })
    }
}

type HalBuffer = <Vulkan as hal::Api>::Buffer;

pub const SCENE_FLAGS: AccelerationStructureFlags = AccelerationStructureFlags::PREFER_FAST_TRACE;

#[derive(Clone, Copy)]
pub struct StructureBytes {
    pub structure: u64,
    pub scratch_of_build: u64,
    pub scratch_of_refit: u64,
}

/// What rays are traced against for one mesh. Nothing on the graphics card may use it any more when it is dropped.
pub struct MeshStructure {
    raw: ManuallyDrop<<Vulkan as hal::Api>::AccelerationStructure>,
    device: wgpu::Device,
    pub address: u64,
}

impl MeshStructure {
    /// With `is_measured`, a build tells how small a copy can be.
    pub fn new(device: &wgpu::Device, bytes: u64, is_measured: bool) -> Result<Self> {
        let description = hal::AccelerationStructureDescriptor {
            label: Some("ray mesh"),
            size: bytes,
            format: hal::AccelerationStructureFormat::BottomLevel,
            allow_compaction: is_measured,
        };
        // SAFETY: the structure is made on the device that it is kept with.
        let (raw, address) = unsafe {
            let device = device
                .as_hal::<Vulkan>()
                .ok_or_else(|| device_lost("it is not a Vulkan device"))?;
            let raw = device
                .create_acceleration_structure(&description)
                .map_err(device_lost)?;
            let address = device.get_acceleration_structure_device_address(&raw);
            (raw, address)
        };
        Ok(Self {
            raw: ManuallyDrop::new(raw),
            device: device.clone(),
            address,
        })
    }
}

impl Drop for MeshStructure {
    fn drop(&mut self) {
        // SAFETY: it was made on this device, and by the promise of the type nothing uses it. Nothing here takes it before.
        unsafe {
            if let Some(device) = self.device.as_hal::<Vulkan>() {
                device.destroy_acceleration_structure(ManuallyDrop::take(&mut self.raw));
            }
        }
    }
}

/// A copy without the room that a build leaves empty.
pub struct SmallerCopy {
    pub from: Arc<MeshStructure>,
    pub to: Arc<MeshStructure>,
}

pub struct MeshBuild<'a> {
    pub mesh: &'a mut RayMesh,
    /// Only for a mesh that is built and that deforms.
    pub refits: bool,
    pub scratch_offset: u64,
}

pub struct SceneBuild<'a> {
    pub structure: &'a mut wgpu::Tlas,
    pub instances: &'a wgpu::Buffer,
    pub instance_count: u32,
}

/// The buffers with the size of a vertex, or nothing to ask for sizes only.
type HalMeshBuffers<'a> = Option<(&'a HalBuffer, u64, &'a HalBuffer)>;

fn mesh_entries<'a>(
    parts: &[RayTriangles],
    buffers: HalMeshBuffers<'a>,
) -> AccelerationStructureEntries<'a, HalBuffer> {
    let triangles = parts
        .iter()
        .map(|part| hal::AccelerationStructureTriangles {
            vertex_buffer: buffers.map(|(vertices, ..)| vertices),
            vertex_format: wgpu::VertexFormat::Float32x3,
            first_vertex: part.first_vertex,
            // Goes to Vulkan as the highest index.
            vertex_count: part.vertex_count.saturating_sub(1),
            vertex_stride: buffers.map_or(12, |(_, bytes, _)| bytes),
            indices: Some(hal::AccelerationStructureTriangleIndices {
                format: wgpu::IndexFormat::Uint32,
                buffer: buffers.map(|(.., indices)| indices),
                offset: part.first_index * size_of::<u32>() as u32,
                count: part.index_count,
            }),
            transform: None,
            flags: part.flags(),
        })
        .collect();
    AccelerationStructureEntries::Triangles(triangles)
}

fn scene_entries(
    instances: Option<&HalBuffer>,
    count: u32,
) -> AccelerationStructureEntries<'_, HalBuffer> {
    AccelerationStructureEntries::Instances(hal::AccelerationStructureInstances {
        buffer: instances,
        offset: 0,
        count,
    })
}

fn structure_bytes(
    device: &wgpu::Device,
    entries: &AccelerationStructureEntries<'_, HalBuffer>,
    flags: AccelerationStructureFlags,
) -> StructureBytes {
    let description = hal::GetAccelerationStructureBuildSizesDescriptor { entries, flags };
    // SAFETY: only asks for sizes.
    let sizes = unsafe {
        device
            .as_hal::<Vulkan>()
            .map(|device| device.get_acceleration_structure_build_sizes(&description))
            .unwrap_or_default()
    };
    StructureBytes {
        structure: sizes.acceleration_structure_size,
        scratch_of_build: sizes.build_scratch_size,
        scratch_of_refit: sizes.update_scratch_size,
    }
}

pub fn bytes_of_mesh(
    device: &wgpu::Device,
    parts: &[RayTriangles],
    motion: RayMeshMotion,
) -> StructureBytes {
    structure_bytes(device, &mesh_entries(parts, None), motion.flags())
}

pub fn scratch_bytes_of_scene(device: &wgpu::Device, instances: u32) -> u64 {
    structure_bytes(device, &scene_entries(None, instances), SCENE_FLAGS).scratch_of_build
}

/// Memory that only `build_ray_scene` uses.
pub fn scratch_buffer(device: &wgpu::Device, bytes: u64) -> Result<wgpu::Buffer> {
    let uses = BufferUses::ACCELERATION_STRUCTURE_SCRATCH;
    let usage = wgpu::BufferUsages::empty();
    buffer_written_here(device, "ray scene scratch", bytes, (uses, usage))
}

/// For the bytes that a structure needs, which `build_ray_scene` writes.
pub fn size_buffer(device: &wgpu::Device) -> Result<wgpu::Buffer> {
    let uses = BufferUses::COPY_DST | BufferUses::MAP_READ;
    let usage = wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ;
    let bytes = size_of::<u64>() as u64;
    buffer_written_here(device, "ray mesh size", bytes, (uses, usage))
}

/// wgpu puts zeros into a buffer that it did not see written. It takes this one as written.
fn buffer_written_here(
    device: &wgpu::Device,
    label: &str,
    bytes: u64,
    (uses, usage): (BufferUses, wgpu::BufferUsages),
) -> Result<wgpu::Buffer> {
    let label = Some(label);
    // SAFETY: the buffer is made on this device with these usages and handed over at once. It is read only after
    // `build_ray_scene` has written it.
    unsafe {
        let (buffer, _) = device
            .as_hal::<Vulkan>()
            .ok_or_else(|| device_lost("it is not a Vulkan device"))?
            .create_buffer(&hal::BufferDescriptor {
                label,
                size: bytes,
                usage: uses,
                memory_flags: hal::MemoryFlags::empty(),
            })
            .map_err(device_lost)?;
        Ok(device.create_buffer_from_hal::<Vulkan>(
            buffer,
            &wgpu::BufferDescriptor {
                label,
                size: bytes,
                usage,
                mapped_at_creation: false,
            },
        ))
    }
}

const fn wait(
    from: AccelerationStructureUses,
    to: AccelerationStructureUses,
) -> hal::AccelerationStructureBarrier {
    hal::AccelerationStructureBarrier {
        usage: hal::StateTransition { from, to },
    }
}

/// What wgpu holds a lock for as long as its guard lives, and it allows one at a time.
///
/// # Safety
///
/// Nothing may destroy the object that the guard is for while the reference is in use.
unsafe fn without_guard<'a, T: 'a>(guard: Option<impl Deref<Target = T>>) -> &'a T {
    let Some(guard) = guard else {
        unreachable!("the engine opens Vulkan devices only");
    };
    let object: *const T = &raw const *guard;
    // SAFETY: the caller keeps the object alive, and it does not move while it lives.
    unsafe { &*object }
}

/// Makes the copies, builds the meshes, one group after the other, and then the scene over them.
pub fn build_ray_scene(
    device: &wgpu::Device,
    buffers: MeshBuffers<'_>,
    copies: &[SmallerCopy],
    mut groups: Vec<Vec<MeshBuild<'_>>>,
    scene: SceneBuild<'_>,
    scratch: &wgpu::Buffer,
) -> wgpu::CommandBuffer {
    const WRITTEN: AccelerationStructureUses = AccelerationStructureUses::BUILD_OUTPUT;
    const BUILT_FROM: AccelerationStructureUses =
        AccelerationStructureUses::BUILD_INPUT.union(WRITTEN);
    const TRACED: AccelerationStructureUses = AccelerationStructureUses::SHADER_INPUT;

    let mut encoder = device.create_command_encoder(&wgpu::CommandEncoderDescriptor {
        label: Some("ray scene"),
    });
    // SAFETY: `RayScene::build` has made the buffers ready for what happens here, gives each mesh its own part of the scratch
    // buffer and refits only what is built. Its caller submits this right after. The borrows keep every object alive
    // until here. The waits keep apart what earlier commands and the groups do. wgpu is told below what was built.
    unsafe {
        let vertices = without_guard(buffers.vertices.as_hal::<Vulkan>());
        let indices = without_guard(buffers.indices.as_hal::<Vulkan>());
        let instances = without_guard(scene.instances.as_hal::<Vulkan>());
        let scratch = without_guard(scratch.as_hal::<Vulkan>());
        let top = without_guard(scene.structure.as_hal::<Vulkan>());
        let mesh_buffers = Some((vertices, buffers.vertex_bytes, indices));
        let groups_of_sources: Vec<Vec<_>> = groups
            .iter_mut()
            .map(|group| {
                let sources = group.iter_mut().map(|part| {
                    let entries = mesh_entries(&part.mesh.triangles, mesh_buffers);
                    let structure = &*part.mesh.structure.raw;
                    let measured = part.mesh.measured.as_ref();
                    let size = measured.map(|size| without_guard(size.buffer.as_hal::<Vulkan>()));
                    (entries, structure, size, &*part)
                });
                sources.collect()
            })
            .collect();
        encoder.as_hal_mut::<Vulkan, _, _>(|encoder| {
            let Some(encoder) = encoder else { return };
            encoder.place_acceleration_structure_barrier(wait(BUILT_FROM | TRACED, BUILT_FROM));
            for copy in copies {
                encoder.copy_acceleration_structure_to_acceleration_structure(
                    &copy.from.raw,
                    &copy.to.raw,
                    wgpu::wgt::AccelerationStructureCopy::Compact,
                );
            }
            if !copies.is_empty() {
                encoder.place_acceleration_structure_barrier(wait(WRITTEN, BUILT_FROM));
            }
            for sources in &groups_of_sources {
                let builds = sources.iter().map(|(entries, structure, _, part)| {
                    let (mode, source) = if part.refits {
                        (AccelerationStructureBuildMode::Update, Some(*structure))
                    } else {
                        (AccelerationStructureBuildMode::Build, None)
                    };
                    hal::BuildAccelerationStructureDescriptor {
                        entries,
                        mode,
                        flags: part.mesh.motion.flags(),
                        source_acceleration_structure: source,
                        destination_acceleration_structure: *structure,
                        scratch_buffer: scratch,
                        scratch_buffer_offset: part.scratch_offset,
                    }
                });
                encoder.build_acceleration_structures(sources.len() as u32, builds);
                encoder.place_acceleration_structure_barrier(wait(WRITTEN, BUILT_FROM));
            }
            for (_, structure, size, _) in groups_of_sources.iter().flatten() {
                if let Some(size) = size {
                    encoder.read_acceleration_structure_compact_size(structure, size);
                }
            }
            let entries = scene_entries(Some(instances), scene.instance_count);
            let build = hal::BuildAccelerationStructureDescriptor {
                entries: &entries,
                mode: AccelerationStructureBuildMode::Build,
                flags: SCENE_FLAGS,
                source_acceleration_structure: None,
                destination_acceleration_structure: top,
                scratch_buffer: scratch,
                scratch_buffer_offset: 0,
            };
            encoder.build_acceleration_structures(1, [build]);
            encoder.place_acceleration_structure_barrier(wait(WRITTEN, TRACED));
        });
        encoder.mark_acceleration_structures_built([], [&*scene.structure]);
    }
    for part in groups.iter_mut().flatten() {
        part.mesh.is_built = true;
    }
    encoder.finish()
}
