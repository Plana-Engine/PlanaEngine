//! Pipelines with the layouts that their shaders ask for, and binding groups filled by the names in the shaders.

use std::collections::{BTreeMap, HashSet};
use std::sync::{Arc, PoisonError};

use plana_core::bail;
use plana_core::error::Result;
use wgpu::{ShaderStages, TextureViewDimension};

use crate::device::{Gpu, RayTracing, ShaderModule};
use crate::reflection::{Binding, BindingKind};
use crate::shaders::ShaderName;

/// The samplers of the engine. A shader gets them by their names, nobody binds them.
pub(crate) struct Samplers {
    linear_clamp: wgpu::Sampler,
    nearest_clamp: wgpu::Sampler,
    material: wgpu::Sampler,
    material_anisotropy: u16,
    shadow_compare: wgpu::Sampler,
}

fn linear_sampler() -> wgpu::SamplerDescriptor<'static> {
    wgpu::SamplerDescriptor {
        label: Some("LinearClamp"),
        mag_filter: wgpu::FilterMode::Linear,
        min_filter: wgpu::FilterMode::Linear,
        mipmap_filter: wgpu::MipmapFilterMode::Linear,
        ..Default::default()
    }
}

fn material_sampler(device: &wgpu::Device, anisotropy: u16) -> wgpu::Sampler {
    device.create_sampler(&wgpu::SamplerDescriptor {
        label: Some("MaterialSampler"),
        address_mode_u: wgpu::AddressMode::Repeat,
        address_mode_v: wgpu::AddressMode::Repeat,
        address_mode_w: wgpu::AddressMode::Repeat,
        anisotropy_clamp: anisotropy,
        ..linear_sampler()
    })
}

impl Samplers {
    pub fn new(device: &wgpu::Device) -> Self {
        const ANISOTROPY: u16 = 8;
        let nearest = wgpu::SamplerDescriptor {
            label: Some("NearestClamp"),
            ..Default::default()
        };
        let shadow = wgpu::SamplerDescriptor {
            label: Some("ShadowCompare"),
            address_mode_u: wgpu::AddressMode::ClampToBorder,
            address_mode_v: wgpu::AddressMode::ClampToBorder,
            address_mode_w: wgpu::AddressMode::ClampToBorder,
            border_color: Some(wgpu::SamplerBorderColor::OpaqueWhite),
            compare: Some(wgpu::CompareFunction::LessEqual),
            mipmap_filter: wgpu::MipmapFilterMode::Nearest,
            ..linear_sampler()
        };
        Self {
            linear_clamp: device.create_sampler(&linear_sampler()),
            nearest_clamp: device.create_sampler(&nearest),
            material: material_sampler(device, ANISOTROPY),
            material_anisotropy: ANISOTROPY,
            shadow_compare: device.create_sampler(&shadow),
        }
    }

    pub fn set_material_anisotropy(&mut self, device: &wgpu::Device, anisotropy: u16) -> bool {
        let changed = self.material_anisotropy != anisotropy;
        if changed {
            self.material = material_sampler(device, anisotropy);
            self.material_anisotropy = anisotropy;
        }
        changed
    }

    fn find(&self, name: &str) -> Option<&wgpu::Sampler> {
        match name {
            "LinearClamp" => Some(&self.linear_clamp),
            "NearestClamp" => Some(&self.nearest_clamp),
            "MaterialSampler" => Some(&self.material),
            "ShadowCompare" => Some(&self.shadow_compare),
            _ => None,
        }
    }
}

/// Stand in for what a frame does not have, as a group must be full. Black textures and buffers of zeros.
pub(crate) struct Fallbacks {
    flat: wgpu::TextureView,
    flat_array: wgpu::TextureView,
    cube: wgpu::TextureView,
    cube_array: wgpu::TextureView,
    volume: wgpu::TextureView,
    whole_numbers: wgpu::TextureView,
    zeros: wgpu::Buffer,
    written: wgpu::Buffer,
}

impl Fallbacks {
    pub fn new(device: &wgpu::Device) -> Self {
        let texture = |dimension, layers, format| {
            device.create_texture(&wgpu::TextureDescriptor {
                label: Some("fallback"),
                size: wgpu::Extent3d {
                    width: 1,
                    height: 1,
                    depth_or_array_layers: layers,
                },
                mip_level_count: 1,
                sample_count: 1,
                dimension,
                format,
                usage: wgpu::TextureUsages::TEXTURE_BINDING,
                view_formats: &[],
                texture_binding_view_dimension: None,
            })
        };
        let view = |texture: &wgpu::Texture, dimension| {
            texture.create_view(&wgpu::TextureViewDescriptor {
                dimension: Some(dimension),
                ..Default::default()
            })
        };
        let buffer = || {
            device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("fallback"),
                size: 64 * 1024,
                usage: wgpu::BufferUsages::STORAGE,
                mapped_at_creation: false,
            })
        };
        let color = wgpu::TextureFormat::Rgba8Unorm;
        let flat = texture(wgpu::TextureDimension::D2, 1, color);
        // Of depth, as shadow maps are compared, which no color can be.
        let layers = texture(
            wgpu::TextureDimension::D2,
            1,
            wgpu::TextureFormat::Depth16Unorm,
        );
        let sides = texture(wgpu::TextureDimension::D2, 6, color);
        let volume = texture(wgpu::TextureDimension::D3, 1, color);
        let numbers = wgpu::TextureFormat::R32Uint;
        let whole_numbers = texture(wgpu::TextureDimension::D2, 1, numbers);
        Self {
            flat: view(&flat, TextureViewDimension::D2),
            flat_array: view(&layers, TextureViewDimension::D2Array),
            cube: view(&sides, TextureViewDimension::Cube),
            cube_array: view(&sides, TextureViewDimension::CubeArray),
            volume: view(&volume, TextureViewDimension::D3),
            whole_numbers: view(&whole_numbers, TextureViewDimension::D2),
            zeros: buffer(),
            written: buffer(),
        }
    }

    /// `table` is what an empty table of textures holds.
    fn find<'a>(
        &'a self,
        kind: BindingKind,
        table: &'a [&'a wgpu::TextureView],
    ) -> Option<wgpu::BindingResource<'a>> {
        let view = match kind {
            BindingKind::Texture {
                sample_type: wgpu::TextureSampleType::Uint | wgpu::TextureSampleType::Sint,
                ..
            } => &self.whole_numbers,
            BindingKind::Texture { count: Some(_), .. } => {
                return Some(wgpu::BindingResource::TextureViewArray(table));
            }
            BindingKind::Texture { dimension, .. } => match dimension {
                TextureViewDimension::D2Array => &self.flat_array,
                TextureViewDimension::Cube => &self.cube,
                TextureViewDimension::CubeArray => &self.cube_array,
                TextureViewDimension::D3 => &self.volume,
                TextureViewDimension::D1 | TextureViewDimension::D2 => &self.flat,
            },
            BindingKind::Buffer { writable: false } => return Some(self.zeros.as_entire_binding()),
            BindingKind::Buffer { writable: true } => {
                return Some(self.written.as_entire_binding());
            }
            BindingKind::Sampler
            | BindingKind::ComparisonSampler
            | BindingKind::WrittenTexture { .. }
            | BindingKind::AccelerationStructure => return None,
        };
        Some(wgpu::BindingResource::TextureView(view))
    }
}

#[derive(Clone, Copy)]
pub enum BindResource<'a> {
    Texture(&'a wgpu::TextureView),
    /// A table. The places after the last one stay empty.
    Textures(&'a [&'a wgpu::TextureView]),
    Buffer(&'a wgpu::Buffer),
    AccelerationStructure(&'a wgpu::Tlas),
    /// Black or zero, for what the shader leaves alone in this pass.
    Nothing,
}

impl<'a> From<&'a wgpu::TextureView> for BindResource<'a> {
    fn from(view: &'a wgpu::TextureView) -> Self {
        Self::Texture(view)
    }
}
impl<'a> From<Option<&'a wgpu::TextureView>> for BindResource<'a> {
    fn from(view: Option<&'a wgpu::TextureView>) -> Self {
        view.map_or(Self::Nothing, Self::Texture)
    }
}
impl<'a> From<&'a wgpu::Buffer> for BindResource<'a> {
    fn from(buffer: &'a wgpu::Buffer) -> Self {
        Self::Buffer(buffer)
    }
}
impl<'a> From<Option<&'a wgpu::Buffer>> for BindResource<'a> {
    fn from(buffer: Option<&'a wgpu::Buffer>) -> Self {
        buffer.map_or(Self::Nothing, Self::Buffer)
    }
}

impl<'a> From<&'a wgpu::Tlas> for BindResource<'a> {
    fn from(structure: &'a wgpu::Tlas) -> Self {
        Self::AccelerationStructure(structure)
    }
}

pub struct GroupLayout {
    pub layout: wgpu::BindGroupLayout,
    bindings: Vec<Binding>,
}

impl GroupLayout {
    pub(crate) fn new(device: &wgpu::Device, bindings: &[Binding], stages: ShaderStages) -> Self {
        let entries: Vec<_> = (0..)
            .zip(bindings)
            .map(|(place, binding)| layout_entry(place, binding.kind, stages))
            .collect();
        Self {
            layout: device.create_bind_group_layout(&wgpu::BindGroupLayoutDescriptor {
                label: None,
                entries: &entries,
            }),
            bindings: bindings.to_vec(),
        }
    }

    /// Fills the group by the names in the shader. What is not named reads as black or zero.
    pub fn bind(
        &self,
        gpu: &Gpu,
        label: &str,
        resources: &[(&str, BindResource<'_>)],
    ) -> Result<wgpu::BindGroup> {
        self.bind_checked(gpu, label, resources, &|_| false)
    }

    fn bind_checked(
        &self,
        gpu: &Gpu,
        label: &str,
        resources: &[(&str, BindResource<'_>)],
        is_needed: &dyn Fn(u32) -> bool,
    ) -> Result<wgpu::BindGroup> {
        if let Some((name, _)) = resources
            .iter()
            .find(|(name, _)| !self.bindings.iter().any(|binding| binding.name == *name))
        {
            bail!("{label}: the shader has no binding {name}.");
        }
        let empty_table = [&gpu.fallbacks.flat];
        let samplers = gpu.samplers.lock().unwrap_or_else(PoisonError::into_inner);
        let mut entries = Vec::with_capacity(self.bindings.len());
        for (place, binding) in (0..).zip(&self.bindings) {
            let given = resources.iter().find(|(name, _)| binding.name == *name);
            let resource = match given {
                Some((_, BindResource::Texture(view))) => wgpu::BindingResource::TextureView(view),
                Some((_, BindResource::Textures(views))) => {
                    wgpu::BindingResource::TextureViewArray(views)
                }
                Some((_, BindResource::Buffer(buffer))) => buffer.as_entire_binding(),
                Some((_, BindResource::AccelerationStructure(structure))) => structure.as_binding(),
                Some((_, BindResource::Nothing)) | None => {
                    let sampler = samplers.find(&binding.name);
                    let sampler = sampler.map(wgpu::BindingResource::Sampler);
                    let fallback = || gpu.fallbacks.find(binding.kind, &empty_table);
                    let may_be_empty =
                        given.is_some() || is_sampler(binding.kind) || !is_needed(place);
                    match sampler.or_else(fallback) {
                        Some(resource) if may_be_empty => resource,
                        _ => bail!("{label}: nothing is bound to {}.", binding.name),
                    }
                }
            };
            entries.push(wgpu::BindGroupEntry {
                binding: place,
                resource,
            });
        }
        let mut groups = gpu
            .bind_groups
            .lock()
            .unwrap_or_else(PoisonError::into_inner);
        Ok(groups.get(&gpu.device, label, &self.layout, &entries))
    }
}

/// Nobody binds a sampler, as the engine has them all.
fn is_sampler(kind: BindingKind) -> bool {
    matches!(kind, BindingKind::Sampler | BindingKind::ComparisonSampler)
}

fn layout_entry(place: u32, kind: BindingKind, stages: ShaderStages) -> wgpu::BindGroupLayoutEntry {
    let (ty, count) = match kind {
        BindingKind::Sampler => {
            let filtering = wgpu::SamplerBindingType::Filtering;
            (wgpu::BindingType::Sampler(filtering), None)
        }
        BindingKind::ComparisonSampler => {
            let comparison = wgpu::SamplerBindingType::Comparison;
            (wgpu::BindingType::Sampler(comparison), None)
        }
        BindingKind::Texture {
            dimension,
            sample_type,
            count,
        } => {
            let texture = wgpu::BindingType::Texture {
                sample_type,
                view_dimension: dimension,
                multisampled: false,
            };
            (texture, count)
        }
        BindingKind::WrittenTexture { format } => {
            let texture = wgpu::BindingType::StorageTexture {
                access: wgpu::StorageTextureAccess::WriteOnly,
                format,
                view_dimension: TextureViewDimension::D2,
            };
            (texture, None)
        }
        BindingKind::Buffer { writable } => {
            let buffer = wgpu::BindingType::Buffer {
                ty: wgpu::BufferBindingType::Storage {
                    read_only: !writable,
                },
                has_dynamic_offset: false,
                min_binding_size: None,
            };
            (buffer, None)
        }
        BindingKind::AccelerationStructure => {
            let structure = wgpu::BindingType::AccelerationStructure {
                vertex_return: false,
            };
            (structure, None)
        }
    };
    let writable = matches!(kind, BindingKind::Buffer { writable: true });
    wgpu::BindGroupLayoutEntry {
        binding: place,
        // wgpu asks for a feature before a vertex shader may write.
        visibility: if writable {
            stages - ShaderStages::VERTEX
        } else {
            stages
        },
        ty,
        count,
    }
}

#[derive(Clone, Debug)]
pub struct ShaderEntry {
    pub shader: ShaderName,
    pub name: &'static str,
}

impl ShaderEntry {
    /// Of a module of the engine.
    pub fn new(module: &str, name: &'static str) -> Self {
        Self {
            shader: module.into(),
            name,
        }
    }
}

#[derive(Clone)]
pub struct RenderRecipe<'a> {
    pub vertex: ShaderEntry,
    pub fragment: Option<ShaderEntry>,
    pub vertex_buffers: &'a [Option<wgpu::VertexBufferLayout<'a>>],
    pub targets: &'a [Option<wgpu::ColorTargetState>],
    pub depth: Option<wgpu::DepthStencilState>,
    pub primitive: wgpu::PrimitiveState,
}

impl RenderRecipe<'_> {
    /// One triangle over the whole target.
    pub fn fullscreen(module: &str, fragment: &'static str) -> Self {
        Self {
            vertex: ShaderEntry::new("Fullscreen", "VertexMain"),
            fragment: Some(ShaderEntry::new(module, fragment)),
            vertex_buffers: &[],
            targets: &[],
            depth: None,
            primitive: wgpu::PrimitiveState::default(),
        }
    }
}

/// What the shaders of a pipeline read. `P` is wgpu's pipeline.
pub struct Pipeline<P> {
    pub pipeline: P,
    label: String,
    groups: Vec<Option<Arc<GroupLayout>>>,
    declared: BTreeMap<u32, Arc<GroupLayout>>,
    used: HashSet<(u32, u32)>,
}

pub type RenderPipeline = Pipeline<wgpu::RenderPipeline>;
pub type ComputePipeline = Pipeline<wgpu::ComputePipeline>;

impl<P> Pipeline<P> {
    /// The group that all pipelines share at this place, or `None` when no shader of this one reads it.
    pub fn group(&self, group: u32) -> Option<&Arc<GroupLayout>> {
        self.groups.get(group as usize)?.as_ref()
    }

    /// Also when the shaders only declare the group: a line that someone tries out may leave the rest unread.
    pub fn shared_group(&self, group: u32) -> Result<&GroupLayout> {
        let Some(layout) = self.declared.get(&group) else {
            bail!("{}: its shaders have no group {group}.", self.label);
        };
        Ok(layout)
    }

    /// Fills a group of this pipeline's own. Fails when its shaders read something that is not named.
    pub fn bind(
        &self,
        gpu: &Gpu,
        group: u32,
        resources: &[(&str, BindResource<'_>)],
    ) -> Result<wgpu::BindGroup> {
        let layout = self.shared_group(group)?;
        let is_needed = |binding| self.used.contains(&(group, binding));
        layout.bind_checked(gpu, &self.label, resources, &is_needed)
    }
}

/// The layouts of everything that some entry points read together.
struct Reads {
    label: String,
    groups: Vec<Option<Arc<GroupLayout>>>,
    declared: BTreeMap<u32, Arc<GroupLayout>>,
    used: HashSet<(u32, u32)>,
    layout: wgpu::PipelineLayout,
}

impl Reads {
    fn new(gpu: &Gpu, entries: &[(&ShaderModule, &str)]) -> Result<Self> {
        /// A `ParameterBlock` in a set of its own that every module declares alike.
        const OWN_GROUP: u32 = 3;
        let mut groups: BTreeMap<u32, &[Binding]> = BTreeMap::new();
        let mut used = HashSet::new();
        let mut immediate_bytes = 0;
        let mut own_stages = ShaderStages::empty();
        for (module, name) in entries {
            let reflection = &module.reflection;
            let entry = reflection.entry_points.iter().find(|e| e.name == *name);
            let Some(entry) = entry else {
                bail!("Shader {} has no entry point {name}.", module.title);
            };
            immediate_bytes = immediate_bytes.max(reflection.immediate_bytes);
            own_stages |= entry.stage.flags();
            used.extend(&entry.used);
            for &(group, _) in &entry.used {
                let bindings = reflection.groups.get(&group).map_or(&[][..], Vec::as_slice);
                if groups.insert(group, bindings).unwrap_or(bindings) != bindings {
                    bail!(
                        "The shaders of {} disagree about group {group}.",
                        module.title
                    );
                }
            }
        }
        let label = entries.last().map_or(String::new(), |(module, name)| {
            format!("{} {name}", module.title)
        });
        let layout_of = |group, bindings| {
            let stages = if group == OWN_GROUP {
                own_stages
            } else {
                ShaderStages::VERTEX_FRAGMENT | ShaderStages::COMPUTE
            };
            gpu.group_layout(bindings, stages)
        };
        let mut declared = BTreeMap::new();
        for (module, _) in entries {
            for (&group, bindings) in &module.reflection.groups {
                let has_rays = bindings
                    .iter()
                    .any(|binding| binding.kind == BindingKind::AccelerationStructure);
                // Every shader declares the rays, and a card without them takes no layout that has them.
                if has_rays && gpu.ray_tracing == RayTracing::Unsupported {
                    continue;
                }
                let bindings = groups.get(&group).copied().unwrap_or(bindings);
                declared.insert(group, layout_of(group, bindings));
            }
        }
        let count = groups.keys().last().map_or(0, |last| last + 1);
        let groups: Vec<_> = (0..count)
            .map(|group| {
                groups
                    .contains_key(&group)
                    .then(|| Arc::clone(&declared[&group]))
            })
            .collect();
        let layouts: Vec<_> = groups
            .iter()
            .map(|group| group.as_ref().map(|group| &group.layout))
            .collect();
        let layout = gpu
            .device
            .create_pipeline_layout(&wgpu::PipelineLayoutDescriptor {
                label: Some(&label),
                bind_group_layouts: &layouts,
                immediate_size: immediate_bytes,
            });
        Ok(Self {
            label,
            groups,
            declared,
            used,
            layout,
        })
    }

    fn with<P>(self, pipeline: P) -> Pipeline<P> {
        Pipeline {
            pipeline,
            label: self.label,
            groups: self.groups,
            declared: self.declared,
            used: self.used,
        }
    }
}

impl Gpu {
    pub fn render_pipeline(&self, recipe: &RenderRecipe<'_>) -> Result<RenderPipeline> {
        let vertex = self.shader(&recipe.vertex.shader)?;
        let fragment = match &recipe.fragment {
            Some(entry) => Some((self.shader(&entry.shader)?, entry.name)),
            None => None,
        };
        let mut entries = vec![(&*vertex, recipe.vertex.name)];
        entries.extend(fragment.iter().map(|(module, name)| (&**module, *name)));
        let reads = Reads::new(self, &entries)?;
        let pipeline = self
            .device
            .create_render_pipeline(&wgpu::RenderPipelineDescriptor {
                label: Some(&reads.label),
                layout: Some(&reads.layout),
                vertex: wgpu::VertexState {
                    module: &vertex.module,
                    entry_point: Some(recipe.vertex.name),
                    compilation_options: wgpu::PipelineCompilationOptions::default(),
                    buffers: recipe.vertex_buffers,
                },
                primitive: recipe.primitive,
                depth_stencil: recipe.depth.clone(),
                multisample: wgpu::MultisampleState::default(),
                fragment: fragment.as_ref().map(|(module, name)| wgpu::FragmentState {
                    module: &module.module,
                    entry_point: Some(name),
                    compilation_options: wgpu::PipelineCompilationOptions::default(),
                    targets: recipe.targets,
                }),
                multiview_mask: None,
                cache: self.pipeline_cache(),
            });
        Ok(reads.with(pipeline))
    }

    pub fn compute_pipeline(&self, entry: &ShaderEntry) -> Result<ComputePipeline> {
        let module = self.shader(&entry.shader)?;
        let reads = Reads::new(self, &[(&module, entry.name)])?;
        let pipeline = self
            .device
            .create_compute_pipeline(&wgpu::ComputePipelineDescriptor {
                label: Some(&reads.label),
                layout: Some(&reads.layout),
                module: &module.module,
                entry_point: Some(entry.name),
                compilation_options: wgpu::PipelineCompilationOptions::default(),
                cache: self.pipeline_cache(),
            });
        Ok(reads.with(pipeline))
    }
}
