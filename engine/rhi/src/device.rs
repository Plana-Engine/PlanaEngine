use std::collections::HashMap;
use std::marker::PhantomData;
use std::path::PathBuf;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Mutex, MutexGuard, OnceLock, PoisonError};

use bytemuck::NoUninit;
use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_platform::crash::catch_panic;
use wgpu::Features;

use crate::bind_groups::BindGroups;
use crate::gpu_timer::FramesInFlight;
use crate::pass_marks::{FrameEncoder, PassMarks, StopRecord};
use crate::pipeline_cache::PipelineCacheFile;
use crate::pipelines::{Fallbacks, GroupLayout, Samplers};
use crate::reflection::{Binding, ModuleReflection};
use crate::renderdoc;
use crate::shaders::{ShaderName, ShaderSource};
use crate::surface::{VSync, Window, WindowSurface, make_surface};
use crate::vulkan;

pub struct GpuConfig {
    /// Reports wrong use of Vulkan through the log. Needs the validation layer of the Vulkan SDK.
    pub validation: bool,
    pub shaders: ShaderSource,
    /// What the next start should know: the finished pipelines, and whether the graphics card stopped. `None` makes the
    /// pipelines again.
    pub cache_folder: Option<PathBuf>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RayTracing {
    Supported,
    Unsupported,
}

pub struct Gpu {
    pub device: wgpu::Device,
    pub queue: wgpu::Queue,
    pub adapter: wgpu::AdapterInfo,
    pub ray_tracing: RayTracing,
    /// How much of the memory of the graphics card the engine uses at most. The rest is for other programs.
    pub memory_limit_bytes: u64,
    pub(crate) samplers: Mutex<Samplers>,
    pub(crate) fallbacks: Fallbacks,
    pub(crate) bind_groups: Mutex<BindGroups>,
    shaders: ShaderSource,
    modules: Mutex<HashMap<ShaderName, SharedModule>>,
    is_closing: AtomicBool,
    layouts: Mutex<HashMap<GroupKey, Arc<GroupLayout>>>,
    pipeline_cache: Option<PipelineCacheFile>,
    frames_in_flight: FramesInFlight,
    stop_record: Option<StopRecord>,
    /// Only while a stop is remembered, as they take time in every frame.
    pass_marks: Option<Arc<PassMarks>>,
    /// What went wrong since the last `check`.
    fault: Arc<Mutex<Option<Error>>>,
}

/// Pipelines are made at the same time and share their shaders, so the first one builds a shader and the others wait.
type SharedModule = Arc<OnceLock<Result<Arc<ShaderModule>>>>;

type GroupKey = (Vec<Binding>, wgpu::ShaderStages);

pub(crate) struct ShaderModule {
    pub title: String,
    pub module: wgpu::ShaderModule,
    pub reflection: ModuleReflection,
    /// By entry point. See `make_alone`.
    making: HashMap<String, Mutex<()>>,
}

impl ShaderModule {
    /// Held while the driver makes a pipeline that ends in this entry point. When NVIDIA's driver 610.88 made several
    /// from one entry point at the same moment, the first draw with one of them reset the graphics card now and then.
    /// Pipelines of different entry points are still made side by side.
    pub fn make_alone(&self, entry: &str) -> MutexGuard<'_, ()> {
        let making = &self.making[entry];
        making.lock().unwrap_or_else(PoisonError::into_inner)
    }
}

fn needed_features() -> Features {
    Features::ADDRESS_MODE_CLAMP_TO_BORDER
        | Features::DEPTH_CLIP_CONTROL
        | Features::DEPTH32FLOAT_STENCIL8
        | Features::FLOAT32_FILTERABLE
        | Features::IMMEDIATES
        | Features::INDIRECT_FIRST_INSTANCE
        | Features::MULTI_DRAW_INDIRECT_COUNT
        | Features::PARTIALLY_BOUND_BINDING_ARRAY
        | Features::PASSTHROUGH_SHADERS
        | Features::SAMPLED_TEXTURE_AND_STORAGE_BUFFER_ARRAY_NON_UNIFORM_INDEXING
        | Features::SHADER_DRAW_INDEX
        | Features::TEXTURE_BINDING_ARRAY
        | Features::TEXTURE_COMPRESSION_BC
}

/// Taken where the card has them.
fn useful_features() -> Features {
    Features::EXPERIMENTAL_RAY_QUERY
        | Features::PIPELINE_CACHE
        | Features::POLYGON_MODE_LINE
        | Features::TIMESTAMP_QUERY
        | Features::TIMESTAMP_QUERY_INSIDE_ENCODERS
}

fn unusable(message: impl Into<String>) -> Error {
    Error::new(ErrorCode::DeviceLost, message)
}

/// Keeps the first fault, since the others often come from it.
fn note_fault(faults: &Mutex<Option<Error>>, fault: Error) {
    log::error!("{}", fault.message);
    faults
        .lock()
        .unwrap_or_else(PoisonError::into_inner)
        .get_or_insert(fault);
}

fn open_vulkan(validation: bool) -> wgpu::Instance {
    let mut description = wgpu::InstanceDescriptor::new_without_display_handle();
    description.backends = wgpu::Backends::VULKAN;
    description.flags = if validation {
        wgpu::InstanceFlags::debugging()
    } else if renderdoc::is_attached() {
        // Names what a capture shows.
        wgpu::InstanceFlags::DEBUG
    } else {
        wgpu::InstanceFlags::empty()
    };
    wgpu::Instance::new(description)
}

fn find_card(
    instance: &wgpu::Instance,
    window: Option<&wgpu::Surface<'static>>,
) -> Result<wgpu::Adapter> {
    pollster::block_on(instance.request_adapter(&wgpu::RequestAdapterOptions {
        power_preference: wgpu::PowerPreference::HighPerformance,
        compatible_surface: window,
        ..Default::default()
    }))
    .map_err(|error| unusable(format!("No graphics card with Vulkan was found: {error}")))
}

fn check_features(adapter: &wgpu::Adapter) -> Result<()> {
    let missing = needed_features() - adapter.features();
    if missing.is_empty() {
        return Ok(());
    }
    let mut names = missing
        .iter_names()
        .map(|(name, _)| name)
        .collect::<Vec<_>>();
    names.sort_unstable();
    Err(unusable(format!(
        "{} cannot run the engine. It lacks {}. A newer driver may help.",
        adapter.get_info().name,
        names.join(", ")
    )))
}

/// Whether this PC can run the engine. Takes a second or more where the driver is not loaded yet.
pub fn check_graphics() -> Result<()> {
    check_features(&find_card(&open_vulkan(false), None)?)
}

/// Not a driver that draws in software.
pub(crate) fn has_graphics_card() -> bool {
    let card = find_card(&open_vulkan(false), None);
    card.is_ok_and(|card| card.get_info().device_type != wgpu::DeviceType::Cpu)
}

impl Gpu {
    /// The graphics card works on one frame while the CPU prepares the next.
    pub const FRAMES_IN_FLIGHT: usize = 2;

    /// How sharp the textures of materials stay on slanted surfaces, from 1 to 16. Returns whether it changed, as
    /// groups that were bound before keep the value they have.
    pub fn set_material_anisotropy(&self, anisotropy: u16) -> bool {
        let mut samplers = self.samplers.lock().unwrap_or_else(PoisonError::into_inner);
        samplers.set_material_anisotropy(&self.device, anisotropy)
    }

    /// Without a window.
    pub fn open(config: GpuConfig) -> Result<Self> {
        let instance = open_vulkan(config.validation);
        Self::open_on(&find_card(&instance, None)?, config)
    }

    /// On a graphics card that can show pictures in the window.
    pub fn open_for_window(
        config: GpuConfig,
        window: impl Window,
        vsync: VSync,
    ) -> Result<(Self, WindowSurface)> {
        let instance = open_vulkan(config.validation);
        let window: Arc<dyn Window> = Arc::new(window);
        let surface = make_surface(&instance, &window)?;
        let adapter = find_card(&instance, Some(&surface))?;
        let gpu = Self::open_on(&adapter, config)?;
        let surface = WindowSurface::new(instance, &adapter, window, surface, vsync)?;
        Ok((gpu, surface))
    }

    fn open_on(adapter: &wgpu::Adapter, config: GpuConfig) -> Result<Self> {
        let info = adapter.get_info();
        check_features(adapter)?;
        let features = needed_features() | (useful_features() & adapter.features());
        let (device, queue) = vulkan::open_device(
            adapter,
            wgpu::DeviceDescriptor {
                label: Some("plana"),
                required_features: features,
                required_limits: adapter.limits(),
                // Blocks of 8 to 64 MB. The usual 128 to 256 MB leave much of the last ones empty.
                memory_hints: wgpu::MemoryHints::MemoryUsage,
                ..Default::default()
            },
        )?;
        log::info!("Graphics device: {} ({})", info.name, info.driver_info);
        let fault = Arc::<Mutex<Option<Error>>>::default();
        let faults = Arc::clone(&fault);
        device.on_uncaptured_error(Arc::new(move |error: wgpu::Error| {
            note_fault(&faults, Error::new(ErrorCode::Internal, error.to_string()));
        }));
        let faults = Arc::clone(&fault);
        device.set_device_lost_callback(move |reason, message| {
            if reason != wgpu::DeviceLostReason::Destroyed {
                let message = format!("The graphics device was lost: {message}");
                note_fault(&faults, unusable(message));
            }
        });
        let cache_folder = config.cache_folder.as_deref();
        let stop_record = cache_folder.map(StopRecord::new);
        let pass_marks = match &stop_record {
            Some(record) if record.is_recent() => PassMarks::new(&device)?.map(Arc::new),
            _ => None,
        };
        let pipeline_cache = cache_folder.and_then(|folder| {
            PipelineCacheFile::open(&device, folder.join("gpu_pipelines.cache"))
        });
        Ok(Self {
            samplers: Mutex::new(Samplers::new(&device)),
            fallbacks: Fallbacks::new(&device),
            bind_groups: Mutex::default(),
            ray_tracing: if features.contains(Features::EXPERIMENTAL_RAY_QUERY) {
                RayTracing::Supported
            } else {
                RayTracing::Unsupported
            },
            memory_limit_bytes: vulkan::device_memory_bytes(adapter) / 4 * 3,
            device,
            queue,
            adapter: info,
            shaders: config.shaders,
            modules: Mutex::default(),
            is_closing: AtomicBool::new(false),
            layouts: Mutex::default(),
            pipeline_cache,
            frames_in_flight: FramesInFlight::default(),
            stop_record,
            pass_marks,
            fault,
        })
    }

    pub fn inspect(&self) -> Json {
        json_object! {
            "name": self.adapter.name.as_str(),
            "driver": self.adapter.driver_info.as_str(),
            "ray_tracing": self.ray_tracing == RayTracing::Supported,
        }
    }

    /// Fails with the first thing that went wrong on the device since the last call. After `ErrorCode::DeviceLost` only
    /// a new `Gpu` can draw.
    pub fn check(&self) -> Result<()> {
        let mut fault = self.fault.lock().unwrap_or_else(PoisonError::into_inner);
        match fault.take() {
            Some(fault) if fault.code == ErrorCode::DeviceLost => {
                Err(self.explain_loss(&fault.message))
            }
            fault => fault.map_or(Ok(()), Err),
        }
    }

    /// With what the driver knows of it, which may only be asked for a device that is lost.
    fn explain_loss(&self, message: &str) -> Error {
        let fault = vulkan::describe_fault(&self.device);
        self.explain_stop(message, fault)
    }

    /// With where the graphics card stopped, if it had stopped before. The next `Gpu` can tell it from now on.
    fn explain_stop(&self, message: &str, fault: Option<String>) -> Error {
        if let Some(record) = &self.stop_record {
            record.renew();
        }
        let place = self.pass_marks.as_ref().map(|marks| marks.describe());
        let message = std::iter::once(message.trim_end_matches('.').to_owned());
        let message = message.chain(place).chain(fault);
        unusable(message.collect::<Vec<_>>().join(". "))
    }

    /// For the commands of a frame whose passes a `GpuTimer` tells apart.
    pub fn frame_encoder(&self) -> FrameEncoder {
        FrameEncoder::new(&self.device, self.pass_marks.clone())
    }

    /// Waits until the graphics card is less than `FRAMES_IN_FLIGHT` frames behind. Takes what the last `submit` of the
    /// frame returned.
    pub fn end_frame(&self, last_commands: Option<wgpu::SubmissionIndex>) -> Result<()> {
        self.bind_groups
            .lock()
            .unwrap_or_else(PoisonError::into_inner)
            .end_frame();
        let oldest = last_commands
            .and_then(|commands| self.frames_in_flight.add(commands, Self::FRAMES_IN_FLIGHT));
        let poll = oldest.map_or(wgpu::PollType::Poll, |frame| wgpu::PollType::Wait {
            submission_index: Some(frame),
            timeout: None,
        });
        self.poll(poll)?;
        self.check()
    }

    /// In place of `end_frame`: waits until the graphics card has nothing left to do.
    pub fn finish_frame(&self, last_commands: Option<wgpu::SubmissionIndex>) -> Result<()> {
        self.end_frame(last_commands)?;
        self.poll(wgpu::PollType::wait_indefinitely())?;
        self.check()
    }

    /// Lets wgpu notice what the graphics card has finished. It panics on a lost device.
    pub(crate) fn poll(&self, poll: wgpu::PollType) -> Result<()> {
        let polled = catch_panic(|| self.device.poll(poll)).and_then(|polled| {
            polled.map_err(|error| Error::new(ErrorCode::Internal, error.to_string()))
        });
        polled.map(drop).or_else(|error| {
            self.check()?;
            let error = error.message;
            let message = format!("The graphics device did not answer: {error}");
            Err(self.explain_stop(&message, None))
        })
    }

    /// For a new pipeline.
    pub(crate) fn pipeline_cache(&self) -> Option<&wgpu::PipelineCache> {
        let file = self.pipeline_cache.as_ref()?;
        file.was_used.store(true, Ordering::Relaxed);
        Some(&file.cache)
    }

    /// Writes the pipelines made until now for the next start, if there are new ones.
    pub fn save_pipelines(&self) {
        if let Some(cache) = &self.pipeline_cache {
            cache.save();
        }
    }

    /// Builds the changed shaders of the engine and those of `write_shader` side by side, so that the pipelines after it
    /// find them ready. Leaves what does not build to the pipelines, which tell why.
    pub fn prepare_shaders(&self, written: &[ShaderName]) {
        std::thread::scope(|scope| {
            for shader in written {
                scope.spawn(|| self.shader(shader));
            }
            self.shaders.build_all(&self.is_closing);
        });
    }

    /// Whoever waits for shaders on another thread gets an error instead, so that the program can end.
    pub fn stop_building_shaders(&self) {
        self.is_closing.store(true, Ordering::Relaxed);
    }

    /// Makes the shaders of the next pipelines from the files as they are then.
    pub fn forget_shaders(&self) {
        self.modules
            .lock()
            .unwrap_or_else(PoisonError::into_inner)
            .clear();
    }

    /// Makes a shader of code that is not in the shader folder. The title tells it from others.
    pub fn write_shader(&self, title: &str, code: &str) -> Result<ShaderName> {
        self.shaders.add_code(title, code)
    }

    pub(crate) fn shader(&self, name: &ShaderName) -> Result<Arc<ShaderModule>> {
        let modules = || self.modules.lock().unwrap_or_else(PoisonError::into_inner);
        let shared = Arc::clone(modules().entry(name.clone()).or_default());
        let module = shared.get_or_init(|| self.build_shader(name)).clone();
        // Whoever asks again after a mistake may find it corrected.
        if module.is_err() {
            modules().retain(|_, kept| !Arc::ptr_eq(kept, &shared));
        }
        module
    }

    fn build_shader(&self, name: &ShaderName) -> Result<Arc<ShaderModule>> {
        if self.is_closing.load(Ordering::Relaxed) {
            return Err(Error::new(ErrorCode::Cancelled, "the renderer is closing"));
        }
        let built = self.shaders.build(name)?;
        Ok(Arc::new(ShaderModule {
            module: vulkan::create_shader_module(
                &self.device,
                &built.title,
                &built.spirv,
                &built.reflection.entry_points,
            ),
            title: built.title,
            making: {
                let entries = built.reflection.entry_points.iter();
                entries
                    .map(|entry| (entry.name.clone(), Mutex::default()))
                    .collect()
            },
            reflection: built.reflection,
        }))
    }

    /// The same bindings always give the same layout, so a group made for one pipeline fits all of them.
    pub(crate) fn group_layout(
        &self,
        bindings: &[Binding],
        stages: wgpu::ShaderStages,
    ) -> Arc<GroupLayout> {
        let mut layouts = self.layouts.lock().unwrap_or_else(PoisonError::into_inner);
        let key = (bindings.to_vec(), stages);
        let layout = layouts
            .entry(key)
            .or_insert_with(|| Arc::new(GroupLayout::new(&self.device, bindings, stages)));
        Arc::clone(layout)
    }

    /// A texture that passes draw into and later ones read.
    pub fn target(
        &self,
        label: &str,
        size: (u32, u32),
        format: wgpu::TextureFormat,
    ) -> TargetTexture {
        let texture = self.device.create_texture(&wgpu::TextureDescriptor {
            label: Some(label),
            size: wgpu::Extent3d {
                width: size.0,
                height: size.1,
                depth_or_array_layers: 1,
            },
            mip_level_count: 1,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format,
            usage: wgpu::TextureUsages::RENDER_ATTACHMENT
                | wgpu::TextureUsages::TEXTURE_BINDING
                | wgpu::TextureUsages::COPY_SRC
                | wgpu::TextureUsages::COPY_DST,
            view_formats: &[],
            texture_binding_view_dimension: None,
        });
        // A shader reads the depth of a depth and stencil texture, a pass writes both.
        let read_view = texture.create_view(&wgpu::TextureViewDescriptor {
            aspect: if format.has_stencil_aspect() {
                wgpu::TextureAspect::DepthOnly
            } else {
                wgpu::TextureAspect::All
            },
            ..Default::default()
        });
        TargetTexture {
            view: texture.create_view(&wgpu::TextureViewDescriptor::default()),
            read_view,
            texture,
        }
    }

    /// Drops the value when the graphics card has finished all that was submitted until now. For what wgpu does not see
    /// in use, such as the meshes of a `RayScene`.
    pub fn release_after_use(&self, value: impl Send + 'static) {
        self.queue.on_submitted_work_done(move || drop(value));
    }

    /// The first mip and layer, its rows without gaps. Waits for everything handed to the queue.
    pub fn read_texture(&self, texture: &wgpu::Texture) -> Result<Vec<u8>> {
        let Some(texel_bytes) = texture.format().block_copy_size(None) else {
            bail!("A {:?} texture cannot be read back.", texture.format());
        };
        let row_bytes = texture.width() * texel_bytes;
        let padded_bytes = row_bytes.next_multiple_of(wgpu::COPY_BYTES_PER_ROW_ALIGNMENT);
        let buffer = self.device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("texture read back"),
            size: u64::from(padded_bytes) * u64::from(texture.height()),
            usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
            mapped_at_creation: false,
        });
        let mut encoder = self
            .device
            .create_command_encoder(&wgpu::CommandEncoderDescriptor::default());
        encoder.copy_texture_to_buffer(
            texture.as_image_copy(),
            wgpu::TexelCopyBufferInfo {
                buffer: &buffer,
                layout: wgpu::TexelCopyBufferLayout {
                    offset: 0,
                    bytes_per_row: Some(padded_bytes),
                    rows_per_image: None,
                },
            },
            wgpu::Extent3d {
                depth_or_array_layers: 1,
                ..texture.size()
            },
        );
        self.queue.submit([encoder.finish()]);
        let rows = self.read_mapped(&buffer)?;
        Ok(rows
            .chunks(padded_bytes as usize)
            .flat_map(|row| &row[..row_bytes as usize])
            .copied()
            .collect())
    }

    /// Of a buffer made with `COPY_SRC`. Waits for everything handed to the queue.
    pub fn read_buffer(&self, source: &wgpu::Buffer) -> Result<Vec<u8>> {
        let buffer = self.device.create_buffer(&wgpu::BufferDescriptor {
            label: Some("buffer read back"),
            size: source.size(),
            usage: wgpu::BufferUsages::COPY_DST | wgpu::BufferUsages::MAP_READ,
            mapped_at_creation: false,
        });
        let mut encoder = self
            .device
            .create_command_encoder(&wgpu::CommandEncoderDescriptor::default());
        encoder.copy_buffer_to_buffer(source, 0, &buffer, 0, None);
        self.queue.submit([encoder.finish()]);
        self.read_mapped(&buffer)
    }

    /// Of a buffer made with `MAP_READ`.
    fn read_mapped(&self, buffer: &wgpu::Buffer) -> Result<Vec<u8>> {
        let lost = |error: &dyn std::fmt::Display| {
            unusable(format!("The graphics device gave nothing back: {error}"))
        };
        buffer.map_async(wgpu::MapMode::Read, .., |_| {});
        self.poll(wgpu::PollType::wait_indefinitely())?;
        let view = buffer.get_mapped_range(..).map_err(|error| lost(&error))?;
        Ok(view.to_vec())
    }
}

/// What the owner of the device drops after it may still be in use where wgpu does not see it.
impl Drop for Gpu {
    fn drop(&mut self) {
        // It only fails on a lost device, which has been told of.
        _ = self.poll(wgpu::PollType::wait_indefinitely());
        self.save_pipelines();
    }
}

pub struct TargetTexture {
    pub texture: wgpu::Texture,
    /// To draw into.
    pub view: wgpu::TextureView,
    /// For shaders.
    pub read_view: wgpu::TextureView,
}

/// A list that shaders read and the CPU writes. It grows with what is written.
pub struct StorageBuffer<T> {
    pub buffer: wgpu::Buffer,
    label: &'static str,
    usage: wgpu::BufferUsages,
    element: PhantomData<fn(T)>,
}

impl<T: NoUninit> StorageBuffer<T> {
    pub fn new(gpu: &Gpu, label: &'static str) -> Self {
        Self::with_usage(gpu, label, wgpu::BufferUsages::STORAGE)
    }

    pub fn with_usage(gpu: &Gpu, label: &'static str, usage: wgpu::BufferUsages) -> Self {
        let usage = usage | wgpu::BufferUsages::COPY_DST;
        Self {
            buffer: Self::allocate(gpu, label, usage, 1),
            label,
            usage,
            element: PhantomData,
        }
    }

    fn allocate(
        gpu: &Gpu,
        label: &str,
        usage: wgpu::BufferUsages,
        elements: usize,
    ) -> wgpu::Buffer {
        let bytes = (elements * size_of::<T>()) as u64;
        gpu.device.create_buffer(&wgpu::BufferDescriptor {
            label: Some(label),
            size: bytes.next_multiple_of(wgpu::COPY_BUFFER_ALIGNMENT),
            usage,
            mapped_at_creation: false,
        })
    }

    /// Makes room without keeping what is in it.
    pub fn reserve(&mut self, gpu: &Gpu, elements: usize) {
        if (elements * size_of::<T>()) as u64 > self.buffer.size() {
            let elements = elements.next_power_of_two();
            self.buffer = Self::allocate(gpu, self.label, self.usage, elements);
        }
    }

    pub fn write(&mut self, gpu: &Gpu, values: &[T]) {
        self.reserve(gpu, values.len());
        if !values.is_empty() {
            gpu.queue
                .write_buffer(&self.buffer, 0, bytemuck::cast_slice(values));
        }
    }
}
