//! The only place that talks to Vulkan. wgpu cannot turn on `scalarBlockLayout`, which gives the shaders the memory
//! layout of Rust's `repr(C)`, and takes SPIR-V as it is only on the caller's word. It also cannot refit what rays are
//! traced against, or build it from objects that a shader has placed.
#![allow(unsafe_code)]

use std::borrow::Cow;
use std::ops::Deref;

use ash::vk;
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
    mut description: wgpu::DeviceDescriptor<'_>,
) -> Result<(wgpu::Device, wgpu::Queue)> {
    let mut layout =
        vk::PhysicalDeviceScalarBlockLayoutFeatures::default().scalar_block_layout(true);
    // SAFETY: the callback only adds a feature, which every desktop driver has supported since Vulkan 1.2, and the
    // device goes to the adapter that opened it, with the same features and limits. Ray queries, the one experimental
    // feature, only run on structures that wgpu or this file has built.
    unsafe {
        description.experimental_features = wgpu::ExperimentalFeatures::enabled();
        let opened = adapter
            .as_hal::<Vulkan>()
            .ok_or_else(|| device_lost("it is not a Vulkan device"))?
            .open_with_callback(
                description.required_features,
                &description.required_limits,
                &description.memory_hints,
                Some(Box::new(|arguments| {
                    *arguments.create_info = arguments.create_info.push_next(&mut layout);
                })),
            )
            .map_err(device_lost)?;
        adapter
            .create_device_from_hal(opened, &description)
            .map_err(device_lost)
    }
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
pub struct ScratchBytes {
    pub build: u64,
    pub refit: u64,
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

fn scratch_bytes(
    device: &wgpu::Device,
    entries: &AccelerationStructureEntries<'_, HalBuffer>,
    flags: AccelerationStructureFlags,
) -> ScratchBytes {
    let description = hal::GetAccelerationStructureBuildSizesDescriptor { entries, flags };
    // SAFETY: only asks for sizes.
    let sizes = unsafe {
        device
            .as_hal::<Vulkan>()
            .map(|device| device.get_acceleration_structure_build_sizes(&description))
    };
    sizes.map_or(ScratchBytes { build: 0, refit: 0 }, |sizes| ScratchBytes {
        build: sizes.build_scratch_size,
        refit: sizes.update_scratch_size,
    })
}

pub fn scratch_bytes_of_mesh(
    device: &wgpu::Device,
    parts: &[RayTriangles],
    motion: RayMeshMotion,
) -> ScratchBytes {
    scratch_bytes(device, &mesh_entries(parts, None), motion.flags())
}

pub fn scratch_bytes_of_scene(device: &wgpu::Device, instances: u32) -> u64 {
    scratch_bytes(device, &scene_entries(None, instances), SCENE_FLAGS).build
}

/// Memory that only `build_ray_scene` uses.
pub fn scratch_buffer(device: &wgpu::Device, bytes: u64) -> Result<wgpu::Buffer> {
    let label = Some("ray scene scratch");
    // SAFETY: the buffer is made on this device and handed over at once. No wgpu call can use it, as it has no usages.
    unsafe {
        let (buffer, _) = device
            .as_hal::<Vulkan>()
            .ok_or_else(|| device_lost("it is not a Vulkan device"))?
            .create_buffer(&hal::BufferDescriptor {
                label,
                size: bytes,
                usage: BufferUses::ACCELERATION_STRUCTURE_SCRATCH,
                memory_flags: hal::MemoryFlags::empty(),
            })
            .map_err(device_lost)?;
        Ok(device.create_buffer_from_hal::<Vulkan>(
            buffer,
            &wgpu::BufferDescriptor {
                label,
                size: bytes,
                usage: wgpu::BufferUsages::empty(),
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

/// Builds the meshes, one group after the other, and then the scene over them.
pub fn build_ray_scene(
    device: &wgpu::Device,
    buffers: MeshBuffers<'_>,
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
    // SAFETY: `RayScene::build` has made the buffers ready to be read, gives each mesh its own part of the scratch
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
                    let structure = without_guard(part.mesh.structure.as_hal::<Vulkan>());
                    (entries, structure, &*part)
                });
                sources.collect()
            })
            .collect();
        encoder.as_hal_mut::<Vulkan, _, _>(|encoder| {
            let Some(encoder) = encoder else { return };
            encoder.place_acceleration_structure_barrier(wait(BUILT_FROM | TRACED, BUILT_FROM));
            for sources in &groups_of_sources {
                let builds = sources.iter().map(|(entries, structure, part)| {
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
        let meshes = groups.iter().flatten().map(|part| &part.mesh.structure);
        encoder.mark_acceleration_structures_built(meshes, [&*scene.structure]);
    }
    for part in groups.iter_mut().flatten() {
        part.mesh.is_built = true;
    }
    encoder.finish()
}
