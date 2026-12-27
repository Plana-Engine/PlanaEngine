//! The trial renderer on wgpu. `Kind::Portable` uses only what a browser has; `Kind::Native` uses the engine's way:
//! SPIR-V as it is, bindless textures and a draw count written by the GPU.
use crate::scene::{DrawCommand, Frame, Rays, SHADOW_SIZE, SKINNED, Scene, TIMES};
use wgpu::util::DeviceExt;
use wgpu::*;

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Kind {
    Portable,
    Native,
}
#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Mode {
    /// The GPU culls and writes the draws.
    Indirect,
    /// The CPU records one draw per instance in every pass, without culling.
    Direct,
}

pub const NATIVE_FEATURES: Features = Features::TEXTURE_BINDING_ARRAY
    .union(Features::SAMPLED_TEXTURE_AND_STORAGE_BUFFER_ARRAY_NON_UNIFORM_INDEXING)
    .union(Features::MULTI_DRAW_INDIRECT_COUNT)
    .union(Features::PASSTHROUGH_SHADERS);

pub const RAY_FEATURES: Features =
    Features::EXPERIMENTAL_RAY_QUERY.union(Features::TIMESTAMP_QUERY_INSIDE_ENCODERS);

struct Traced {
    rays: Rays,
    set: BindGroup,
    top: Tlas,
    transforms: Vec<[f32; 12]>,
    skinned: Vec<Blas>,
    skinned_size: BlasTriangleGeometrySizeDescriptor,
    vertices: Buffer,
    indices: Buffer,
    keep: bool,
    #[cfg(not(target_arch = "wasm32"))]
    refit: Option<refit::Scratch>,
    #[cfg(not(target_arch = "wasm32"))]
    particles: Option<particles::Particles>,
}

struct View {
    cull: ComputePipeline,
    cull_set: BindGroup,
    draw_set: BindGroup,
    draws: Buffer,
    counts: Buffer,
}

pub struct Renderer {
    pub device: Device,
    pub queue: Queue,
    kind: Kind,
    mode: Mode,
    pub can_draw_indirect: bool,
    frame: Buffer,
    vertices: Buffer,
    indices: Buffer,
    template: Buffer,
    zero: Buffer,
    camera: View,
    light: View,
    all_set: BindGroup,
    shadow_pipeline: RenderPipeline,
    depth_pipeline: RenderPipeline,
    surface_pipeline: RenderPipeline,
    sky_pipeline: RenderPipeline,
    occlusion_pipeline: RenderPipeline,
    output_pipeline: RenderPipeline,
    shadow: TextureView,
    targets: Targets,
    target_layouts: [BindGroupLayout; 3],
    shadow_sampler: Sampler,
    empty: BindGroup,
    bindless: Option<BindGroup>,
    traced: Option<Traced>,
    direct: Vec<DrawCommand>,
    mesh_count: u32,
    timing: Option<Timing>,
    /// Off while the browser still reads the last times.
    pub times_wanted: bool,
}

struct Targets {
    width: u32,
    height: u32,
    depth: TextureView,
    occlusion: TextureView,
    hdr: TextureView,
    occlusion_set: BindGroup,
    surface_set: BindGroup,
    output_set: BindGroup,
}

struct Timing {
    queries: QuerySet,
    resolve: Buffer,
    readback: Vec<Buffer>,
    next: usize,
}

fn target(device: &Device, label: &str, width: u32, height: u32, format: TextureFormat) -> TextureView {
    device
        .create_texture(&TextureDescriptor {
            label: Some(label),
            size: Extent3d { width, height, depth_or_array_layers: 1 },
            mip_level_count: 1,
            sample_count: 1,
            dimension: TextureDimension::D2,
            format,
            usage: TextureUsages::RENDER_ATTACHMENT | TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
            texture_binding_view_dimension: None,
        })
        .create_view(&Default::default())
}

fn upload(queue: &Queue, texture: &Texture, layer: u32, mips: &[Vec<u8>], texel: u32) {
    for (level, bytes) in mips.iter().enumerate() {
        let size = texture.size().mip_level_size(level as u32, TextureDimension::D2);
        queue.write_texture(
            TexelCopyTextureInfo {
                texture,
                mip_level: level as u32,
                origin: Origin3d { x: 0, y: 0, z: layer },
                aspect: TextureAspect::All,
            },
            bytes,
            TexelCopyBufferLayout { offset: 0, bytes_per_row: Some(size.width * texel), rows_per_image: None },
            Extent3d { depth_or_array_layers: 1, ..size },
        );
    }
}

fn entry(binding: u32, visibility: ShaderStages, ty: BindingType) -> BindGroupLayoutEntry {
    BindGroupLayoutEntry { binding, visibility, ty, count: None }
}
fn buffer(ty: BufferBindingType) -> BindingType {
    BindingType::Buffer { ty, has_dynamic_offset: false, min_binding_size: None }
}
fn texture(sample_type: TextureSampleType, view_dimension: TextureViewDimension) -> BindingType {
    BindingType::Texture { sample_type, view_dimension, multisampled: false }
}

macro_rules! shader {
    ($device:expr, $kind:expr, $checks:expr, $name:literal) => {
        match $kind {
            Kind::Portable => {
                let description = ShaderModuleDescriptor {
                    label: Some($name),
                    source: ShaderSource::Wgsl(include_str!(concat!("../shaders/portable/", $name, ".wgsl")).into()),
                };
                // SAFETY: only this trial's own shaders, which stay inside their buffers.
                unsafe { $device.create_shader_module_trusted(description, $checks) }
            }
            Kind::Native => native_shader!($device, $name),
        }
    };
}

#[cfg(target_arch = "wasm32")]
macro_rules! native_shader {
    ($device:expr, $name:literal) => {{
        let _ = &$device;
        unreachable!()
    }};
}
#[cfg(not(target_arch = "wasm32"))]
macro_rules! native_shader {
    ($device:expr, $name:literal) => {{
        let words = util::make_spirv_raw(include_bytes!(concat!("../shaders/bindless/", $name, ".spv")));
        // SAFETY: the words come from Slang and match the layouts below.
        unsafe {
            $device.create_shader_module_passthrough(ShaderModuleDescriptorPassthrough {
                label: Some($name),
                entry_points: vec![PassthroughShaderEntryPoint { name: $name.into(), workgroup_size: (64, 1, 1) }].into(),
                spirv: Some(words),
                ..Default::default()
            })
        }
    }};
}

fn light_format(rays: Rays) -> TextureFormat {
    if rays == Rays::Off { TextureFormat::R8Unorm } else { TextureFormat::Rgba16Float }
}

fn build_entry<'a>(
    blas: &'a Blas,
    size: &'a BlasTriangleGeometrySizeDescriptor,
    vertices: &'a Buffer,
    indices: &'a Buffer,
    first_vertex: u32,
    first_index: u32,
) -> BlasBuildEntry<'a> {
    BlasBuildEntry {
        blas,
        geometry: BlasGeometries::TriangleGeometries(vec![BlasTriangleGeometry {
            size,
            vertex_buffer: vertices,
            first_vertex,
            vertex_stride: 48,
            index_buffer: Some(indices),
            first_index: Some(first_index),
            transform_buffer: None,
            transform_buffer_offset: None,
        }]),
    }
}

/// Memory a structure is built in. wgpu frees it with the last handle.
#[cfg(not(target_arch = "wasm32"))]
fn scratch_buffer(device: &Device, size: u64) -> Buffer {
    use wgpu::hal::{self, Device as _, api::Vulkan as Vk};
    // SAFETY: made on this device and handed over at once; only builds of structures use it.
    unsafe {
        let raw = device.as_hal::<Vk>().expect("ray tracing needs Vulkan");
        let description = hal::BufferDescriptor {
            label: Some("scratch"),
            size,
            usage: BufferUses::ACCELERATION_STRUCTURE_SCRATCH,
            memory_flags: hal::MemoryFlags::empty(),
        };
        let (buffer, _) = raw.create_buffer(&description).unwrap();
        drop(raw);
        let description =
            BufferDescriptor { label: Some("scratch"), size, usage: BufferUsages::empty(), mapped_at_creation: false };
        device.create_buffer_from_hal::<Vk>(buffer, &description)
    }
}

/// wgpu only builds from nothing; its Vulkan layer can also fit a structure to the new pose, so that layer is used here.
#[cfg(not(target_arch = "wasm32"))]
mod refit {
    use super::*;
    use wgpu::hal::{self, CommandEncoder as _, Device as _, api::Vulkan as Vk};

    pub struct Scratch {
        buffer: Buffer,
        size_of_one: u64,
    }

    fn entries<'a>(
        size: &BlasTriangleGeometrySizeDescriptor,
        vertices: Option<&'a <Vk as hal::Api>::Buffer>,
        indices: Option<&'a <Vk as hal::Api>::Buffer>,
    ) -> hal::AccelerationStructureEntries<'a, <Vk as hal::Api>::Buffer> {
        hal::AccelerationStructureEntries::Triangles(vec![hal::AccelerationStructureTriangles {
            vertex_buffer: vertices,
            vertex_format: size.vertex_format,
            first_vertex: 0,
            vertex_count: size.vertex_count,
            vertex_stride: 48,
            indices: Some(hal::AccelerationStructureTriangleIndices {
                format: size.index_format.unwrap(),
                buffer: indices,
                offset: 0,
                count: size.index_count.unwrap(),
            }),
            transform: None,
            flags: size.flags,
        }])
    }

    impl Scratch {
        pub fn new(device: &Device, size: &BlasTriangleGeometrySizeDescriptor, vertices: &Buffer, indices: &Buffer) -> Scratch {
            unsafe {
                let raw = device.as_hal::<Vk>().unwrap();
                let (vertices, indices) = (vertices.as_hal::<Vk>().unwrap(), indices.as_hal::<Vk>().unwrap());
                let sizes = raw.get_acceleration_structure_build_sizes(&hal::GetAccelerationStructureBuildSizesDescriptor {
                    entries: &entries(size, Some(&*vertices), Some(&*indices)),
                    flags: FLAGS,
                });
                let size_of_one = sizes.update_scratch_size.next_multiple_of(256);
                drop(raw);
                Scratch { buffer: scratch_buffer(device, size_of_one * SKINNED as u64), size_of_one }
            }
        }

        pub fn record(&self, device: &Device, pose: &mut Pose<'_>) -> CommandBuffer {
            let mut encoder = device.create_command_encoder(&Default::default());
            unsafe {
                {
                    let vertices = pose.vertices.as_hal::<Vk>().unwrap();
                    let indices = pose.indices.as_hal::<Vk>().unwrap();
                    let scratch = self.buffer.as_hal::<Vk>().unwrap();
                    let triangles = entries(pose.size, Some(&*vertices), Some(&*indices));
                    let characters: Vec<_> = pose.characters.iter_mut().map(|b| b.as_hal::<Vk>().unwrap()).collect();
                    let builds: Vec<_> = characters
                        .iter()
                        .enumerate()
                        .map(|(i, blas)| hal::BuildAccelerationStructureDescriptor {
                            entries: &triangles,
                            mode: hal::AccelerationStructureBuildMode::Update,
                            flags: FLAGS,
                            source_acceleration_structure: Some(&**blas),
                            destination_acceleration_structure: &**blas,
                            scratch_buffer: &*scratch,
                            scratch_buffer_offset: i as u64 * self.size_of_one,
                        })
                        .collect();
                    let barrier = |from, to| hal::AccelerationStructureBarrier { usage: hal::StateTransition { from, to } };
                    let written = hal::AccelerationStructureUses::BUILD_OUTPUT;
                    let read = hal::AccelerationStructureUses::BUILD_INPUT | hal::AccelerationStructureUses::SHADER_INPUT;
                    encoder.as_hal_mut::<Vk, _, _>(|raw| {
                        let raw = raw.unwrap();
                        raw.place_acceleration_structure_barrier(barrier(written | read, written | read));
                        raw.build_acceleration_structures(builds.len() as u32, builds);
                        raw.place_acceleration_structure_barrier(barrier(written, written | read));
                    });
                }
                encoder.mark_acceleration_structures_built(pose.characters.iter(), std::iter::empty());
            }
            encoder.finish()
        }
    }

    pub struct Pose<'a> {
        pub vertices: &'a Buffer,
        pub indices: &'a Buffer,
        pub size: &'a BlasTriangleGeometrySizeDescriptor,
        pub characters: &'a mut [Blas],
    }

    pub const FLAGS: AccelerationStructureFlags =
        AccelerationStructureFlags::PREFER_FAST_BUILD.union(AccelerationStructureFlags::ALLOW_UPDATE);
}

/// wgpu's public API lets only the CPU write the list of all objects. Its Vulkan layer builds from any buffer, so here
/// the list is an ordinary wgpu buffer: the CPU writes all of it, then a shader the transforms of the living particles.
#[cfg(not(target_arch = "wasm32"))]
mod particles {
    use super::*;
    use crate::scene::{PARTICLE_BYTES, ParticleSetup};
    use wgpu::hal::{self, CommandEncoder as _, Device as _, api::Vulkan as Vk};

    const FLAGS: AccelerationStructureFlags = AccelerationStructureFlags::PREFER_FAST_TRACE;

    pub struct Particles {
        pipeline: ComputePipeline,
        set: BindGroup,
        count: u32,
        list: Buffer,
        /// Address of the mesh's structure, by object. wgpu does not see that the list uses `_structures`, so they are kept.
        meshes: Vec<u64>,
        _structures: Vec<Blas>,
        bytes: Vec<u8>,
        scratch: Buffer,
    }

    fn entries(
        list: Option<&<Vk as hal::Api>::Buffer>,
        count: usize,
    ) -> hal::AccelerationStructureEntries<'_, <Vk as hal::Api>::Buffer> {
        hal::AccelerationStructureEntries::Instances(hal::AccelerationStructureInstances {
            buffer: list,
            offset: 0,
            count: count as u32,
        })
    }

    impl Particles {
        pub fn new(device: &Device, setup: ParticleSetup, instances: &Buffer, meshes: Vec<u64>, structures: Vec<Blas>) -> Particles {
            let empty = |label, size: usize, usage| {
                device.create_buffer(&BufferDescriptor { label: Some(label), size: size as u64, usage, mapped_at_creation: false })
            };
            let list = empty(
                "list of all objects",
                meshes.len() * size_of::<ash::vk::AccelerationStructureInstanceKHR>(),
                BufferUsages::STORAGE | BufferUsages::TLAS_INPUT | BufferUsages::COPY_DST,
            );
            // wgpu fills new buffers with zeros.
            let states = empty("particles", setup.count as usize * PARTICLE_BYTES, BufferUsages::STORAGE);
            let setup_buffer = device.create_buffer_init(&util::BufferInitDescriptor {
                label: Some("particle setup"),
                contents: bytemuck::bytes_of(&setup),
                usage: BufferUsages::UNIFORM,
            });
            let write = |binding| entry(binding, ShaderStages::COMPUTE, buffer(BufferBindingType::Storage { read_only: false }));
            let layout = device.create_bind_group_layout(&BindGroupLayoutDescriptor {
                label: Some("particles"),
                entries: &[entry(0, ShaderStages::COMPUTE, buffer(BufferBindingType::Uniform)), write(1), write(2), write(3)],
            });
            let buffers = [&setup_buffer, &states, instances, &list];
            let resources: Vec<_> = buffers
                .iter()
                .enumerate()
                .map(|(i, b)| BindGroupEntry { binding: i as u32, resource: b.as_entire_binding() })
                .collect();
            let pipeline_layout = device.create_pipeline_layout(&PipelineLayoutDescriptor {
                label: None,
                bind_group_layouts: &[Some(&layout)],
                immediate_size: 0,
            });
            // SAFETY: only asks for a size.
            let sizes = unsafe {
                let raw = device.as_hal::<Vk>().expect("ray tracing needs Vulkan");
                raw.get_acceleration_structure_build_sizes(&hal::GetAccelerationStructureBuildSizesDescriptor {
                    entries: &entries(None, meshes.len()),
                    flags: FLAGS,
                })
            };
            Particles {
                pipeline: device.create_compute_pipeline(&ComputePipelineDescriptor {
                    label: Some("particles"),
                    layout: Some(&pipeline_layout),
                    module: &native_shader!(device, "ParticleMain"),
                    entry_point: Some("ParticleMain"),
                    compilation_options: Default::default(),
                    cache: None,
                }),
                set: device.create_bind_group(&BindGroupDescriptor { label: Some("particles"), layout: &layout, entries: &resources }),
                count: setup.count,
                list,
                meshes,
                _structures: structures,
                bytes: Vec::new(),
                scratch: scratch_buffer(device, sizes.build_scratch_size),
            }
        }

        /// What the CPU knows: every object with its transform, and the particles hidden.
        pub fn write_list(&mut self, device: &Device, queue: &Queue, transforms: &[[f32; 12]]) {
            self.bytes.clear();
            // SAFETY: only turns values into the bytes that Vulkan wants.
            let raw = unsafe { device.as_hal::<Vk>().unwrap() };
            for (i, (transform, mesh)) in transforms.iter().zip(&self.meshes).enumerate() {
                let instance = hal::TlasInstance {
                    transform: *transform,
                    custom_data: i as u32,
                    mask: 0xFF,
                    flags: AccelerationStructureInstanceFlags::empty(),
                    blas_address: *mesh,
                    pipeline_intersection_data_offset: 0,
                };
                raw.tlas_instance_to_bytes(instance, &mut self.bytes);
            }
            drop(raw);
            queue.write_buffer(&self.list, 0, &self.bytes);
        }

        pub fn simulate(&self, encoder: &mut CommandEncoder) {
            {
                let mut pass = encoder.begin_compute_pass(&ComputePassDescriptor { label: Some("particles"), timestamp_writes: None });
                pass.set_pipeline(&self.pipeline);
                pass.set_bind_group(0, &self.set, &[]);
                pass.dispatch_workgroups(self.count.div_ceil(64), 1, 1);
            }
            // The build is recorded behind wgpu's back, so wgpu has to be told what the list is needed for.
            let state = BufferUses::TOP_LEVEL_ACCELERATION_STRUCTURE_INPUT;
            encoder.transition_resources([BufferTransition { buffer: &self.list, state }].into_iter(), std::iter::empty());
        }

        pub fn build(&self, device: &Device, top: &mut Tlas) -> CommandBuffer {
            let mut encoder = device.create_command_encoder(&Default::default());
            // SAFETY: `simulate` has made the list ready, the structures it names live as long as the renderer, and wgpu
            // is told below what was built.
            unsafe {
                {
                    let list = self.list.as_hal::<Vk>().unwrap();
                    let structure = top.as_hal::<Vk>().unwrap();
                    let scratch = self.scratch.as_hal::<Vk>().unwrap();
                    let objects = entries(Some(&*list), self.meshes.len());
                    let barrier = |from, to| hal::AccelerationStructureBarrier { usage: hal::StateTransition { from, to } };
                    let (read, written) = (hal::AccelerationStructureUses::BUILD_INPUT, hal::AccelerationStructureUses::BUILD_OUTPUT);
                    let traced = hal::AccelerationStructureUses::SHADER_INPUT;
                    encoder.as_hal_mut::<Vk, _, _>(|raw| {
                        let raw = raw.unwrap();
                        raw.place_acceleration_structure_barrier(barrier(written | traced, read | written));
                        let build = hal::BuildAccelerationStructureDescriptor {
                            entries: &objects,
                            mode: hal::AccelerationStructureBuildMode::Build,
                            flags: FLAGS,
                            source_acceleration_structure: None,
                            destination_acceleration_structure: &*structure,
                            scratch_buffer: &*scratch,
                            scratch_buffer_offset: 0,
                        };
                        raw.build_acceleration_structures(1, [build]);
                        raw.place_acceleration_structure_barrier(barrier(written, traced));
                    });
                }
                encoder.mark_acceleration_structures_built(std::iter::empty(), [&*top]);
            }
            encoder.finish()
        }
    }
}

impl Traced {
    fn build(&mut self, encoder: &mut CommandEncoder) {
        let (vertices, indices) = (&self.vertices, &self.indices);
        if self.rays < Rays::Objects {
            return;
        }
        #[cfg(not(target_arch = "wasm32"))]
        let built_apart = self.particles.is_some();
        #[cfg(target_arch = "wasm32")]
        let built_apart = false;
        if !built_apart {
            let instances = self.top.get_mut_slice(0..self.transforms.len()).unwrap();
            for (instance, transform) in instances.iter_mut().flatten().zip(&self.transforms) {
                instance.transform = *transform;
            }
        }
        let characters = if self.rays == Rays::SkinnedRebuilt { &self.skinned[..] } else { &[] };
        let entries: Vec<_> =
            characters.iter().map(|b| build_entry(b, &self.skinned_size, vertices, indices, 0, 0)).collect();
        encoder.build_acceleration_structures(&entries, (!built_apart).then_some(&self.top));
    }
}

impl Renderer {
    pub fn new(
        device: Device,
        queue: Queue,
        kind: Kind,
        mode: Mode,
        rays: Rays,
        scene: &Scene,
        size: (u32, u32),
        output: TextureFormat,
        checks: ShaderRuntimeChecks,
    ) -> Renderer {
        let make = |label: &str, contents: &[u8], usage| {
            device.create_buffer_init(&util::BufferInitDescriptor { label: Some(label), contents, usage })
        };
        let empty_buffer = |label: &str, size: usize, usage| {
            device.create_buffer(&BufferDescriptor { label: Some(label), size: size as u64, usage, mapped_at_creation: false })
        };
        let frame = empty_buffer("frame", size_of::<Frame>(), BufferUsages::UNIFORM | BufferUsages::COPY_DST);
        let traced_input = match rays {
            Rays::Off => BufferUsages::empty(),
            _ => BufferUsages::STORAGE | BufferUsages::BLAS_INPUT,
        };
        let apart = std::env::var_os("TRIAL_APART").is_some();
        let traced_copy = traced_input;
        let traced_input = if apart { BufferUsages::empty() } else { traced_input };
        let vertices = make("vertices", &scene.vertices, BufferUsages::VERTEX | traced_input);
        let indices = make("indices", &scene.indices, BufferUsages::INDEX | traced_input);
        let instances = make("instances", bytemuck::cast_slice(&scene.instances), BufferUsages::STORAGE);
        let meshes = make("meshes", bytemuck::cast_slice(&scene.meshes), BufferUsages::STORAGE);
        let template = make("template", bytemuck::cast_slice(&scene.instanced_commands()), BufferUsages::COPY_SRC);
        let zero = make("zero", &[0u8; 4], BufferUsages::COPY_SRC);

        // Textures
        let layers = scene.images.len() as u32 / 3;
        let mips = scene.image_size.ilog2() + 1;
        let array = |label: &str, count: u32, format| {
            device.create_texture(&TextureDescriptor {
                label: Some(label),
                size: Extent3d { width: scene.image_size, height: scene.image_size, depth_or_array_layers: count },
                mip_level_count: mips,
                sample_count: 1,
                dimension: TextureDimension::D2,
                format,
                usage: TextureUsages::TEXTURE_BINDING | TextureUsages::COPY_DST,
                view_formats: &[],
            texture_binding_view_dimension: None,
            })
        };
        let format_of = |k: usize| if k == 0 { TextureFormat::Rgba8UnormSrgb } else { TextureFormat::Rgba8Unorm };
        let texture_views: Vec<TextureView> = if kind == Kind::Native {
            let one = |(i, image): (usize, &Vec<Vec<u8>>)| {
                let t = array("surface", 1, format_of(i % 3));
                upload(&queue, &t, 0, image, 4);
                t.create_view(&Default::default())
            };
            scene.images.iter().enumerate().map(one).collect()
        } else {
            let kinds = (0..3).map(|k| {
                let t = array("surfaces", layers, format_of(k));
                (0..layers).for_each(|l| upload(&queue, &t, l, &scene.images[l as usize * 3 + k], 4));
                t.create_view(&TextureViewDescriptor { dimension: Some(TextureViewDimension::D2Array), ..Default::default() })
            });
            kinds.collect()
        };
        let environment = device.create_texture(&TextureDescriptor {
            label: Some("environment"),
            size: Extent3d { width: scene.env[0], height: scene.env[1], depth_or_array_layers: 1 },
            mip_level_count: scene.env[2],
            sample_count: 1,
            dimension: TextureDimension::D2,
            format: TextureFormat::Rgba16Float,
            usage: TextureUsages::TEXTURE_BINDING | TextureUsages::COPY_DST,
            view_formats: &[],
            texture_binding_view_dimension: None,
        });
        upload(&queue, &environment, 0, &scene.env_mips, 8);
        let environment = environment.create_view(&Default::default());
        let linear = SamplerDescriptor {
            mag_filter: FilterMode::Linear,
            min_filter: FilterMode::Linear,
            mipmap_filter: MipmapFilterMode::Linear,
            ..Default::default()
        };
        let surface_sampler = device.create_sampler(&SamplerDescriptor {
            address_mode_u: AddressMode::Repeat,
            address_mode_v: AddressMode::Repeat,
            anisotropy_clamp: scene.anisotropy,
            ..linear.clone()
        });
        let clamp_sampler = device.create_sampler(&SamplerDescriptor { address_mode_u: AddressMode::Repeat, ..linear.clone() });
        let shadow_sampler =
            device.create_sampler(&SamplerDescriptor { compare: Some(CompareFunction::LessEqual), ..linear.clone() });

        // Culling
        let cull_layout = device.create_bind_group_layout(&BindGroupLayoutDescriptor {
            label: Some("cull"),
            entries: &[
                entry(0, ShaderStages::COMPUTE, buffer(BufferBindingType::Uniform)),
                entry(1, ShaderStages::COMPUTE, buffer(BufferBindingType::Storage { read_only: true })),
                entry(2, ShaderStages::COMPUTE, buffer(BufferBindingType::Storage { read_only: true })),
                entry(3, ShaderStages::COMPUTE, buffer(BufferBindingType::Storage { read_only: false })),
                entry(4, ShaderStages::COMPUTE, buffer(BufferBindingType::Storage { read_only: false })),
            ],
        });
        let both = ShaderStages::VERTEX_FRAGMENT;
        let float = TextureSampleType::Float { filterable: true };
        let depth_type = TextureSampleType::Depth;
        let unfiltered = TextureSampleType::Float { filterable: false };
        let mut draw_entries = vec![
            entry(0, both, buffer(BufferBindingType::Uniform)),
            entry(1, both, buffer(BufferBindingType::Storage { read_only: true })),
            entry(2, ShaderStages::VERTEX, buffer(BufferBindingType::Storage { read_only: true })),
            entry(3, ShaderStages::FRAGMENT, BindingType::Sampler(SamplerBindingType::Filtering)),
            entry(4, ShaderStages::FRAGMENT, BindingType::Sampler(SamplerBindingType::Filtering)),
            entry(5, ShaderStages::FRAGMENT, texture(float, TextureViewDimension::D2)),
        ];
        if kind == Kind::Portable {
            draw_entries.extend((6..9).map(|b| entry(b, ShaderStages::FRAGMENT, texture(float, TextureViewDimension::D2Array))));
        }
        let draw_layout = device
            .create_bind_group_layout(&BindGroupLayoutDescriptor { label: Some("draw"), entries: &draw_entries });
        let count = scene.instances.len();
        let identity = make("identity", bytemuck::cast_slice(&(0..count as u32).collect::<Vec<_>>()), BufferUsages::STORAGE);
        let views: Vec<&TextureView> = texture_views.iter().collect();
        let draw_set = |visible: &Buffer| {
            let mut entries = vec![
                BindGroupEntry { binding: 0, resource: frame.as_entire_binding() },
                BindGroupEntry { binding: 1, resource: instances.as_entire_binding() },
                BindGroupEntry { binding: 2, resource: visible.as_entire_binding() },
                BindGroupEntry { binding: 3, resource: BindingResource::Sampler(&surface_sampler) },
                BindGroupEntry { binding: 4, resource: BindingResource::Sampler(&clamp_sampler) },
                BindGroupEntry { binding: 5, resource: BindingResource::TextureView(&environment) },
            ];
            if kind == Kind::Portable {
                entries.extend((0..3).map(|k| BindGroupEntry { binding: 6 + k as u32, resource: BindingResource::TextureView(views[k]) }));
            }
            device.create_bind_group(&BindGroupDescriptor { label: Some("draw"), layout: &draw_layout, entries: &entries })
        };
        let layout_of = |sets: &[Option<&BindGroupLayout>]| {
            device.create_pipeline_layout(&PipelineLayoutDescriptor { label: None, bind_group_layouts: sets, immediate_size: 0 })
        };
        let cull_pipeline_layout = layout_of(&[Some(&cull_layout)]);
        let view = |module: &ShaderModule, name: &str| {
            let commands = if kind == Kind::Native { count } else { scene.meshes.len() } * size_of::<DrawCommand>();
            let draws = empty_buffer(
                "draws",
                commands,
                BufferUsages::STORAGE | BufferUsages::INDIRECT | BufferUsages::COPY_DST,
            );
            let (counts, out) = if kind == Kind::Native {
                let usage = BufferUsages::STORAGE | BufferUsages::INDIRECT | BufferUsages::COPY_DST;
                (empty_buffer("count", 4, usage), draws.clone())
            } else {
                (draws.clone(), empty_buffer("visible", count * 4, BufferUsages::STORAGE))
            };
            View {
                cull: device.create_compute_pipeline(&ComputePipelineDescriptor {
                    label: Some(name),
                    layout: Some(&cull_pipeline_layout),
                    module,
                    entry_point: Some(name),
                    compilation_options: Default::default(),
                    cache: None,
                }),
                cull_set: device.create_bind_group(&BindGroupDescriptor {
                    label: Some(name),
                    layout: &cull_layout,
                    entries: &[
                        BindGroupEntry { binding: 0, resource: frame.as_entire_binding() },
                        BindGroupEntry { binding: 1, resource: instances.as_entire_binding() },
                        BindGroupEntry { binding: 2, resource: meshes.as_entire_binding() },
                        BindGroupEntry { binding: 3, resource: out.as_entire_binding() },
                        BindGroupEntry { binding: 4, resource: counts.as_entire_binding() },
                    ],
                }),
                draw_set: draw_set(if kind == Kind::Native { &identity } else { &out }),
                draws,
                counts,
            }
        };
        let camera = view(&shader!(device, kind, checks, "CullCameraMain"), "CullCameraMain");
        let light = view(&shader!(device, kind, checks, "CullLightMain"), "CullLightMain");
        let all_set = draw_set(&identity);

        // Drawing
        let one = |label: &str, entries: &[BindGroupLayoutEntry]| {
            device.create_bind_group_layout(&BindGroupLayoutDescriptor { label: Some(label), entries })
        };
        let surface_inputs = one(
            "surface inputs",
            &[
                entry(0, ShaderStages::FRAGMENT, texture(depth_type, TextureViewDimension::D2)),
                entry(1, ShaderStages::FRAGMENT, BindingType::Sampler(SamplerBindingType::Comparison)),
                entry(2, ShaderStages::FRAGMENT, texture(float, TextureViewDimension::D2)),
            ],
        );
        let depth_input = one("depth input", &[entry(0, ShaderStages::FRAGMENT, texture(unfiltered, TextureViewDimension::D2))]);
        let hdr_input = one("hdr input", &[entry(0, ShaderStages::FRAGMENT, texture(float, TextureViewDimension::D2))]);
        let nothing = one("nothing", &[]);
        let empty = device.create_bind_group(&BindGroupDescriptor { label: None, layout: &nothing, entries: &[] });
        let geometry_layout = layout_of(&[Some(&draw_layout), Some(&nothing)]);
        let bindless = (kind == Kind::Native).then(|| {
            let layout = one(
                "bindless",
                &[BindGroupLayoutEntry {
                    count: std::num::NonZeroU32::new(views.len() as u32),
                    ..entry(0, ShaderStages::FRAGMENT, texture(float, TextureViewDimension::D2))
                }],
            );
            let set = device.create_bind_group(&BindGroupDescriptor {
                label: Some("bindless"),
                layout: &layout,
                entries: &[BindGroupEntry { binding: 0, resource: BindingResource::TextureViewArray(&views) }],
            });
            (layout, set)
        });
        let mut surface_sets = vec![Some(&draw_layout), Some(&surface_inputs)];
        surface_sets.extend(bindless.iter().map(|b| Some(&b.0)));
        let surface_layout = layout_of(&surface_sets);
        let (ray_vertices, ray_indices) = if apart {
            (make("ray vertices", &scene.vertices, traced_copy), make("ray indices", &scene.indices, traced_copy))
        } else {
            (vertices.clone(), indices.clone())
        };
        #[cfg(not(target_arch = "wasm32"))]
        let traced = (rays != Rays::Off).then(|| Self::trace(&device, &queue, rays, scene, &ray_vertices, &ray_indices, &meshes, &instances));
        #[cfg(target_arch = "wasm32")]
        let traced: Option<(BindGroupLayout, Traced)> = None;
        let mut depth_sets = vec![Some(&draw_layout), Some(&depth_input)];
        if let Some((layout, _)) = &traced {
            depth_sets.extend([bindless.as_ref().map(|b| &b.0), Some(layout)]);
        }
        let depth_layout = layout_of(&depth_sets);
        let hdr_layout = layout_of(&[Some(&draw_layout), Some(&hdr_input)]);

        let position = [VertexAttribute { format: VertexFormat::Float32x3, offset: 0, shader_location: 0 }];
        let full = [
            position[0],
            VertexAttribute { format: VertexFormat::Float32x3, offset: 12, shader_location: 1 },
            VertexAttribute { format: VertexFormat::Float32x2, offset: 40, shader_location: 2 },
        ];
        let pipeline = |name: &str,
                        layout: &PipelineLayout,
                        vertex: (&ShaderModule, &str),
                        fragment: Option<(&ShaderModule, &str, TextureFormat)>,
                        attributes: Option<&[VertexAttribute]>,
                        depth: Option<(CompareFunction, bool, bool)>| {
            let buffers = attributes
                .map(|attributes| [Some(VertexBufferLayout { array_stride: 48, step_mode: VertexStepMode::Vertex, attributes })]);
            device.create_render_pipeline(&RenderPipelineDescriptor {
                label: Some(name),
                layout: Some(layout),
                vertex: VertexState {
                    module: vertex.0,
                    entry_point: Some(vertex.1),
                    compilation_options: Default::default(),
                    buffers: buffers.as_ref().map_or(&[], |b| &b[..]),
                },
                primitive: PrimitiveState {
                    cull_mode: attributes.map(|_| Face::Back),
                    ..Default::default()
                },
                depth_stencil: depth.map(|(compare, write, bias)| DepthStencilState {
                    format: TextureFormat::Depth32Float,
                    depth_write_enabled: Some(write),
                    depth_compare: Some(compare),
                    stencil: Default::default(),
                    bias: if bias {
                        DepthBiasState { constant: 2, slope_scale: 2.0, clamp: 0.0 }
                    } else {
                        Default::default()
                    },
                }),
                multisample: Default::default(),
                fragment: fragment.as_ref().map(|f| FragmentState {
                    module: f.0,
                    entry_point: Some(f.1),
                    compilation_options: Default::default(),
                    targets: Box::leak(Box::new([Some(ColorTargetState::from(f.2))])),
                }),
                multiview_mask: None,
                cache: None,
            })
        };
        let hdr_format = TextureFormat::Rgba16Float;
        let screen = shader!(device, kind, checks, "ScreenVertex");
        let screen = (&screen, "ScreenVertex");
        let surface_fragment = match rays {
            Rays::Off => (shader!(device, kind, checks, "SurfaceFragment"), "SurfaceFragment"),
            _ => (native_shader!(device, "SurfaceWithRaysFragment"), "SurfaceWithRaysFragment"),
        };
        let light_fragment = match rays {
            Rays::Off => (shader!(device, kind, checks, "OcclusionFragment"), "OcclusionFragment"),
            _ => (native_shader!(device, "LightWithRaysFragment"), "LightWithRaysFragment"),
        };
        let shadow_pipeline = pipeline(
            "shadow",
            &geometry_layout,
            (&shader!(device, kind, checks, "ShadowVertex"), "ShadowVertex"),
            None,
            Some(&position),
            Some((CompareFunction::LessEqual, true, true)),
        );
        let depth_pipeline = pipeline(
            "depth",
            &geometry_layout,
            (&shader!(device, kind, checks, "DepthVertex"), "DepthVertex"),
            None,
            Some(&position),
            Some((CompareFunction::GreaterEqual, true, false)),
        );
        let surface_pipeline = pipeline(
            "surface",
            &surface_layout,
            (&shader!(device, kind, checks, "SurfaceVertex"), "SurfaceVertex"),
            Some((&surface_fragment.0, surface_fragment.1, hdr_format)),
            Some(&full),
            Some((CompareFunction::GreaterEqual, false, false)),
        );
        let sky_pipeline = pipeline(
            "sky",
            &surface_layout,
            screen,
            Some((&shader!(device, kind, checks, "SkyFragment"), "SkyFragment", hdr_format)),
            None,
            Some((CompareFunction::GreaterEqual, false, false)),
        );
        let occlusion_pipeline = pipeline(
            "occlusion",
            &depth_layout,
            screen,
            Some((&light_fragment.0, light_fragment.1, light_format(rays))),
            None,
            None,
        );
        let output_pipeline = pipeline(
            "output",
            &hdr_layout,
            screen,
            Some((&shader!(device, kind, checks, "OutputFragment"), "OutputFragment", output)),
            None,
            None,
        );

        let shadow = target(&device, "shadow", SHADOW_SIZE, SHADOW_SIZE, TextureFormat::Depth32Float);
        let target_layouts = [surface_inputs, depth_input, hdr_input];
        let targets = Self::make_targets(&device, &target_layouts, &shadow, &shadow_sampler, size, rays);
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
        let timing = device.features().contains(Features::TIMESTAMP_QUERY).then(|| Timing {
            queries: device.create_query_set(&QuerySetDescriptor { label: None, ty: QueryType::Timestamp, count: TIMES as u32 }),
            resolve: empty_buffer("resolve", TIMES * 8, BufferUsages::QUERY_RESOLVE | BufferUsages::COPY_SRC),
            readback: (0..4).map(|_| empty_buffer("times", TIMES * 8, BufferUsages::COPY_DST | BufferUsages::MAP_READ)).collect(),
            next: 0,
        });
        Renderer {
            can_draw_indirect: device.features().contains(Features::INDIRECT_FIRST_INSTANCE),
            kind,
            mode,
            frame,
            vertices,
            indices,
            template,
            zero,
            camera,
            light,
            all_set,
            shadow_pipeline,
            depth_pipeline,
            surface_pipeline,
            sky_pipeline,
            occlusion_pipeline,
            output_pipeline,
            shadow,
            targets,
            target_layouts,
            shadow_sampler,
            empty,
            bindless: bindless.map(|b| b.1),
            traced: traced.map(|t| t.1),
            direct,
            mesh_count: scene.meshes.len() as u32,
            timing,
            times_wanted: true,
            device,
            queue,
        }
    }

    /// The structures the rays run through: one per mesh, and the list of all objects.
    #[cfg(not(target_arch = "wasm32"))]
    fn trace(
        device: &Device,
        queue: &Queue,
        rays: Rays,
        scene: &Scene,
        vertices: &Buffer,
        indices: &Buffer,
        meshes: &Buffer,
        objects: &Buffer,
    ) -> (BindGroupLayout, Traced) {
        let size_of_mesh = |mesh: &crate::scene::Mesh| BlasTriangleGeometrySizeDescriptor {
            vertex_format: VertexFormat::Float32x3,
            vertex_count: scene.vertices.len() as u32 / 48 - mesh.base_vertex as u32,
            index_format: Some(IndexFormat::Uint32),
            index_count: Some(mesh.index_count),
            flags: AccelerationStructureGeometryFlags::OPAQUE,
        };
        let bottom = |label: &str, size: &BlasTriangleGeometrySizeDescriptor, flags| {
            device.create_blas(
                &CreateBlasDescriptor { label: Some(label), flags, update_mode: AccelerationStructureUpdateMode::Build },
                BlasGeometrySizeDescriptors::Triangles { descriptors: vec![size.clone()] },
            )
        };
        let sizes: Vec<_> = scene.meshes.iter().map(size_of_mesh).collect();
        let bottoms: Vec<_> =
            sizes.iter().map(|s| bottom("mesh", s, AccelerationStructureFlags::PREFER_FAST_TRACE)).collect();
        let mesh_addresses = || scene.instances.iter().map(|i| bottoms[i.mesh as usize].handle().unwrap()).collect();
        let particles = (scene.particles > 0)
            .then(|| particles::Particles::new(device, scene.particle_setup(), objects, mesh_addresses(), bottoms.clone()));
        let mut skinned_flags = AccelerationStructureFlags::PREFER_FAST_BUILD;
        if rays == Rays::Skinned {
            skinned_flags |= AccelerationStructureFlags::ALLOW_UPDATE;
        }
        let skinned: Vec<_> = (0..SKINNED).map(|_| bottom("character", &sizes[0], skinned_flags)).collect();
        let mut top = device.create_tlas(&CreateTlasDescriptor {
            label: Some("world"),
            max_instances: scene.instances.len() as u32,
            flags: AccelerationStructureFlags::PREFER_FAST_TRACE,
            update_mode: AccelerationStructureUpdateMode::Build,
        });
        let transforms = scene.ray_transforms(device.adapter_info().device_type == DeviceType::Cpu);
        for (i, (instance, transform)) in scene.instances.iter().zip(&transforms).enumerate() {
            let blas = &bottoms[instance.mesh as usize];
            *top.get_mut_single(i).unwrap() =
                Some(TlasInstance::new(blas, *transform, i as u32, 0xFF, 0, AccelerationStructureInstanceFlags::empty()));
        }
        let entries: Vec<_> = bottoms
            .iter()
            .zip(&sizes)
            .zip(&scene.meshes)
            .map(|((blas, size), mesh)| {
                build_entry(blas, size, vertices, indices, mesh.base_vertex as u32, mesh.first_index)
            })
            .collect();
        let mut encoder = device.create_command_encoder(&Default::default());
        encoder.build_acceleration_structures(&entries, [&top]);
        let first_pose: Vec<_> = skinned.iter().map(|b| build_entry(b, &sizes[0], vertices, indices, 0, 0)).collect();
        encoder.build_acceleration_structures(&first_pose, []);
        queue.submit([encoder.finish()]);

        let read = || buffer(BufferBindingType::Storage { read_only: true });
        let layout = device.create_bind_group_layout(&BindGroupLayoutDescriptor {
            label: Some("rays"),
            entries: &[
                entry(0, ShaderStages::FRAGMENT, BindingType::AccelerationStructure { vertex_return: false }),
                entry(1, ShaderStages::FRAGMENT, read()),
                entry(2, ShaderStages::FRAGMENT, read()),
                entry(3, ShaderStages::FRAGMENT, read()),
            ],
        });
        let set = device.create_bind_group(&BindGroupDescriptor {
            label: Some("rays"),
            layout: &layout,
            entries: &[
                BindGroupEntry { binding: 0, resource: top.as_binding() },
                BindGroupEntry { binding: 1, resource: vertices.as_entire_binding() },
                BindGroupEntry { binding: 2, resource: indices.as_entire_binding() },
                BindGroupEntry { binding: 3, resource: meshes.as_entire_binding() },
            ],
        });
        let traced = Traced {
            rays,
            set,
            top,
            transforms,
            skinned,
            skinned_size: sizes[0].clone(),
            vertices: vertices.clone(),
            indices: indices.clone(),
            keep: std::env::var_os("TRIAL_KEEP").is_some(),
            #[cfg(not(target_arch = "wasm32"))]
            particles,
            #[cfg(not(target_arch = "wasm32"))]
            refit: (rays == Rays::Skinned).then(|| refit::Scratch::new(device, &sizes[0], vertices, indices)),
        };
        (layout, traced)
    }

    fn make_targets(
        device: &Device,
        layouts: &[BindGroupLayout; 3],
        shadow: &TextureView,
        shadow_sampler: &Sampler,
        (width, height): (u32, u32),
        rays: Rays,
    ) -> Targets {
        let depth = target(device, "depth", width, height, TextureFormat::Depth32Float);
        let occlusion = target(device, "occlusion", width, height, light_format(rays));
        let hdr = target(device, "hdr", width, height, TextureFormat::Rgba16Float);
        let one = |layout, view| {
            device.create_bind_group(&BindGroupDescriptor {
                label: None,
                layout,
                entries: &[BindGroupEntry { binding: 0, resource: BindingResource::TextureView(view) }],
            })
        };
        Targets {
            occlusion_set: one(&layouts[1], &depth),
            output_set: one(&layouts[2], &hdr),
            surface_set: device.create_bind_group(&BindGroupDescriptor {
                label: None,
                layout: &layouts[0],
                entries: &[
                    BindGroupEntry { binding: 0, resource: BindingResource::TextureView(shadow) },
                    BindGroupEntry { binding: 1, resource: BindingResource::Sampler(shadow_sampler) },
                    BindGroupEntry { binding: 2, resource: BindingResource::TextureView(&occlusion) },
                ],
            }),
            width,
            height,
            depth,
            occlusion,
            hdr,
        }
    }

    pub fn resize(&mut self, size: (u32, u32)) {
        if size != (self.targets.width, self.targets.height) {
            self.targets = Self::make_targets(&self.device, &self.target_layouts, &self.shadow, &self.shadow_sampler, size, self.traced.as_ref().map_or(Rays::Off, |t| t.rays));
        }
    }

    fn draw(&self, pass: &mut RenderPass, view: &View) {
        pass.set_vertex_buffer(0, self.vertices.slice(..));
        pass.set_index_buffer(self.indices.slice(..), IndexFormat::Uint32);
        if let Some(traced) = self.traced.as_ref().filter(|t| t.keep) {
            // Not read here: with it, the buffers have one state in the whole frame and wgpu puts no barrier between passes.
            pass.set_bind_group(3, &traced.set, &[]);
        }
        if self.mode == Mode::Direct || !self.can_draw_indirect {
            pass.set_bind_group(0, &self.all_set, &[]);
            for d in &self.direct {
                pass.draw_indexed(
                    d.first_index..d.first_index + d.index_count,
                    d.base_vertex,
                    d.first_instance..d.first_instance + 1,
                );
            }
            return;
        }
        pass.set_bind_group(0, &view.draw_set, &[]);
        #[cfg(not(target_arch = "wasm32"))]
        if self.kind == Kind::Native {
            pass.multi_draw_indexed_indirect_count(&view.draws, 0, &view.counts, 0, self.direct.len() as u32);
            return;
        }
        for mesh in 0..self.mesh_count as u64 {
            pass.draw_indexed_indirect(&view.draws, mesh * size_of::<DrawCommand>() as u64);
        }
    }

    /// Records and submits one frame. The returned buffer, if any, will hold the GPU's start and end time.
    pub fn render(&mut self, frame: &Frame, output: &TextureView) -> (Option<SubmissionIndex>, Option<Buffer>) {
        self.queue.write_buffer(&self.frame, 0, bytemuck::bytes_of(frame));
        let mut encoder = self.device.create_command_encoder(&Default::default());
        let set = self.timing.as_ref().filter(|_| self.times_wanted).map(|t| &t.queries);
        if let Some(traced) = &mut self.traced {
            set.inspect(|s| encoder.write_timestamp(s, 0));
            #[cfg(not(target_arch = "wasm32"))]
            if let Some(particles) = &mut traced.particles {
                if traced.rays >= Rays::Objects {
                    particles.write_list(&self.device, &self.queue, &traced.transforms);
                }
                particles.simulate(&mut encoder);
            }
            set.inspect(|s| encoder.write_timestamp(s, 9));
            #[cfg(not(target_arch = "wasm32"))]
            let mut apart = Vec::new();
            #[cfg(not(target_arch = "wasm32"))]
            if let Some(refit) = &traced.refit {
                let mut pose = refit::Pose {
                    vertices: &traced.vertices,
                    indices: &traced.indices,
                    size: &traced.skinned_size,
                    characters: &mut traced.skinned,
                };
                apart.push(refit.record(&self.device, &mut pose));
            }
            #[cfg(not(target_arch = "wasm32"))]
            if let Some(particles) = traced.particles.as_ref().filter(|_| traced.rays >= Rays::Objects) {
                apart.push(particles.build(&self.device, &mut traced.top));
            }
            #[cfg(not(target_arch = "wasm32"))]
            if !apart.is_empty() {
                let start = std::mem::replace(&mut encoder, self.device.create_command_encoder(&Default::default()));
                self.queue.submit(std::iter::once(start.finish()).chain(apart));
            }
            traced.build(&mut encoder);
            set.inspect(|s| encoder.write_timestamp(s, 2));
        }
        let traces = self.traced.is_some();
        let culls = self.mode == Mode::Indirect && self.can_draw_indirect;
        if culls {
            for view in [&self.light, &self.camera] {
                if self.kind == Kind::Native {
                    encoder.copy_buffer_to_buffer(&self.zero, 0, &view.counts, 0, 4);
                } else {
                    encoder.copy_buffer_to_buffer(&self.template, 0, &view.draws, 0, self.template.size());
                }
            }
            let mut pass = encoder.begin_compute_pass(&ComputePassDescriptor {
                label: Some("cull"),
                timestamp_writes: set.filter(|_| !traces).map(|query_set| ComputePassTimestampWrites {
                    query_set,
                    beginning_of_pass_write_index: Some(0),
                    end_of_pass_write_index: None,
                }),
            });
            for view in [&self.light, &self.camera] {
                pass.set_pipeline(&view.cull);
                pass.set_bind_group(0, &view.cull_set, &[]);
                pass.dispatch_workgroups((self.direct.len() as u32).div_ceil(64), 1, 1);
            }
        }
        set.filter(|_| traces).inspect(|s| encoder.write_timestamp(s, 5));
        let depth_attachment = |view, clear: Option<f32>| {
            Some(RenderPassDepthStencilAttachment {
                view,
                depth_ops: clear.map(|c| Operations { load: LoadOp::Clear(c), store: StoreOp::Store }),
                stencil_ops: None,
            })
        };
        let color = |view| {
            Some(RenderPassColorAttachment {
                view,
                depth_slice: None,
                resolve_target: None,
                ops: Operations { load: LoadOp::Clear(Color::BLACK), store: StoreOp::Store },
            })
        };
        {
            let mut pass = encoder.begin_render_pass(&RenderPassDescriptor {
                label: Some("shadow"),
                depth_stencil_attachment: depth_attachment(&self.shadow, Some(1.0)),
                timestamp_writes: set.filter(|_| !culls && !traces).map(|query_set| RenderPassTimestampWrites {
                    query_set,
                    beginning_of_pass_write_index: Some(0),
                    end_of_pass_write_index: None,
                }),
                ..Default::default()
            });
            pass.set_pipeline(&self.shadow_pipeline);
            pass.set_bind_group(1, &self.empty, &[]);
            self.draw(&mut pass, &self.light);
        }
        set.filter(|_| traces).inspect(|s| encoder.write_timestamp(s, 6));
        {
            let mut pass = encoder.begin_render_pass(&RenderPassDescriptor {
                label: Some("depth"),
                depth_stencil_attachment: depth_attachment(&self.targets.depth, Some(0.0)),
                ..Default::default()
            });
            pass.set_pipeline(&self.depth_pipeline);
            pass.set_bind_group(1, &self.empty, &[]);
            self.draw(&mut pass, &self.camera);
        }
        set.filter(|_| traces).inspect(|s| encoder.write_timestamp(s, 7));
        {
            let mut pass = encoder.begin_render_pass(&RenderPassDescriptor {
                label: Some("occlusion"),
                color_attachments: &[color(&self.targets.occlusion)],
                timestamp_writes: set.filter(|_| traces).map(|query_set| RenderPassTimestampWrites {
                    query_set,
                    beginning_of_pass_write_index: Some(3),
                    end_of_pass_write_index: Some(4),
                }),
                ..Default::default()
            });
            pass.set_pipeline(&self.occlusion_pipeline);
            pass.set_bind_group(0, &self.all_set, &[]);
            pass.set_bind_group(1, &self.targets.occlusion_set, &[]);
            if let Some(traced) = &self.traced {
                pass.set_bind_group(2, self.bindless.as_ref().unwrap(), &[]);
                pass.set_bind_group(3, &traced.set, &[]);
            }
            if self.traced.as_ref().is_some_and(|t| t.keep) {
                pass.set_vertex_buffer(0, self.vertices.slice(..));
                pass.set_index_buffer(self.indices.slice(..), IndexFormat::Uint32);
            }
            pass.draw(0..3, 0..1);
        }
        {
            let mut pass = encoder.begin_render_pass(&RenderPassDescriptor {
                label: Some("surface"),
                color_attachments: &[color(&self.targets.hdr)],
                depth_stencil_attachment: depth_attachment(&self.targets.depth, None),
                ..Default::default()
            });
            pass.set_pipeline(&self.surface_pipeline);
            pass.set_bind_group(1, &self.targets.surface_set, &[]);
            if let Some(set) = &self.bindless {
                pass.set_bind_group(2, set, &[]);
            }
            self.draw(&mut pass, &self.camera);
            pass.set_pipeline(&self.sky_pipeline);
            pass.draw(0..3, 0..1);
        }
        set.filter(|_| traces).inspect(|s| encoder.write_timestamp(s, 8));
        {
            let mut pass = encoder.begin_render_pass(&RenderPassDescriptor {
                label: Some("output"),
                color_attachments: &[color(output)],
                timestamp_writes: set.map(|query_set| RenderPassTimestampWrites {
                    query_set,
                    beginning_of_pass_write_index: None,
                    end_of_pass_write_index: Some(1),
                }),
                ..Default::default()
            });
            pass.set_pipeline(&self.output_pipeline);
            pass.set_bind_group(0, &self.all_set, &[]);
            pass.set_bind_group(1, &self.targets.output_set, &[]);
            pass.draw(0..3, 0..1);
        }
        let times = self.timing.as_mut().filter(|_| self.times_wanted).map(|t| {
            encoder.resolve_query_set(&t.queries, 0..if traces { TIMES as u32 } else { 2 }, &t.resolve, 0);
            let to = t.readback[t.next].clone();
            t.next = (t.next + 1) % t.readback.len();
            encoder.copy_buffer_to_buffer(&t.resolve, 0, &to, 0, TIMES as u64 * 8);
            to
        });
        (self.queue.submit([encoder.finish()]), times)
    }
}
