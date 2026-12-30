//! Fog, the haze of the weather and the air between the camera and what it sees. The fog is worked out in a grid of
//! cells along the view.

use plana_core::error::Result;
use plana_core::math::{Mat4, Vec3, Vec4};
use plana_rhi::OWN_GROUP;
use plana_rhi::wgpu;
use plana_rhi::{BindResource, ComputePipeline, Gpu, RenderPipeline, RenderRecipe, ShaderEntry};

use super::taa::halton;
use super::{SharedGroups, TRANSMITTANCE_BLEND, color_attachment};
use crate::globals::FrameView;
use crate::gpu_types::{FOG_FLAG_XY_JITTER, GpuFogParams, columns};
use crate::scene::RenderScene;
use crate::settings::WeatherSettings;
use crate::surface_pipelines::HDR_FORMAT;

/// Of the weather's fog, which `VolumetricSettings` know nothing about.
const WEATHER_RANGE_M: f32 = 160.0;
const WEATHER_CEILING_M: f32 = 120.0;
/// This wind lifts all the loose snow and sand there is.
const GUSTY_WIND_MPS: f32 = 9.0;
/// Cells are about evenly deep up to here, and grow with the distance behind it.
const EVEN_DEPTH_M: f32 = 1.0;
/// A share of all light. Beyond such a change the fog of the last frames would glow on after the light.
const LARGEST_LIGHT_CHANGE: f32 = 0.1;

pub struct Fog {
    inject: ComputePipeline,
    smooth: ComputePipeline,
    integrate: ComputePipeline,
    apply: RenderPipeline,
    params: wgpu::Buffer,
    /// `None` in a frame without fog.
    cells: Option<Cells>,
}

/// Light and density in each cell of the grid.
struct Cells {
    grid: [u32; 3],
    raw: wgpu::Buffer,
    /// Of this frame and the last one, in turn.
    smoothed: [wgpu::Buffer; 2],
    newest: usize,
    integrated: wgpu::Buffer,
    /// `None` when the next frame must not go on from this one.
    last_frame: Option<LastFog>,
}

/// What has to stay alike from frame to frame for the cells to be averaged.
struct LastFog {
    depth: Vec4,
    lights: Vec<f32>,
}

impl Cells {
    fn new(gpu: &Gpu, grid: [u32; 3]) -> Self {
        let buffer = |label| {
            gpu.device.create_buffer(&wgpu::BufferDescriptor {
                label: Some(label),
                size: grid.iter().map(|&cells| u64::from(cells)).product::<u64>()
                    * size_of::<Vec4>() as u64,
                usage: wgpu::BufferUsages::STORAGE,
                mapped_at_creation: false,
            })
        };
        Self {
            grid,
            raw: buffer("fog raw"),
            smoothed: ["fog a", "fog b"].map(buffer),
            newest: 0,
            integrated: buffer("fog integrated"),
            last_frame: None,
        }
    }
}

/// How much of the fog's light has changed, from 0 to 1.
fn light_change(before: &[f32], now: &[f32]) -> f32 {
    if before.len() != now.len() {
        return 1.0;
    }
    let pairs = || before.iter().zip(now);
    let change: f32 = pairs().map(|(a, b)| (a - b).abs()).sum();
    let total: f32 = pairs().map(|(a, b)| a.max(*b)).sum();
    if total > 1.0e-6 { change / total } else { 0.0 }
}

/// The brightness of the sun and of each lamp in the fog.
fn lights_of(scene: &RenderScene) -> Vec<f32> {
    let brightness = |color: Vec3| color.dot(Vec3::new(0.2126, 0.7152, 0.0722)).max(0.0);
    let fog = &scene.volumetrics;
    let environment = &scene.environment;
    let sun = brightness(environment.sun_color * environment.sun_intensity_below_clouds());
    let lamps = scene.local_lights.iter().map(|light| {
        brightness(light.color * light.intensity * light.volumetric_scale)
            * fog.local_light_scatter_scale
    });
    std::iter::once(sun * fog.sun_scatter_scale)
        .chain(lamps)
        .collect()
}

fn add_weather(params: &mut GpuFogParams, weather: &WeatherSettings) {
    const DROPS: Vec3 = Vec3::splat(0.98);
    const BLOWN_SAND: Vec3 = Vec3::new(0.86, 0.66, 0.42);
    let density = weather.air_density_per_m();
    if density <= 0.0 {
        return;
    }
    let albedo = DROPS.lerp(BLOWN_SAND, weather.dust_density_per_m / density);
    let gustiness = (weather.wind_velocity_mps.length() / GUSTY_WIND_MPS).min(1.0);
    params.weather_albedo_and_density = albedo.extend(density).to_array();
    params.weather_travel_m = weather
        .air_travel_m
        .extend(gustiness * gustiness)
        .to_array();
    params.weather_ceiling_m = WEATHER_CEILING_M;
}

impl Fog {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        let compute = |entry| gpu.compute_pipeline(&ShaderEntry::new("Volumetrics", entry));
        let apply = RenderRecipe {
            targets: &[Some(wgpu::ColorTargetState {
                format: HDR_FORMAT,
                blend: Some(TRANSMITTANCE_BLEND),
                write_mask: wgpu::ColorWrites::ALL,
            })],
            ..RenderRecipe::fullscreen("Volumetrics", "ApplyFragment")
        };
        Ok(Self {
            inject: compute("InjectFroxels")?,
            smooth: compute("TemporalFroxels")?,
            integrate: compute("IntegrateFroxels")?,
            apply: gpu.render_pipeline(&apply)?,
            params: gpu.device.create_buffer(&wgpu::BufferDescriptor {
                label: Some("fog params"),
                size: size_of::<GpuFogParams>() as u64,
                usage: wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_DST,
                mapped_at_creation: false,
            }),
            cells: None,
        })
    }

    pub fn forget_last_frame(&mut self) {
        if let Some(cells) = &mut self.cells {
            cells.last_frame = None;
        }
    }

    /// Whether this frame has fog. The air alone is no fog.
    pub fn is_in_frame(&self) -> bool {
        self.cells.is_some()
    }

    pub fn params(&self) -> &wgpu::Buffer {
        &self.params
    }

    /// The fog between the camera and each cell. For the shaders of what is drawn after the fog.
    pub fn in_front_of_cells(&self) -> BindResource<'_> {
        self.cells
            .as_ref()
            .map_or(BindResource::Nothing, |cells| (&cells.integrated).into())
    }

    pub fn is_wanted(scene: &RenderScene) -> bool {
        scene.volumetrics.enabled || scene.weather.air_density_per_m() > 0.0
    }

    /// `beams` are the spot lights whose cones are seen. Before the groups that the passes share.
    pub fn prepare(&mut self, gpu: &Gpu, scene: &RenderScene, view: &FrameView, beams: &[u32]) {
        let fog = &scene.volumetrics;
        let weather_density = scene.weather.air_density_per_m();
        let camera = &view.camera;
        if !Self::is_wanted(scene) || !view.shows_air {
            self.cells = None;
            return;
        }
        let tile = fog.froxel_tile_size_pixels;
        let (width, height) = view.size;
        let grid = [
            width.div_ceil(tile),
            height.div_ceil(tile),
            fog.froxel_slices,
        ];
        let cells = match self.cells.take() {
            Some(cells) if cells.grid == grid => cells,
            _ => Cells::new(gpu, grid),
        };
        let cells = self.cells.insert(cells);

        let near = camera.near_plane_m.max(0.05);
        let range = if weather_density > 0.0 {
            fog.max_distance_m.max(WEATHER_RANGE_M)
        } else {
            fog.max_distance_m
        };
        let far = range.min(camera.far_plane_m).max(near * 2.0);
        let depth = Vec4::new(near, far, (far / EVEN_DEPTH_M).ln_1p(), EVEN_DEPTH_M);
        let lights = lights_of(scene);
        let is_averaged = fog.temporal_blend > 0.0;
        let goes_on = is_averaged
            && cells.last_frame.as_ref().is_some_and(|last| {
                last.depth == depth && light_change(&last.lights, &lights) <= LARGEST_LIGHT_CHANGE
            });
        cells.last_frame = Some(LastFog { depth, lights });
        cells.newest = 1 - cells.newest;

        let camera_moved = camera.world_origin.offset_from(view.previous.camera);
        let previous_from_current =
            view.previous.view_projection * Mat4::from_translation(camera_moved.as_vec3());
        let own_fog = |density| if fog.enabled { density } else { 0.0 };
        let ambient = fog.ambient_radiance_nits * scene.environment.daylight_below_clouds();
        let advanced = &scene.post_process.advanced;
        let mut params = GpuFogParams {
            view_to_camera_relative: columns(&camera.camera_relative_view().inverse()),
            previous_view_proj_from_current: columns(&previous_from_current),
            grid_x: grid[0],
            grid_y: grid[1],
            grid_z: grid[2],
            tile_pixels: tile,
            depth_params: depth.to_array(),
            albedo_and_density: fog.albedo.extend(own_fog(fog.density_per_m)).to_array(),
            height_fog: [
                own_fog(fog.height_density_per_m),
                (fog.base_height_m - camera.world_origin.y) as f32,
                fog.height_falloff_per_m,
                fog.anisotropy,
            ],
            light_scales: [
                fog.sun_scatter_scale,
                fog.local_light_scatter_scale,
                if goes_on { fog.temporal_blend } else { 0.0 },
                f32::from(goes_on),
            ],
            ambient_and_jitter: ambient
                .extend(if is_averaged {
                    halton(view.temporal_frame % 16 + 1, 2)
                } else {
                    0.5
                })
                .to_array(),
            beam_count: beams.len() as u32,
            frame_index: view.temporal_frame,
            history_clamp_scale: advanced.fog_history_clamp_scale,
            beam_shadow_segments: advanced.fog_beam_shadow_segments,
            beam_shadow_taps: advanced.fog_beam_shadow_taps,
            ..Default::default()
        };
        if is_averaged {
            params.flags |= FOG_FLAG_XY_JITTER;
        }
        params.beam_light_indices.as_flattened_mut()[..beams.len()].copy_from_slice(beams);
        add_weather(&mut params, &scene.weather);
        gpu.queue
            .write_buffer(&self.params, 0, bytemuck::bytes_of(&params));
    }

    /// After everything that the light in the fog reads.
    pub fn record_cells(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
    ) -> Result<()> {
        let Some(cells) = &self.cells else {
            return Ok(());
        };
        let current = &cells.smoothed[cells.newest];
        let previous = &cells.smoothed[1 - cells.newest];
        let [columns, rows, slices] = cells.grid;
        let steps: [(_, &[(&str, &wgpu::Buffer)], _); 3] = [
            (&self.inject, &[("Raw", &cells.raw)], slices),
            (
                &self.smooth,
                &[
                    ("Raw", &cells.raw),
                    ("ScatterPrevious", previous),
                    ("ScatterCurrent", current),
                ],
                slices,
            ),
            (
                &self.integrate,
                &[
                    ("ScatterCurrent", current),
                    ("Integrated", &cells.integrated),
                ],
                1,
            ),
        ];
        let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
            label: Some("fog"),
            ..Default::default()
        });
        for (pipeline, buffers, depth) in steps {
            let mut own: Vec<_> = buffers
                .iter()
                .map(|&(name, buffer)| (name, BindResource::Buffer(buffer)))
                .collect();
            own.push(("FogParams", (&self.params).into()));
            let own = pipeline.bind(gpu, &own)?;
            shared.set_for_computing(&mut pass, pipeline);
            pass.set_bind_group(OWN_GROUP, &own, &[]);
            pass.dispatch_workgroups(columns.div_ceil(8), rows.div_ceil(8), depth);
        }
        Ok(())
    }

    /// Lays the fog and the air over the finished surfaces.
    pub fn record(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        depth: &wgpu::TextureView,
        color: &wgpu::TextureView,
    ) -> Result<()> {
        let own = [
            ("FogParams", (&self.params).into()),
            ("Depth", depth.into()),
        ];
        let own = self.apply.bind(gpu, &own)?;
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("fog and air"),
            color_attachments: &[Some(color_attachment(color, None))],
            ..Default::default()
        });
        shared.set_for_drawing(&mut pass, &self.apply);
        pass.set_bind_group(OWN_GROUP, &own, &[]);
        pass.draw(0..3, 0..1);
        Ok(())
    }
}
