//! The same frame straight on Vulkan 1.3, the way the engine's RHI does it: dynamic rendering, synchronization2,
//! one descriptor set per kind, one queue, two frames in flight, persistently mapped frame data.
use crate::gpu::{Kind, Mode};
use crate::scene::{DrawCommand, Frame, PARTICLE_BYTES, ParticleSetup, Rays, SHADOW_SIZE, SKINNED, SPANS, Scene, TIMES};
use ash::{Device, vk};

const FRAMES: usize = 2;
type Res<T> = Result<T, vk::Result>;

struct Buffer {
    raw: vk::Buffer,
    size: u64,
    mapped: *mut u8,
}
#[derive(Clone, Copy)]
struct Target {
    image: vk::Image,
    view: vk::ImageView,
    aspect: vk::ImageAspectFlags,
    extent: vk::Extent2D,
}
struct View {
    cull: vk::Pipeline,
    cull_sets: [vk::DescriptorSet; FRAMES],
    draw_sets: [vk::DescriptorSet; FRAMES],
    draws: Buffer,
    counts: Option<Buffer>,
}
struct Structure {
    raw: vk::AccelerationStructureKHR,
    address: u64,
    scratch: Buffer,
}
/// Moves the particles and writes their transforms into the list of all objects.
struct Particles {
    pipeline: vk::Pipeline,
    layout: vk::PipelineLayout,
    /// One per list in `Traced::records`.
    sets: [vk::DescriptorSet; FRAMES],
    count: u32,
}
struct Traced {
    rays: Rays,
    particles: Option<Particles>,
    api: ash::khr::acceleration_structure::Device,
    layout: vk::PipelineLayout,
    set: vk::DescriptorSet,
    top: Structure,
    bottoms: Vec<Structure>,
    skinned: Vec<Structure>,
    records: Vec<Buffer>,
    /// Transform, mesh.
    objects: Vec<([f32; 12], usize)>,
    vertices: u64,
    indices: u64,
    character: crate::scene::Mesh,
}
struct Slot {
    pool: vk::CommandPool,
    command: vk::CommandBuffer,
    fence: vk::Fence,
    queries: vk::QueryPool,
    used: bool,
}

pub struct Renderer {
    _entry: ash::Entry,
    _instance: ash::Instance,
    device: Device,
    memory: vk::PhysicalDeviceMemoryProperties,
    queue: vk::Queue,
    period: f32,
    pub adapter: String,
    mode: Mode,
    slots: Vec<Slot>,
    frame_index: usize,
    frames: Vec<Buffer>,
    vertices: Buffer,
    indices: Buffer,
    template: Buffer,
    camera: View,
    light: View,
    all_sets: [vk::DescriptorSet; FRAMES],
    cull_layout: vk::PipelineLayout,
    surface_layout: vk::PipelineLayout,
    input_layout: vk::PipelineLayout,
    shadow_pipeline: vk::Pipeline,
    depth_pipeline: vk::Pipeline,
    surface_pipeline: vk::Pipeline,
    sky_pipeline: vk::Pipeline,
    occlusion_pipeline: vk::Pipeline,
    output_pipeline: vk::Pipeline,
    surface_sets: Vec<vk::DescriptorSet>,
    depth_set: vk::DescriptorSet,
    hdr_set: vk::DescriptorSet,
    traced: Option<Traced>,
    shadow: Target,
    depth: Target,
    occlusion: Target,
    hdr: Target,
    output: Target,
    readback: Buffer,
    direct: Vec<DrawCommand>,
    mesh_count: u32,
}

struct Maker<'a> {
    device: &'a Device,
    memory: vk::PhysicalDeviceMemoryProperties,
    pool: vk::DescriptorPool,
    addresses: bool,
}

impl Maker<'_> {
    fn memory_type(&self, bits: u32, wanted: vk::MemoryPropertyFlags) -> u32 {
        (0..self.memory.memory_type_count)
            .find(|&i| bits & (1 << i) != 0 && self.memory.memory_types[i as usize].property_flags.contains(wanted))
            .expect("no such memory")
    }
    unsafe fn buffer(&self, size: usize, usage: vk::BufferUsageFlags, host: bool) -> Res<Buffer> {
        unsafe {
            let usage = if self.addresses { usage | vk::BufferUsageFlags::SHADER_DEVICE_ADDRESS } else { usage };
            let info = vk::BufferCreateInfo::default().size(size as u64).usage(usage | vk::BufferUsageFlags::TRANSFER_DST);
            let raw = self.device.create_buffer(&info, None)?;
            let need = self.device.get_buffer_memory_requirements(raw);
            let wanted = if host {
                vk::MemoryPropertyFlags::HOST_VISIBLE | vk::MemoryPropertyFlags::HOST_COHERENT
            } else {
                vk::MemoryPropertyFlags::DEVICE_LOCAL
            };
            let mut info = vk::MemoryAllocateInfo::default()
                .allocation_size(need.size)
                .memory_type_index(self.memory_type(need.memory_type_bits, wanted));
            let mut flags = vk::MemoryAllocateFlagsInfo::default().flags(vk::MemoryAllocateFlags::DEVICE_ADDRESS);
            if self.addresses {
                info = info.push_next(&mut flags);
            }
            let memory = self.device.allocate_memory(&info, None)?;
            self.device.bind_buffer_memory(raw, memory, 0)?;
            let mapped = if host {
                self.device.map_memory(memory, 0, vk::WHOLE_SIZE, vk::MemoryMapFlags::empty())?.cast()
            } else {
                std::ptr::null_mut()
            };
            Ok(Buffer { raw, size: size as u64, mapped })
        }
    }
    unsafe fn address(&self, buffer: &Buffer) -> u64 {
        unsafe {
            self.device.get_buffer_device_address(&vk::BufferDeviceAddressInfo::default().buffer(buffer.raw))
        }
    }
    unsafe fn structure(
        &self,
        api: &ash::khr::acceleration_structure::Device,
        (geometry, count): (vk::AccelerationStructureGeometryKHR, u32),
        ty: vk::AccelerationStructureTypeKHR,
        flags: vk::BuildAccelerationStructureFlagsKHR,
    ) -> Res<Structure> {
        unsafe {
            let geometries = [geometry];
            let info = build_info(&geometries, ty, flags);
            let mut sizes = Default::default();
            let device = vk::AccelerationStructureBuildTypeKHR::DEVICE;
            api.get_acceleration_structure_build_sizes(device, &info, &[count], &mut sizes);
            let storage = self.buffer(
                sizes.acceleration_structure_size as usize,
                vk::BufferUsageFlags::ACCELERATION_STRUCTURE_STORAGE_KHR,
                false,
            )?;
            let scratch = sizes.build_scratch_size.max(sizes.update_scratch_size) as usize + SCRATCH_ALIGNMENT as usize;
            let info = vk::AccelerationStructureCreateInfoKHR::default().buffer(storage.raw).size(storage.size).ty(ty);
            let raw = api.create_acceleration_structure(&info, None)?;
            let info = vk::AccelerationStructureDeviceAddressInfoKHR::default().acceleration_structure(raw);
            Ok(Structure {
                raw,
                address: api.get_acceleration_structure_device_address(&info),
                scratch: self.buffer(scratch, vk::BufferUsageFlags::STORAGE_BUFFER, false)?,
            })
        }
    }
    unsafe fn image(
        &self,
        (width, height, layers, mips): (u32, u32, u32, u32),
        format: vk::Format,
        usage: vk::ImageUsageFlags,
        array: bool,
    ) -> Res<Target> {
        unsafe {
            let depth = format == vk::Format::D32_SFLOAT;
            let aspect = if depth { vk::ImageAspectFlags::DEPTH } else { vk::ImageAspectFlags::COLOR };
            let info = vk::ImageCreateInfo::default()
                .image_type(vk::ImageType::TYPE_2D)
                .format(format)
                .extent(vk::Extent3D { width, height, depth: 1 })
                .mip_levels(mips)
                .array_layers(layers)
                .samples(vk::SampleCountFlags::TYPE_1)
                .usage(usage | vk::ImageUsageFlags::SAMPLED);
            let image = self.device.create_image(&info, None)?;
            let need = self.device.get_image_memory_requirements(image);
            let mut info = vk::MemoryAllocateInfo::default()
                .allocation_size(need.size)
                .memory_type_index(self.memory_type(need.memory_type_bits, vk::MemoryPropertyFlags::DEVICE_LOCAL));
            let mut flags = vk::MemoryAllocateFlagsInfo::default().flags(vk::MemoryAllocateFlags::DEVICE_ADDRESS);
            if self.addresses && std::env::var_os("TRIAL_IMAGE_ADDRESS").is_some() {
                info = info.push_next(&mut flags);
            }
            self.device.bind_image_memory(image, self.device.allocate_memory(&info, None)?, 0)?;
            let range = vk::ImageSubresourceRange {
                aspect_mask: aspect,
                base_mip_level: 0,
                level_count: mips,
                base_array_layer: 0,
                layer_count: layers,
            };
            let kind = if array { vk::ImageViewType::TYPE_2D_ARRAY } else { vk::ImageViewType::TYPE_2D };
            let info =
                vk::ImageViewCreateInfo::default().image(image).view_type(kind).format(format).subresource_range(range);
            let view = self.device.create_image_view(&info, None)?;
            Ok(Target { image, view, aspect, extent: vk::Extent2D { width, height } })
        }
    }
    unsafe fn set(&self, layout: vk::DescriptorSetLayout) -> Res<vk::DescriptorSet> {
        let layouts = [layout];
        let info = vk::DescriptorSetAllocateInfo::default().descriptor_pool(self.pool).set_layouts(&layouts);
        unsafe { Ok(self.device.allocate_descriptor_sets(&info)?[0]) }
    }
    unsafe fn write_buffer(&self, set: vk::DescriptorSet, binding: u32, ty: vk::DescriptorType, b: &Buffer) {
        let info = [vk::DescriptorBufferInfo { buffer: b.raw, offset: 0, range: vk::WHOLE_SIZE }];
        let write =
            vk::WriteDescriptorSet::default().dst_set(set).dst_binding(binding).descriptor_type(ty).buffer_info(&info);
        unsafe { self.device.update_descriptor_sets(&[write], &[]) }
    }
    unsafe fn write_images(&self, set: vk::DescriptorSet, binding: u32, views: &[vk::ImageView]) {
        let infos: Vec<_> = views
            .iter()
            .map(|&image_view| vk::DescriptorImageInfo {
                sampler: vk::Sampler::null(),
                image_view,
                image_layout: vk::ImageLayout::SHADER_READ_ONLY_OPTIMAL,
            })
            .collect();
        let write = vk::WriteDescriptorSet::default()
            .dst_set(set)
            .dst_binding(binding)
            .descriptor_type(vk::DescriptorType::SAMPLED_IMAGE)
            .image_info(&infos);
        unsafe { self.device.update_descriptor_sets(&[write], &[]) }
    }
    unsafe fn write_sampler(&self, set: vk::DescriptorSet, binding: u32, sampler: vk::Sampler) {
        let info = [vk::DescriptorImageInfo { sampler, ..Default::default() }];
        let write = vk::WriteDescriptorSet::default()
            .dst_set(set)
            .dst_binding(binding)
            .descriptor_type(vk::DescriptorType::SAMPLER)
            .image_info(&info);
        unsafe { self.device.update_descriptor_sets(&[write], &[]) }
    }
    unsafe fn set_layout(&self, types: &[(vk::DescriptorType, u32)]) -> Res<vk::DescriptorSetLayout> {
        let bindings: Vec<_> = types
            .iter()
            .enumerate()
            .map(|(i, &(ty, count))| {
                vk::DescriptorSetLayoutBinding::default()
                    .binding(i as u32)
                    .descriptor_type(ty)
                    .descriptor_count(count)
                    .stage_flags(vk::ShaderStageFlags::ALL)
            })
            .collect();
        unsafe {
            self.device
                .create_descriptor_set_layout(&vk::DescriptorSetLayoutCreateInfo::default().bindings(&bindings), None)
        }
    }
    unsafe fn pipeline_layout(&self, sets: &[vk::DescriptorSetLayout]) -> Res<vk::PipelineLayout> {
        unsafe { self.device.create_pipeline_layout(&vk::PipelineLayoutCreateInfo::default().set_layouts(sets), None) }
    }
    unsafe fn module(&self, words: &[u8]) -> Res<vk::ShaderModule> {
        let words = ash::util::read_spv(&mut std::io::Cursor::new(words)).unwrap();
        unsafe { self.device.create_shader_module(&vk::ShaderModuleCreateInfo::default().code(&words), None) }
    }
}

/// 256 is the most that a driver may ask for.
const SCRATCH_ALIGNMENT: u64 = 256;
const FAST_TRACE: vk::BuildAccelerationStructureFlagsKHR = vk::BuildAccelerationStructureFlagsKHR::PREFER_FAST_TRACE;

fn build_info<'a>(
    geometries: &'a [vk::AccelerationStructureGeometryKHR<'a>],
    ty: vk::AccelerationStructureTypeKHR,
    flags: vk::BuildAccelerationStructureFlagsKHR,
) -> vk::AccelerationStructureBuildGeometryInfoKHR<'a> {
    vk::AccelerationStructureBuildGeometryInfoKHR::default().ty(ty).flags(flags).geometries(geometries)
}

fn triangles(
    vertices: u64,
    indices: u64,
    mesh: &crate::scene::Mesh,
) -> (vk::AccelerationStructureGeometryKHR<'static>, u32) {
    let from = |device_address| vk::DeviceOrHostAddressConstKHR { device_address };
    let triangles = vk::AccelerationStructureGeometryTrianglesDataKHR::default()
        .vertex_format(vk::Format::R32G32B32_SFLOAT)
        .vertex_data(from(vertices + mesh.base_vertex as u64 * 48))
        .vertex_stride(48)
        .max_vertex(mesh.index_count)
        .index_type(vk::IndexType::UINT32)
        .index_data(from(indices + mesh.first_index as u64 * 4));
    let geometry = vk::AccelerationStructureGeometryKHR::default()
        .geometry_type(vk::GeometryTypeKHR::TRIANGLES)
        .geometry(vk::AccelerationStructureGeometryDataKHR { triangles })
        .flags(vk::GeometryFlagsKHR::OPAQUE);
    (geometry, mesh.index_count / 3)
}

fn objects(records: u64, count: usize) -> (vk::AccelerationStructureGeometryKHR<'static>, u32) {
    let instances = vk::AccelerationStructureGeometryInstancesDataKHR::default()
        .data(vk::DeviceOrHostAddressConstKHR { device_address: records });
    let geometry = vk::AccelerationStructureGeometryKHR::default()
        .geometry_type(vk::GeometryTypeKHR::INSTANCES)
        .geometry(vk::AccelerationStructureGeometryDataKHR { instances })
        .flags(vk::GeometryFlagsKHR::OPAQUE);
    (geometry, count as u32)
}

unsafe fn address_of(device: &Device, buffer: &Buffer) -> u64 {
    unsafe { device.get_buffer_device_address(&vk::BufferDeviceAddressInfo::default().buffer(buffer.raw)) }
}

const BUILD: vk::PipelineStageFlags2 = vk::PipelineStageFlags2::ACCELERATION_STRUCTURE_BUILD_KHR;
const BUILD_WRITE: vk::AccessFlags2 = vk::AccessFlags2::ACCELERATION_STRUCTURE_WRITE_KHR;
const BUILD_READ: vk::AccessFlags2 = vk::AccessFlags2::ACCELERATION_STRUCTURE_READ_KHR;

impl Particles {
    unsafe fn record(&self, device: &Device, command: vk::CommandBuffer, slot: usize) {
        let compute = vk::PipelineBindPoint::COMPUTE;
        let shader = vk::PipelineStageFlags2::COMPUTE_SHADER;
        let draws = vk::PipelineStageFlags2::VERTEX_SHADER | vk::PipelineStageFlags2::FRAGMENT_SHADER;
        let (read, write) = (vk::AccessFlags2::SHADER_READ, vk::AccessFlags2::SHADER_WRITE);
        unsafe {
            Traced::barrier(device, command, (shader | draws, write), (shader, read | write));
            device.cmd_bind_pipeline(command, compute, self.pipeline);
            device.cmd_bind_descriptor_sets(command, compute, self.layout, 0, &[self.sets[slot]], &[]);
            device.cmd_dispatch(command, self.count.div_ceil(64), 1, 1);
            Traced::barrier(device, command, (shader, write), (shader | draws | BUILD, read));
        }
    }
}

impl Traced {
    unsafe fn barrier(
        device: &Device,
        command: vk::CommandBuffer,
        from: (vk::PipelineStageFlags2, vk::AccessFlags2),
        to: (vk::PipelineStageFlags2, vk::AccessFlags2),
    ) {
        let one = [vk::MemoryBarrier2::default()
            .src_stage_mask(from.0)
            .src_access_mask(from.1)
            .dst_stage_mask(to.0)
            .dst_access_mask(to.1)];
        unsafe { device.cmd_pipeline_barrier2(command, &vk::DependencyInfo::default().memory_barriers(&one)) }
    }

    unsafe fn build_bottoms(&self, device: &Device, command: vk::CommandBuffer, meshes: &[crate::scene::Mesh]) {
        let work = self.bottoms.iter().zip(meshes).map(|(s, m)| (s, triangles(self.vertices, self.indices, m), FAST_TRACE));
        unsafe { self.build_all(device, command, work.collect(), false) }
    }

    unsafe fn build_characters(&self, device: &Device, command: vk::CommandBuffer, refit: bool) {
        let one = triangles(self.vertices, self.indices, &self.character);
        let flags = character_flags(self.rays);
        unsafe { self.build_all(device, command, self.skinned.iter().map(|s| (s, one, flags)).collect(), refit) }
    }

    unsafe fn build_all(
        &self,
        device: &Device,
        command: vk::CommandBuffer,
        work: Vec<(&Structure, (vk::AccelerationStructureGeometryKHR, u32), vk::BuildAccelerationStructureFlagsKHR)>,
        refit: bool,
    ) {
        unsafe {
            let geometries: Vec<_> = work.iter().map(|w| [w.1.0]).collect();
            let infos: Vec<_> = work
                .iter()
                .zip(&geometries)
                .map(|((s, _, flags), g)| {
                    let scratch = address_of(device, &s.scratch).next_multiple_of(SCRATCH_ALIGNMENT);
                    let info = build_info(g, vk::AccelerationStructureTypeKHR::BOTTOM_LEVEL, *flags)
                        .dst_acceleration_structure(s.raw)
                        .scratch_data(vk::DeviceOrHostAddressKHR { device_address: scratch });
                    if refit {
                        info.mode(vk::BuildAccelerationStructureModeKHR::UPDATE).src_acceleration_structure(s.raw)
                    } else {
                        info
                    }
                })
                .collect();
            let ranges: Vec<_> =
                work.iter().map(|w| [vk::AccelerationStructureBuildRangeInfoKHR::default().primitive_count(w.1.1)]).collect();
            let ranges: Vec<&[_]> = ranges.iter().map(|r| &r[..]).collect();
            self.api.cmd_build_acceleration_structures(command, &infos, &ranges);
        }
    }

    unsafe fn write_records(&self, slot: usize) {
        unsafe {
            let to: *mut vk::AccelerationStructureInstanceKHR = self.records[slot].mapped.cast();
            for (i, (transform, mesh)) in self.objects.iter().enumerate() {
                to.add(i).write(vk::AccelerationStructureInstanceKHR {
                    transform: vk::TransformMatrixKHR { matrix: *transform },
                    instance_custom_index_and_mask: vk::Packed24_8::new(i as u32, 0xFF),
                    instance_shader_binding_table_record_offset_and_flags: vk::Packed24_8::new(
                        0,
                        vk::GeometryInstanceFlagsKHR::TRIANGLE_FACING_CULL_DISABLE.as_raw() as u8,
                    ),
                    acceleration_structure_reference: vk::AccelerationStructureReferenceKHR {
                        device_handle: self.bottoms[*mesh].address,
                    },
                });
            }
        }
    }

    unsafe fn build_top(&self, device: &Device, command: vk::CommandBuffer, slot: usize) {
        unsafe {
            let (geometry, count) = objects(address_of(device, &self.records[slot]), self.objects.len());
            let geometries = [geometry];
            let scratch = address_of(device, &self.top.scratch).next_multiple_of(SCRATCH_ALIGNMENT);
            let info = build_info(&geometries, vk::AccelerationStructureTypeKHR::TOP_LEVEL, FAST_TRACE)
                .dst_acceleration_structure(self.top.raw)
                .scratch_data(vk::DeviceOrHostAddressKHR { device_address: scratch });
            let ranges = [vk::AccelerationStructureBuildRangeInfoKHR::default().primitive_count(count)];
            let using = vk::PipelineStageFlags2::FRAGMENT_SHADER;
            let own = (BUILD, BUILD_READ | BUILD_WRITE);
            Self::barrier(device, command, (BUILD | using, BUILD_WRITE), own);
            self.api.cmd_build_acceleration_structures(command, &[info], &[&ranges]);
            Self::barrier(device, command, (BUILD, BUILD_WRITE), (using, BUILD_READ));
        }
    }

    unsafe fn build(&self, device: &Device, command: vk::CommandBuffer, slot: usize) {
        unsafe {
            if self.rays >= Rays::Skinned {
                Self::barrier(device, command, (BUILD, BUILD_WRITE), (BUILD, BUILD_READ | BUILD_WRITE));
                self.build_characters(device, command, self.rays == Rays::Skinned);
            }
            if self.rays >= Rays::Objects {
                self.build_top(device, command, slot);
            }
        }
    }
}

fn character_flags(rays: Rays) -> vk::BuildAccelerationStructureFlagsKHR {
    let fast = vk::BuildAccelerationStructureFlagsKHR::PREFER_FAST_BUILD;
    if rays == Rays::Skinned { fast | vk::BuildAccelerationStructureFlagsKHR::ALLOW_UPDATE } else { fast }
}

macro_rules! spirv {
    ($kind:expr, $name:literal) => {
        (
            match $kind {
                Kind::Portable => &include_bytes!(concat!("../shaders/portable/", $name, ".spv"))[..],
                Kind::Native => &include_bytes!(concat!("../shaders/bindless/", $name, ".spv"))[..],
            },
            concat!($name, "\0"),
        )
    };
}
macro_rules! ray_spirv {
    ($name:literal) => {
        (&include_bytes!(concat!("../shaders/bindless/", $name, ".spv"))[..], concat!($name, "\0"))
    };
}
type Code = (&'static [u8], &'static str);
fn name_of(code: Code) -> &'static std::ffi::CStr {
    std::ffi::CStr::from_bytes_with_nul(code.1.as_bytes()).unwrap()
}

unsafe fn barrier(
    device: &Device,
    command: vk::CommandBuffer,
    t: &Target,
    from: (vk::ImageLayout, vk::PipelineStageFlags2, vk::AccessFlags2),
    to: (vk::ImageLayout, vk::PipelineStageFlags2, vk::AccessFlags2),
) {
    let one = [vk::ImageMemoryBarrier2::default()
        .image(t.image)
        .old_layout(from.0)
        .new_layout(to.0)
        .src_stage_mask(from.1)
        .src_access_mask(from.2)
        .dst_stage_mask(to.1)
        .dst_access_mask(to.2)
        .subresource_range(vk::ImageSubresourceRange {
            aspect_mask: t.aspect,
            base_mip_level: 0,
            level_count: vk::REMAINING_MIP_LEVELS,
            base_array_layer: 0,
            layer_count: vk::REMAINING_ARRAY_LAYERS,
        })];
    unsafe { device.cmd_pipeline_barrier2(command, &vk::DependencyInfo::default().image_memory_barriers(&one)) }
}

const UNDEFINED: (vk::ImageLayout, vk::PipelineStageFlags2, vk::AccessFlags2) =
    (vk::ImageLayout::UNDEFINED, vk::PipelineStageFlags2::ALL_COMMANDS, vk::AccessFlags2::MEMORY_WRITE);
const SAMPLED: (vk::ImageLayout, vk::PipelineStageFlags2, vk::AccessFlags2) = (
    vk::ImageLayout::SHADER_READ_ONLY_OPTIMAL,
    vk::PipelineStageFlags2::FRAGMENT_SHADER,
    vk::AccessFlags2::SHADER_SAMPLED_READ,
);
const COLOR: (vk::ImageLayout, vk::PipelineStageFlags2, vk::AccessFlags2) = (
    vk::ImageLayout::COLOR_ATTACHMENT_OPTIMAL,
    vk::PipelineStageFlags2::COLOR_ATTACHMENT_OUTPUT,
    vk::AccessFlags2::COLOR_ATTACHMENT_WRITE,
);
const DEPTH_STAGES: vk::PipelineStageFlags2 = vk::PipelineStageFlags2::from_raw(
    vk::PipelineStageFlags2::EARLY_FRAGMENT_TESTS.as_raw() | vk::PipelineStageFlags2::LATE_FRAGMENT_TESTS.as_raw(),
);
const DEPTH: (vk::ImageLayout, vk::PipelineStageFlags2, vk::AccessFlags2) =
    (vk::ImageLayout::DEPTH_ATTACHMENT_OPTIMAL, DEPTH_STAGES, vk::AccessFlags2::DEPTH_STENCIL_ATTACHMENT_WRITE);
const DEPTH_READ: (vk::ImageLayout, vk::PipelineStageFlags2, vk::AccessFlags2) =
    (vk::ImageLayout::DEPTH_ATTACHMENT_OPTIMAL, DEPTH_STAGES, vk::AccessFlags2::DEPTH_STENCIL_ATTACHMENT_READ);
const COPY: (vk::ImageLayout, vk::PipelineStageFlags2, vk::AccessFlags2) =
    (vk::ImageLayout::TRANSFER_SRC_OPTIMAL, vk::PipelineStageFlags2::COPY, vk::AccessFlags2::TRANSFER_READ);
const FILL: (vk::ImageLayout, vk::PipelineStageFlags2, vk::AccessFlags2) =
    (vk::ImageLayout::TRANSFER_DST_OPTIMAL, vk::PipelineStageFlags2::COPY, vk::AccessFlags2::TRANSFER_WRITE);

impl Renderer {
    pub fn new(kind: Kind, mode: Mode, rays: Rays, scene: &Scene, (width, height): (u32, u32)) -> Renderer {
        unsafe { Self::make(kind, mode, rays, scene, width, height).expect("Vulkan") }
    }

    unsafe fn make(kind: Kind, mode: Mode, rays: Rays, scene: &Scene, width: u32, height: u32) -> Res<Renderer> {
        unsafe {
            let entry = ash::Entry::load().expect("no Vulkan loader");
            let app = vk::ApplicationInfo::default().api_version(vk::API_VERSION_1_3);
            let layers: &[*const std::ffi::c_char] =
                if std::env::var_os("TRIAL_VALIDATE").is_some() { &[c"VK_LAYER_KHRONOS_validation".as_ptr()] } else { &[] };
            let info = vk::InstanceCreateInfo::default().application_info(&app).enabled_layer_names(layers);
            let instance = entry.create_instance(&info, None)?;
            let all = instance.enumerate_physical_devices()?;
            let rank = |d: &vk::PhysicalDevice| match instance.get_physical_device_properties(*d).device_type {
                vk::PhysicalDeviceType::DISCRETE_GPU => 0,
                vk::PhysicalDeviceType::INTEGRATED_GPU => 1,
                _ => 2,
            };
            let physical = *all.iter().min_by_key(|d| rank(d)).expect("no GPU");
            let properties = instance.get_physical_device_properties(physical);
            let families = instance.get_physical_device_queue_family_properties(physical);
            let family = families.iter().position(|f| f.queue_flags.contains(vk::QueueFlags::GRAPHICS)).unwrap() as u32;
            let queues = [vk::DeviceQueueCreateInfo::default().queue_family_index(family).queue_priorities(&[1.0])];
            let core = vk::PhysicalDeviceFeatures::default()
                .sampler_anisotropy(true)
                .multi_draw_indirect(true)
                .draw_indirect_first_instance(true);
            let mut v11 = vk::PhysicalDeviceVulkan11Features::default().shader_draw_parameters(true);
            let mut v12 = vk::PhysicalDeviceVulkan12Features::default()
                .draw_indirect_count(true)
                .runtime_descriptor_array(true)
                .shader_sampled_image_array_non_uniform_indexing(true)
                .scalar_block_layout(true)
                .buffer_device_address(rays != Rays::Off)
                .host_query_reset(true);
            let mut v13 = vk::PhysicalDeviceVulkan13Features::default().dynamic_rendering(true).synchronization2(true);
            let info = vk::DeviceCreateInfo::default()
                .queue_create_infos(&queues)
                .enabled_features(&core)
                .push_next(&mut v11)
                .push_next(&mut v12)
                .push_next(&mut v13);
            let mut structures = vk::PhysicalDeviceAccelerationStructureFeaturesKHR::default().acceleration_structure(true);
            let mut queries = vk::PhysicalDeviceRayQueryFeaturesKHR::default().ray_query(true);
            let extensions = [
                ash::khr::acceleration_structure::NAME.as_ptr(),
                ash::khr::ray_query::NAME.as_ptr(),
                ash::khr::deferred_host_operations::NAME.as_ptr(),
            ];
            let info = match rays {
                Rays::Off => info,
                _ => info.enabled_extension_names(&extensions).push_next(&mut structures).push_next(&mut queries),
            };
            let device = instance.create_device(physical, &info, None)?;
            let queue = device.get_device_queue(family, 0);
            let sizes = [
                vk::DescriptorPoolSize { ty: vk::DescriptorType::UNIFORM_BUFFER, descriptor_count: 32 },
                vk::DescriptorPoolSize { ty: vk::DescriptorType::STORAGE_BUFFER, descriptor_count: 64 },
                vk::DescriptorPoolSize { ty: vk::DescriptorType::SAMPLED_IMAGE, descriptor_count: 1024 },
                vk::DescriptorPoolSize { ty: vk::DescriptorType::SAMPLER, descriptor_count: 32 },
                vk::DescriptorPoolSize { ty: vk::DescriptorType::ACCELERATION_STRUCTURE_KHR, descriptor_count: 1 },
            ];
            let sizes = &sizes[..if rays == Rays::Off { 4 } else { 5 }];
            let info = vk::DescriptorPoolCreateInfo::default().max_sets(64).pool_sizes(sizes);
            let make = Maker {
                memory: instance.get_physical_device_memory_properties(physical),
                pool: device.create_descriptor_pool(&info, None)?,
                device: &device,
                addresses: rays != Rays::Off,
            };

            let mut slots = Vec::new();
            for _ in 0..FRAMES {
                let pool = device
                    .create_command_pool(&vk::CommandPoolCreateInfo::default().queue_family_index(family), None)?;
                let info = vk::CommandBufferAllocateInfo::default().command_pool(pool).command_buffer_count(1);
                let queries =
                    vk::QueryPoolCreateInfo::default().query_type(vk::QueryType::TIMESTAMP).query_count(TIMES as u32);
                slots.push(Slot {
                    pool,
                    command: device.allocate_command_buffers(&info)?[0],
                    fence: device.create_fence(&Default::default(), None)?,
                    queries: device.create_query_pool(&queries, None)?,
                    used: false,
                });
            }

            // Uploads
            let mut staging = Vec::new();
            let command = slots[0].command;
            device.begin_command_buffer(command, &Default::default())?;
            let mut upload = |bytes: &[u8]| -> Res<vk::Buffer> {
                let b = make.buffer(bytes.len(), vk::BufferUsageFlags::TRANSFER_SRC, true)?;
                std::ptr::copy_nonoverlapping(bytes.as_ptr(), b.mapped, bytes.len());
                staging.push(b.raw);
                Ok(b.raw)
            };
            let mut filled = |bytes: &[u8], usage| -> Res<Buffer> {
                let to = make.buffer(bytes.len(), usage, false)?;
                let from = upload(bytes)?;
                device.cmd_copy_buffer(command, from, to.raw, &[vk::BufferCopy { size: to.size, ..Default::default() }]);
                Ok(to)
            };
            let storage = vk::BufferUsageFlags::STORAGE_BUFFER;
            let traced_input = match rays {
                Rays::Off => vk::BufferUsageFlags::empty(),
                _ => storage | vk::BufferUsageFlags::ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_KHR,
            };
            let vertices = filled(&scene.vertices, vk::BufferUsageFlags::VERTEX_BUFFER | traced_input)?;
            let indices = filled(&scene.indices, vk::BufferUsageFlags::INDEX_BUFFER | traced_input)?;
            let instances = filled(bytemuck::cast_slice(&scene.instances), storage)?;
            let meshes = filled(bytemuck::cast_slice(&scene.meshes), storage)?;
            let template =
                filled(bytemuck::cast_slice(&scene.instanced_commands()), vk::BufferUsageFlags::TRANSFER_SRC)?;
            let count = scene.instances.len();
            let identity = filled(bytemuck::cast_slice(&(0..count as u32).collect::<Vec<_>>()), storage)?;
            // A buffer cannot be empty.
            let particle_states = filled(&vec![0; scene.particles.max(1) * PARTICLE_BYTES], storage)?;
            let mut textures = Vec::new();
            let mut fill_image = |t: &Target, layer: u32, mips: &[Vec<u8>]| -> Res<()> {
                for (level, bytes) in mips.iter().enumerate() {
                    let region = vk::BufferImageCopy::default()
                        .image_subresource(vk::ImageSubresourceLayers {
                            aspect_mask: t.aspect,
                            mip_level: level as u32,
                            base_array_layer: layer,
                            layer_count: 1,
                        })
                        .image_extent(vk::Extent3D {
                            width: (t.extent.width >> level).max(1),
                            height: (t.extent.height >> level).max(1),
                            depth: 1,
                        });
                    device.cmd_copy_buffer_to_image(command, upload(bytes)?, t.image, FILL.0, &[region]);
                }
                Ok(())
            };
            let mips = scene.image_size.ilog2() + 1;
            let size = scene.image_size;
            let format_of = |k: usize| if k == 0 { vk::Format::R8G8B8A8_SRGB } else { vk::Format::R8G8B8A8_UNORM };
            let done = vk::ImageUsageFlags::TRANSFER_DST;
            if kind == Kind::Native {
                for (i, image) in scene.images.iter().enumerate() {
                    let t = make.image((size, size, 1, mips), format_of(i % 3), done, false)?;
                    barrier(&device, command, &t, UNDEFINED, FILL);
                    fill_image(&t, 0, image)?;
                    barrier(&device, command, &t, FILL, SAMPLED);
                    textures.push(t.view);
                }
            } else {
                for k in 0..3 {
                    let layers = scene.images.len() / 3;
                    let t = make.image((size, size, layers as u32, mips), format_of(k), done, true)?;
                    barrier(&device, command, &t, UNDEFINED, FILL);
                    for l in 0..layers {
                        fill_image(&t, l as u32, &scene.images[l * 3 + k])?;
                    }
                    barrier(&device, command, &t, FILL, SAMPLED);
                    textures.push(t.view);
                }
            }
            let environment = make.image(
                (scene.env[0], scene.env[1], 1, scene.env[2]),
                vk::Format::R16G16B16A16_SFLOAT,
                done,
                false,
            )?;
            barrier(&device, command, &environment, UNDEFINED, FILL);
            fill_image(&environment, 0, &scene.env_mips)?;
            barrier(&device, command, &environment, FILL, SAMPLED);
            device.end_command_buffer(command)?;
            let commands = [command];
            device.queue_submit(queue, &[vk::SubmitInfo::default().command_buffers(&commands)], vk::Fence::null())?;
            device.queue_wait_idle(queue)?;

            // Samplers
            let linear = vk::SamplerCreateInfo::default()
                .mag_filter(vk::Filter::LINEAR)
                .min_filter(vk::Filter::LINEAR)
                .mipmap_mode(vk::SamplerMipmapMode::LINEAR)
                .max_lod(vk::LOD_CLAMP_NONE);
            let edge = vk::SamplerAddressMode::CLAMP_TO_EDGE;
            let surface = device.create_sampler(&linear.anisotropy_enable(scene.anisotropy > 1).max_anisotropy(scene.anisotropy as f32), None)?;
            let clamp = device.create_sampler(&linear.address_mode_v(edge), None)?;
            let compare = linear.address_mode_u(edge).address_mode_v(edge);
            let compare = compare.compare_enable(true).compare_op(vk::CompareOp::LESS_OR_EQUAL);
            let shadow_sampler = device.create_sampler(&compare, None)?;

            // Sets
            let (uniform, image, sampler) =
                (vk::DescriptorType::UNIFORM_BUFFER, vk::DescriptorType::SAMPLED_IMAGE, vk::DescriptorType::SAMPLER);
            let store = vk::DescriptorType::STORAGE_BUFFER;
            let cull_set = make.set_layout(&[(uniform, 1), (store, 1), (store, 1), (store, 1), (store, 1)])?;
            let mut draw_types = vec![(uniform, 1), (store, 1), (store, 1), (sampler, 1), (sampler, 1), (image, 1)];
            if kind == Kind::Portable {
                draw_types.extend([(image, 1); 3]);
            }
            let draw_set = make.set_layout(&draw_types)?;
            let surface_inputs = make.set_layout(&[(image, 1), (sampler, 1), (image, 1)])?;
            let one_input = make.set_layout(&[(image, 1)])?;
            let cull_layout = make.pipeline_layout(&[cull_set])?;
            let mut surface_sets = vec![draw_set, surface_inputs];
            let mut texture_set = None;
            if kind == Kind::Native {
                let layout = make.set_layout(&[(image, textures.len() as u32)])?;
                let set = make.set(layout)?;
                make.write_images(set, 0, &textures);
                surface_sets.push(layout);
                texture_set = Some(set);
            }
            let traced = if rays == Rays::Off {
                None
            } else {
                let api = ash::khr::acceleration_structure::Device::new(&instance, &device);
                let structure = vk::DescriptorType::ACCELERATION_STRUCTURE_KHR;
                let set_layout = make.set_layout(&[(structure, 1), (store, 1), (store, 1), (store, 1)])?;
                let set = make.set(set_layout)?;
                for (binding, b) in [&vertices, &indices, &meshes].into_iter().enumerate() {
                    make.write_buffer(set, 1 + binding as u32, store, b);
                }
                let (from_vertices, from_indices) = (make.address(&vertices), make.address(&indices));
                let bottom = |mesh: &crate::scene::Mesh, flags| {
                    let geometry = triangles(from_vertices, from_indices, mesh);
                    make.structure(&api, geometry, vk::AccelerationStructureTypeKHR::BOTTOM_LEVEL, flags)
                };
                let bottoms = scene.meshes.iter().map(|m| bottom(m, FAST_TRACE)).collect::<Res<Vec<_>>>()?;
                let characters = (0..SKINNED).map(|_| bottom(&scene.meshes[0], character_flags(rays)));
                let skinned = characters.collect::<Res<Vec<_>>>()?;
                let ty = vk::AccelerationStructureTypeKHR::TOP_LEVEL;
                let top = make.structure(&api, objects(0, scene.instances.len()), ty, FAST_TRACE)?;
                let raw = [top.raw];
                let mut info =
                    vk::WriteDescriptorSetAccelerationStructureKHR::default().acceleration_structures(&raw);
                let mut write = vk::WriteDescriptorSet::default().dst_set(set).descriptor_type(structure).push_next(&mut info);
                write.descriptor_count = 1;
                device.update_descriptor_sets(&[write], &[]);
                let bytes = scene.instances.len() * size_of::<vk::AccelerationStructureInstanceKHR>();
                let usage = storage | vk::BufferUsageFlags::ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_KHR;
                let records = (0..FRAMES).map(|_| make.buffer(bytes, usage, true)).collect::<Res<Vec<_>>>()?;
                let particles = if scene.particles == 0 {
                    None
                } else {
                    let layout = make.set_layout(&[(uniform, 1), (store, 1), (store, 1), (store, 1)])?;
                    let setup = make.buffer(size_of::<ParticleSetup>(), vk::BufferUsageFlags::UNIFORM_BUFFER, true)?;
                    setup.mapped.cast::<ParticleSetup>().write(scene.particle_setup());
                    let mut sets = [vk::DescriptorSet::null(); FRAMES];
                    for (set, list) in sets.iter_mut().zip(&records) {
                        *set = make.set(layout)?;
                        make.write_buffer(*set, 0, uniform, &setup);
                        for (binding, b) in [&particle_states, &instances, list].into_iter().enumerate() {
                            make.write_buffer(*set, 1 + binding as u32, store, b);
                        }
                    }
                    let layout = make.pipeline_layout(&[layout])?;
                    let code = ray_spirv!("ParticleMain");
                    let stage = vk::PipelineShaderStageCreateInfo::default()
                        .stage(vk::ShaderStageFlags::COMPUTE)
                        .module(make.module(code.0)?)
                        .name(name_of(code));
                    let info = [vk::ComputePipelineCreateInfo::default().stage(stage).layout(layout)];
                    let pipelines = device.create_compute_pipelines(vk::PipelineCache::null(), &info, None);
                    Some(Particles {
                        pipeline: pipelines.map_err(|e| e.1)?[0],
                        layout,
                        sets,
                        count: scene.particles as u32,
                    })
                };
                let traced = Traced {
                    rays,
                    particles,
                    layout: make.pipeline_layout(&[draw_set, one_input, surface_sets[2], set_layout])?,
                    set,
                    top,
                    bottoms,
                    skinned,
                    records,
                    objects: scene
                        .ray_transforms(properties.device_type == vk::PhysicalDeviceType::CPU)
                        .into_iter()
                        .zip(&scene.instances)
                        .map(|(transform, i)| (transform, i.mesh as usize))
                        .collect(),
                    vertices: from_vertices,
                    indices: from_indices,
                    character: scene.meshes[0],
                    api,
                };
                device.reset_command_pool(slots[0].pool, Default::default())?;
                device.begin_command_buffer(command, &Default::default())?;
                traced.build_bottoms(&device, command, &scene.meshes);
                traced.build_characters(&device, command, false);
                traced.write_records(0);
                traced.build_top(&device, command, 0);
                device.end_command_buffer(command)?;
                device.queue_submit(queue, &[vk::SubmitInfo::default().command_buffers(&commands)], vk::Fence::null())?;
                device.queue_wait_idle(queue)?;
                Some(traced)
            };
            let surface_layout = make.pipeline_layout(&surface_sets)?;
            let input_layout = make.pipeline_layout(&[draw_set, one_input])?;
            let frames = (0..FRAMES)
                .map(|_| make.buffer(size_of::<Frame>(), vk::BufferUsageFlags::UNIFORM_BUFFER, true))
                .collect::<Res<Vec<_>>>()?;
            let make_draw_sets = |visible: &Buffer| -> Res<[vk::DescriptorSet; FRAMES]> {
                let mut sets = [vk::DescriptorSet::null(); FRAMES];
                for (set, frame) in sets.iter_mut().zip(&frames) {
                    *set = make.set(draw_set)?;
                    make.write_buffer(*set, 0, uniform, frame);
                    make.write_buffer(*set, 1, store, &instances);
                    make.write_buffer(*set, 2, store, visible);
                    make.write_sampler(*set, 3, surface);
                    make.write_sampler(*set, 4, clamp);
                    make.write_images(*set, 5, &[environment.view]);
                    if kind == Kind::Portable {
                        (0..3).for_each(|k| make.write_images(*set, 6 + k as u32, &textures[k..k + 1]));
                    }
                }
                Ok(sets)
            };
            let view = |code: Code| -> Res<View> {
                let commands = if kind == Kind::Native { count } else { scene.meshes.len() };
                let usage = storage | vk::BufferUsageFlags::INDIRECT_BUFFER;
                let draws = make.buffer(commands * size_of::<DrawCommand>(), usage, false)?;
                let other = make.buffer(if kind == Kind::Native { 4 } else { count * 4 }, usage, false)?;
                let (out, counts) = if kind == Kind::Native { (&draws, &other) } else { (&other, &draws) };
                let mut cull_sets = [vk::DescriptorSet::null(); FRAMES];
                for (set, frame) in cull_sets.iter_mut().zip(&frames) {
                    *set = make.set(cull_set)?;
                    make.write_buffer(*set, 0, uniform, frame);
                    for (binding, b) in [&instances, &meshes, out, counts].into_iter().enumerate() {
                        make.write_buffer(*set, 1 + binding as u32, store, b);
                    }
                }
                let stage = vk::PipelineShaderStageCreateInfo::default()
                    .stage(vk::ShaderStageFlags::COMPUTE)
                    .module(make.module(code.0)?)
                    .name(name_of(code));
                let info = [vk::ComputePipelineCreateInfo::default().stage(stage).layout(cull_layout)];
                Ok(View {
                    cull: device
                        .create_compute_pipelines(vk::PipelineCache::null(), &info, None)
                        .map_err(|e| e.1)?[0],
                    cull_sets,
                    draw_sets: make_draw_sets(if kind == Kind::Native { &identity } else { out })?,
                    counts: (kind == Kind::Native).then_some(other),
                    draws,
                })
            };
            let camera = view(spirv!(kind, "CullCameraMain"))?;
            let light = view(spirv!(kind, "CullLightMain"))?;
            let all_sets = make_draw_sets(&identity)?;

            // Targets
            let (hdr_format, output_format) = (vk::Format::R16G16B16A16_SFLOAT, vk::Format::R8G8B8A8_UNORM);
            let as_depth = vk::ImageUsageFlags::DEPTH_STENCIL_ATTACHMENT;
            let as_color = vk::ImageUsageFlags::COLOR_ATTACHMENT;
            let light_format = if rays == Rays::Off { vk::Format::R8_UNORM } else { hdr_format };
            let shadow = make.image((SHADOW_SIZE, SHADOW_SIZE, 1, 1), vk::Format::D32_SFLOAT, as_depth, false)?;
            let depth = make.image((width, height, 1, 1), vk::Format::D32_SFLOAT, as_depth, false)?;
            let occlusion = make.image((width, height, 1, 1), light_format, as_color, false)?;
            let hdr = make.image((width, height, 1, 1), hdr_format, as_color, false)?;
            let copied = as_color | vk::ImageUsageFlags::TRANSFER_SRC;
            let output = make.image((width, height, 1, 1), output_format, copied, false)?;
            let surface_set = make.set(surface_inputs)?;
            make.write_images(surface_set, 0, &[shadow.view]);
            make.write_sampler(surface_set, 1, shadow_sampler);
            make.write_images(surface_set, 2, &[occlusion.view]);
            let (depth_set, hdr_set) = (make.set(one_input)?, make.set(one_input)?);
            make.write_images(depth_set, 0, &[depth.view]);
            make.write_images(hdr_set, 0, &[hdr.view]);

            let pipeline = |layout: vk::PipelineLayout,
                            vertex: Code,
                            fragment: Option<(Code, vk::Format)>,
                            attributes: usize,
                            depth: Option<(vk::CompareOp, bool, bool)>|
             -> Res<vk::Pipeline> {
                let mut stages = vec![
                    vk::PipelineShaderStageCreateInfo::default()
                        .stage(vk::ShaderStageFlags::VERTEX)
                        .module(make.module(vertex.0)?)
                        .name(name_of(vertex)),
                ];
                if let Some((code, _)) = fragment {
                    stages.push(
                        vk::PipelineShaderStageCreateInfo::default()
                            .stage(vk::ShaderStageFlags::FRAGMENT)
                            .module(make.module(code.0)?)
                            .name(name_of(code)),
                    );
                }
                let one = |location, format, offset| vk::VertexInputAttributeDescription {
                    location,
                    binding: 0,
                    format,
                    offset,
                };
                let all = [
                    one(0, vk::Format::R32G32B32_SFLOAT, 0),
                    one(1, vk::Format::R32G32B32_SFLOAT, 12),
                    one(2, vk::Format::R32G32_SFLOAT, 40),
                ];
                let binding = [vk::VertexInputBindingDescription { stride: 48, ..Default::default() }];
                let mut input = vk::PipelineVertexInputStateCreateInfo::default();
                if attributes > 0 {
                    input = input
                        .vertex_binding_descriptions(&binding)
                        .vertex_attribute_descriptions(&all[..attributes]);
                }
                let assembly = vk::PipelineInputAssemblyStateCreateInfo::default()
                    .topology(vk::PrimitiveTopology::TRIANGLE_LIST);
                let viewport = vk::PipelineViewportStateCreateInfo::default().viewport_count(1).scissor_count(1);
                let biased = depth.is_some_and(|d| d.2);
                let raster = vk::PipelineRasterizationStateCreateInfo::default()
                    .line_width(1.0)
                    .cull_mode(if attributes > 0 { vk::CullModeFlags::BACK } else { vk::CullModeFlags::NONE })
                    .front_face(vk::FrontFace::COUNTER_CLOCKWISE)
                    .depth_bias_enable(biased)
                    .depth_bias_constant_factor(2.0)
                    .depth_bias_slope_factor(2.0);
                let samples = vk::PipelineMultisampleStateCreateInfo::default()
                    .rasterization_samples(vk::SampleCountFlags::TYPE_1);
                let mut test = vk::PipelineDepthStencilStateCreateInfo::default();
                if let Some((compare, write, _)) = depth {
                    test = test.depth_test_enable(true).depth_write_enable(write).depth_compare_op(compare);
                }
                let blend = [vk::PipelineColorBlendAttachmentState::default()
                    .color_write_mask(vk::ColorComponentFlags::RGBA)];
                let colors = fragment.map(|f| [f.1]);
                let mut rendering = vk::PipelineRenderingCreateInfo::default();
                let mut blending = vk::PipelineColorBlendStateCreateInfo::default();
                if let Some(c) = &colors {
                    rendering = rendering.color_attachment_formats(c);
                    blending = blending.attachments(&blend);
                }
                if depth.is_some() {
                    rendering = rendering.depth_attachment_format(vk::Format::D32_SFLOAT);
                }
                let dynamic = [vk::DynamicState::VIEWPORT, vk::DynamicState::SCISSOR];
                let dynamic = vk::PipelineDynamicStateCreateInfo::default().dynamic_states(&dynamic);
                let info = [vk::GraphicsPipelineCreateInfo::default()
                    .stages(&stages)
                    .vertex_input_state(&input)
                    .input_assembly_state(&assembly)
                    .viewport_state(&viewport)
                    .rasterization_state(&raster)
                    .multisample_state(&samples)
                    .depth_stencil_state(&test)
                    .color_blend_state(&blending)
                    .dynamic_state(&dynamic)
                    .layout(layout)
                    .push_next(&mut rendering)];
                let made = device.create_graphics_pipelines(vk::PipelineCache::null(), &info, None);
                Ok(made.map_err(|e| e.1)?[0])
            };
            let screen = spirv!(kind, "ScreenVertex");
            let ahead = vk::CompareOp::GREATER_OR_EQUAL;
            let shadow_pipeline = pipeline(
                surface_layout,
                spirv!(kind, "ShadowVertex"),
                None,
                1,
                Some((vk::CompareOp::LESS_OR_EQUAL, true, true)),
            )?;
            let depth_pipeline =
                pipeline(surface_layout, spirv!(kind, "DepthVertex"), None, 1, Some((ahead, true, false)))?;
            let surface_pipeline = pipeline(
                surface_layout,
                spirv!(kind, "SurfaceVertex"),
                Some(match rays {
                    Rays::Off => (spirv!(kind, "SurfaceFragment"), hdr_format),
                    _ => (ray_spirv!("SurfaceWithRaysFragment"), hdr_format),
                }),
                3,
                Some((ahead, false, false)),
            )?;
            let sky_pipeline = pipeline(
                surface_layout,
                screen,
                Some((spirv!(kind, "SkyFragment"), hdr_format)),
                0,
                Some((ahead, false, false)),
            )?;
            let occlusion_pipeline = pipeline(
                traced.as_ref().map_or(input_layout, |t| t.layout),
                screen,
                Some(match rays {
                    Rays::Off => (spirv!(kind, "OcclusionFragment"), light_format),
                    _ => (ray_spirv!("LightWithRaysFragment"), light_format),
                }),
                0,
                None,
            )?;
            let output_pipeline =
                pipeline(input_layout, screen, Some((spirv!(kind, "OutputFragment"), output_format)), 0, None)?;
            let readback = make.buffer((width * height * 4) as usize, vk::BufferUsageFlags::empty(), true)?;
            let direct = scene
                .instances
                .iter()
                .enumerate()
                .map(|(i, instance)| {
                    let mesh = &scene.meshes[instance.mesh as usize];
                    DrawCommand {
                        index_count: mesh.index_count,
                        instance_count: 1,
                        first_index: mesh.first_index,
                        base_vertex: mesh.base_vertex,
                        first_instance: i as u32,
                    }
                })
                .collect();
            Ok(Renderer {
                adapter: properties.device_name_as_c_str().unwrap().to_string_lossy().into_owned(),
                period: properties.limits.timestamp_period,
                memory: make.memory,
                mode,
                slots,
                frame_index: 0,
                frames,
                vertices,
                indices,
                template,
                camera,
                light,
                all_sets,
                cull_layout,
                surface_layout,
                input_layout,
                shadow_pipeline,
                depth_pipeline,
                surface_pipeline,
                sky_pipeline,
                occlusion_pipeline,
                output_pipeline,
                surface_sets: std::iter::once(surface_set).chain(texture_set).collect(),
                depth_set,
                hdr_set,
                traced,
                shadow,
                depth,
                occlusion,
                hdr,
                output,
                readback,
                direct,
                mesh_count: scene.meshes.len() as u32,
                _entry: entry,
                _instance: instance,
                device,
                queue,
            })
        }
    }

    unsafe fn draw(&self, command: vk::CommandBuffer, view: &View, slot: usize) {
        let device = &self.device;
        unsafe {
            device.cmd_bind_vertex_buffers(command, 0, &[self.vertices.raw], &[0]);
            device.cmd_bind_index_buffer(command, self.indices.raw, 0, vk::IndexType::UINT32);
            let direct = self.mode == Mode::Direct;
            let sets = [if direct { self.all_sets[slot] } else { view.draw_sets[slot] }];
            let point = vk::PipelineBindPoint::GRAPHICS;
            device.cmd_bind_descriptor_sets(command, point, self.surface_layout, 0, &sets, &[]);
            if direct {
                for d in &self.direct {
                    device.cmd_draw_indexed(command, d.index_count, 1, d.first_index, d.base_vertex, d.first_instance);
                }
                return;
            }
            let stride = size_of::<DrawCommand>() as u32;
            match &view.counts {
                Some(counts) => device.cmd_draw_indexed_indirect_count(
                    command,
                    view.draws.raw,
                    0,
                    counts.raw,
                    0,
                    self.direct.len() as u32,
                    stride,
                ),
                None => device.cmd_draw_indexed_indirect(command, view.draws.raw, 0, self.mesh_count, stride),
            }
        }
    }

    unsafe fn begin(&self, command: vk::CommandBuffer, color: Option<&Target>, depth: Option<(&Target, Option<f32>)>) {
        let extent = color.or(depth.map(|d| d.0)).unwrap().extent;
        let colors: Vec<_> = color
            .iter()
            .map(|t| {
                vk::RenderingAttachmentInfo::default()
                    .image_view(t.view)
                    .image_layout(COLOR.0)
                    .load_op(vk::AttachmentLoadOp::CLEAR)
                    .store_op(vk::AttachmentStoreOp::STORE)
            })
            .collect();
        let area = vk::Rect2D { offset: Default::default(), extent };
        let mut info = vk::RenderingInfo::default().render_area(area).layer_count(1).color_attachments(&colors);
        let attachment = depth.map(|(t, clear)| {
            let depth = clear.unwrap_or(0.0);
            vk::RenderingAttachmentInfo::default()
                .image_view(t.view)
                .image_layout(DEPTH.0)
                .load_op(if clear.is_some() { vk::AttachmentLoadOp::CLEAR } else { vk::AttachmentLoadOp::LOAD })
                .store_op(vk::AttachmentStoreOp::STORE)
                .clear_value(vk::ClearValue { depth_stencil: vk::ClearDepthStencilValue { depth, stencil: 0 } })
        });
        if let Some(a) = &attachment {
            info = info.depth_attachment(a);
        }
        let (w, h) = (extent.width as f32, extent.height as f32);
        // Upside down, so that clip space has y up as in the engine and in wgpu.
        let port = vk::Viewport { x: 0.0, y: h, width: w, height: -h, min_depth: 0.0, max_depth: 1.0 };
        unsafe {
            self.device.cmd_begin_rendering(command, &info);
            self.device.cmd_set_viewport(command, 0, &[port]);
            self.device.cmd_set_scissor(command, 0, &[area]);
        }
    }

    /// Waits until the slot of the next frame is free and returns the GPU milliseconds of the frame that used it:
    /// all of it, building the ray tracing structures, the light pass, the other passes.
    pub fn wait(&mut self) -> Option<[f64; SPANS.len()]> {
        let count = if self.traced.is_some() { TIMES } else { 2 };
        let slot = &mut self.slots[self.frame_index % FRAMES];
        if !std::mem::take(&mut slot.used) {
            return None;
        }
        let mut times = [0u64; TIMES];
        unsafe {
            self.device.wait_for_fences(&[slot.fence], true, u64::MAX).unwrap();
            self.device.reset_fences(&[slot.fence]).unwrap();
            let flags = vk::QueryResultFlags::TYPE_64 | vk::QueryResultFlags::WAIT;
            self.device.get_query_pool_results(slot.queries, 0, &mut times[..count], flags).unwrap();
        }
        let between = |a: usize, b: usize| times[b].saturating_sub(times[a]) as f64 * self.period as f64 / 1e6;
        Some(SPANS.map(|(a, b)| between(a, b)))
    }

    pub fn render(&mut self, frame: &Frame, copy_out: bool) {
        unsafe { self.record(frame, copy_out).expect("Vulkan frame") }
        self.frame_index += 1;
    }

    unsafe fn record(&mut self, frame: &Frame, copy_out: bool) -> Res<()> {
        let index = self.frame_index % FRAMES;
        self.slots[index].used = true;
        let Slot { pool, command, fence, queries, .. } = self.slots[index];
        let device = &self.device;
        unsafe {
            std::ptr::copy_nonoverlapping((frame as *const Frame).cast(), self.frames[index].mapped, size_of::<Frame>());
            device.reset_command_pool(pool, Default::default())?;
            let info = vk::CommandBufferBeginInfo::default().flags(vk::CommandBufferUsageFlags::ONE_TIME_SUBMIT);
            device.begin_command_buffer(command, &info)?;
            device.reset_query_pool(queries, 0, TIMES as u32);
            device.cmd_write_timestamp2(command, vk::PipelineStageFlags2::TOP_OF_PIPE, queries, 0);
            let stamp = |at| {
                if self.traced.is_some() {
                    device.cmd_write_timestamp2(command, vk::PipelineStageFlags2::BOTTOM_OF_PIPE, queries, at);
                }
            };
            if let Some(traced) = &self.traced {
                if traced.rays >= Rays::Objects {
                    traced.write_records(index);
                }
                if let Some(particles) = &traced.particles {
                    particles.record(device, command, index);
                }
                stamp(9);
                traced.build(device, command, index);
            }
            stamp(2);
            let (compute, graphics) = (vk::PipelineBindPoint::COMPUTE, vk::PipelineBindPoint::GRAPHICS);
            let memory = |from: (vk::PipelineStageFlags2, vk::AccessFlags2), to: (vk::PipelineStageFlags2, vk::AccessFlags2)| {
                let one = [vk::MemoryBarrier2::default()
                    .src_stage_mask(from.0)
                    .src_access_mask(from.1)
                    .dst_stage_mask(to.0)
                    .dst_access_mask(to.1)];
                device.cmd_pipeline_barrier2(command, &vk::DependencyInfo::default().memory_barriers(&one));
            };
            let shader = vk::PipelineStageFlags2::COMPUTE_SHADER;
            let read_write = vk::AccessFlags2::SHADER_STORAGE_READ | vk::AccessFlags2::SHADER_STORAGE_WRITE;
            let transfer = (vk::PipelineStageFlags2::ALL_TRANSFER, vk::AccessFlags2::TRANSFER_WRITE);
            let use_draws = (
                vk::PipelineStageFlags2::DRAW_INDIRECT | vk::PipelineStageFlags2::VERTEX_SHADER,
                vk::AccessFlags2::INDIRECT_COMMAND_READ | vk::AccessFlags2::SHADER_STORAGE_READ,
            );
            if self.mode == Mode::Indirect {
                memory(use_draws, transfer);
                for view in [&self.light, &self.camera] {
                    match &view.counts {
                        Some(counts) => device.cmd_fill_buffer(command, counts.raw, 0, 4, 0),
                        None => {
                            let all = vk::BufferCopy { size: self.template.size, ..Default::default() };
                            device.cmd_copy_buffer(command, self.template.raw, view.draws.raw, &[all]);
                        }
                    }
                }
                memory(transfer, (shader, read_write));
                for view in [&self.light, &self.camera] {
                    device.cmd_bind_pipeline(command, compute, view.cull);
                    let sets = [view.cull_sets[index]];
                    device.cmd_bind_descriptor_sets(command, compute, self.cull_layout, 0, &sets, &[]);
                    device.cmd_dispatch(command, (self.direct.len() as u32).div_ceil(64), 1, 1);
                }
                memory((shader, read_write), use_draws);
                stamp(5);
            }

            barrier(device, command, &self.shadow, UNDEFINED, DEPTH);
            barrier(device, command, &self.depth, UNDEFINED, DEPTH);
            self.begin(command, None, Some((&self.shadow, Some(1.0))));
            device.cmd_bind_pipeline(command, graphics, self.shadow_pipeline);
            self.draw(command, &self.light, index);
            device.cmd_end_rendering(command);
            stamp(6);

            self.begin(command, None, Some((&self.depth, Some(0.0))));
            device.cmd_bind_pipeline(command, graphics, self.depth_pipeline);
            self.draw(command, &self.camera, index);
            device.cmd_end_rendering(command);
            stamp(7);

            barrier(device, command, &self.shadow, DEPTH, SAMPLED);
            barrier(device, command, &self.depth, DEPTH, SAMPLED);
            barrier(device, command, &self.occlusion, UNDEFINED, COLOR);
            stamp(3);
            self.begin(command, Some(&self.occlusion), None);
            device.cmd_bind_pipeline(command, graphics, self.occlusion_pipeline);
            let sets = [self.all_sets[index], self.depth_set];
            match &self.traced {
                None => device.cmd_bind_descriptor_sets(command, graphics, self.input_layout, 0, &sets, &[]),
                Some(traced) => {
                    let sets = [sets[0], sets[1], self.surface_sets[1], traced.set];
                    device.cmd_bind_descriptor_sets(command, graphics, traced.layout, 0, &sets, &[]);
                }
            }
            device.cmd_draw(command, 3, 1, 0, 0);
            device.cmd_end_rendering(command);
            stamp(4);

            barrier(device, command, &self.occlusion, COLOR, SAMPLED);
            barrier(device, command, &self.depth, SAMPLED, DEPTH_READ);
            barrier(device, command, &self.hdr, UNDEFINED, COLOR);
            self.begin(command, Some(&self.hdr), Some((&self.depth, None)));
            device.cmd_bind_pipeline(command, graphics, self.surface_pipeline);
            device.cmd_bind_descriptor_sets(command, graphics, self.surface_layout, 1, &self.surface_sets, &[]);
            self.draw(command, &self.camera, index);
            device.cmd_bind_pipeline(command, graphics, self.sky_pipeline);
            device.cmd_draw(command, 3, 1, 0, 0);
            device.cmd_end_rendering(command);
            stamp(8);

            barrier(device, command, &self.hdr, COLOR, SAMPLED);
            barrier(device, command, &self.output, UNDEFINED, COLOR);
            self.begin(command, Some(&self.output), None);
            device.cmd_bind_pipeline(command, graphics, self.output_pipeline);
            let sets = [self.all_sets[index], self.hdr_set];
            device.cmd_bind_descriptor_sets(command, graphics, self.input_layout, 0, &sets, &[]);
            device.cmd_draw(command, 3, 1, 0, 0);
            device.cmd_end_rendering(command);
            device.cmd_write_timestamp2(command, vk::PipelineStageFlags2::BOTTOM_OF_PIPE, queries, 1);
            if copy_out {
                barrier(device, command, &self.output, COLOR, COPY);
                let region = vk::BufferImageCopy::default()
                    .image_subresource(vk::ImageSubresourceLayers {
                        aspect_mask: vk::ImageAspectFlags::COLOR,
                        layer_count: 1,
                        ..Default::default()
                    })
                    .image_extent(self.output.extent.into());
                device.cmd_copy_image_to_buffer(command, self.output.image, COPY.0, self.readback.raw, &[region]);
            }
            device.end_command_buffer(command)?;
            let commands = [vk::CommandBufferSubmitInfo::default().command_buffer(command)];
            device.queue_submit2(self.queue, &[vk::SubmitInfo2::default().command_buffer_infos(&commands)], fence)
        }
    }

    pub fn picture(&mut self, frame: &Frame) -> Vec<u8> {
        self.wait();
        self.render(frame, true);
        unsafe {
            self.device.device_wait_idle().unwrap();
            std::slice::from_raw_parts(self.readback.mapped, self.readback.size as usize).to_vec()
        }
    }

    pub fn memory_mb(&self) -> u64 {
        let local = vk::MemoryHeapFlags::DEVICE_LOCAL;
        self.memory.memory_heaps.iter().filter(|h| h.flags.contains(local)).map(|h| h.size >> 20).max().unwrap_or(0)
    }
}
