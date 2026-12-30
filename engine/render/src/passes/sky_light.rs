//! The light of the sky: a cube of it, and the cubes that matte and glossy surfaces read. A sky that moves is drawn anew
//! over a few frames, into cubes that are shown when all are done.

use plana_asset::lease::Lease;
use plana_asset::texture::Texture;
use plana_core::error::Result;
use plana_core::math::Vec3;
use plana_rhi::wgpu;
use plana_rhi::{BindResource, Gpu, RenderPipeline, RenderRecipe, TargetTexture};

use super::{begin_fullscreen, draw_fullscreen, finish_fullscreen};
use crate::clouds::{clouds_of, look_alike};
use crate::gpu_types::{
    AIR_TABLE_HEIGHT, AIR_TABLE_SLICES, AIR_TABLE_WIDTH, CLOUD_NOISE_DIMENSION, CLOUD_NOISE_MIPS,
    GpuClouds, IblBakeMode, IblBakePushConstants, SKY_TABLE_HEIGHT, SKY_TABLE_WIDTH,
    SkyAtmospherePushConstants, SkyCubePushConstants,
};
use crate::scene::RenderScene;
use crate::settings::SkyAtmosphereSettings;
use crate::sky_atmosphere::radius_km_at;

pub const LIGHT_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba16Float;
pub const IRRADIANCE_TEXELS: u32 = 32;
pub const PREFILTERED_MIPS: u32 = 5;
const BRDF_TEXELS: u32 = 128;

/// Mips of a cube that light is gathered from, down to the 8 texels per face that `IntegrateIrradiance` (IblBake.slang)
/// sums.
pub fn light_source_mips(texels: u32) -> u32 {
    (texels / 8).ilog2() + 1
}

/// Each side of a cube on its own, to draw into.
pub struct CubeFaces {
    /// Of each mip, then of each face.
    views: Vec<[wgpu::TextureView; 6]>,
    texels: u32,
}

impl CubeFaces {
    /// Room for this many cubes.
    pub fn texture(gpu: &Gpu, label: &str, texels: u32, mips: u32, cubes: u32) -> wgpu::Texture {
        gpu.device.create_texture(&wgpu::TextureDescriptor {
            label: Some(label),
            size: wgpu::Extent3d {
                width: texels,
                height: texels,
                depth_or_array_layers: 6 * cubes,
            },
            mip_level_count: mips,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: LIGHT_FORMAT,
            usage: wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
            texture_binding_view_dimension: None,
        })
    }

    pub fn of_cube(texture: &wgpu::Texture, cube: u32) -> Self {
        let view = |mip, face| {
            texture.create_view(&wgpu::TextureViewDescriptor {
                dimension: Some(wgpu::TextureViewDimension::D2),
                base_mip_level: mip,
                mip_level_count: Some(1),
                base_array_layer: 6 * cube + face,
                array_layer_count: Some(1),
                ..Default::default()
            })
        };
        Self {
            views: (0..texture.mip_level_count())
                .map(|mip| std::array::from_fn(|face| view(mip, face as u32)))
                .collect(),
            texels: texture.width(),
        }
    }

    pub fn face(&self, mip: u32, face: u32) -> &wgpu::TextureView {
        &self.views[mip as usize][face as usize]
    }

    pub fn mip_texels(&self, mip: u32) -> u32 {
        (self.texels >> mip).max(1)
    }
}

pub struct Cube {
    pub faces: CubeFaces,
    pub view: wgpu::TextureView,
}

impl Cube {
    pub fn new(gpu: &Gpu, label: &str, texels: u32, mips: u32) -> Self {
        let texture = CubeFaces::texture(gpu, label, texels, mips, 1);
        Self {
            faces: CubeFaces::of_cube(&texture, 0),
            view: texture.create_view(&wgpu::TextureViewDescriptor {
                dimension: Some(wgpu::TextureViewDimension::Cube),
                ..Default::default()
            }),
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
struct CubeSizes {
    sky_texels: u32,
    prefiltered_texels: u32,
}

pub struct SkyCubes {
    sizes: CubeSizes,
    pub sky: Cube,
    pub irradiance: Cube,
    pub prefiltered: Cube,
}

impl SkyCubes {
    fn new(gpu: &Gpu, sizes: CubeSizes) -> Self {
        let sky_mips = light_source_mips(sizes.sky_texels);
        Self {
            sizes,
            sky: Cube::new(gpu, "sky cube", sizes.sky_texels, sky_mips),
            irradiance: Cube::new(gpu, "sky irradiance", IRRADIANCE_TEXELS, 1),
            prefiltered: Cube::new(
                gpu,
                "sky prefiltered",
                sizes.prefiltered_texels,
                PREFILTERED_MIPS,
            ),
        }
    }
}

/// What the light of the sky depends on.
#[derive(Clone, Debug, PartialEq)]
pub struct Sky {
    to_sun: Vec3,
    sun_lit: bool,
    zenith_color: Vec3,
    horizon_color: Vec3,
    ground_color: Vec3,
    source: SkySource,
    sample_count: u32,
    sizes: CubeSizes,
}

/// Where the look of the sky comes from.
#[derive(Clone, Debug, PartialEq)]
enum SkySource {
    /// The three colors of `Sky`.
    Colors,
    Panorama {
        /// Another lease once the file changed.
        texture: Lease<Texture>,
        yaw_radians: f32,
    },
    Atmosphere(Atmosphere),
}

/// The textures that the sky of a scene names.
#[derive(Debug, Default)]
pub struct SkyTextures {
    /// Its place in the table.
    pub cloud_towers: Option<u32>,
    /// Not used where there is an atmosphere.
    pub panorama: Option<Lease<Texture>>,
}

#[derive(Clone, Copy, Debug, PartialEq)]
struct Atmosphere {
    settings: SkyAtmosphereSettings,
    camera_radius_km: f32,
    clouds: GpuClouds,
    cloud_towers: Option<u32>,
}

impl Sky {
    pub fn new(scene: &RenderScene, to_sun: Vec3, textures: SkyTextures) -> Self {
        let environment = &scene.environment;
        let advanced = &scene.post_process.advanced;
        let source = if let Some(settings) = environment.sky_atmosphere {
            SkySource::Atmosphere(Atmosphere {
                settings,
                camera_radius_km: radius_km_at(&settings, scene.camera.world_origin.y),
                clouds: clouds_of(scene, to_sun, textures.cloud_towers),
                cloud_towers: textures.cloud_towers,
            })
        } else if let Some(texture) = textures.panorama {
            SkySource::Panorama {
                texture,
                yaw_radians: environment.sky_yaw_radians,
            }
        } else {
            SkySource::Colors
        };
        let sizes = if matches!(source, SkySource::Panorama { .. }) {
            let sky_texels = advanced.sky_panorama_cube_resolution.clamp(256, 2048);
            CubeSizes {
                sky_texels,
                prefiltered_texels: sky_texels / 4,
            }
        } else {
            let sky_texels = advanced.sky_gradient_cube_resolution.clamp(64, 1024);
            CubeSizes {
                sky_texels,
                prefiltered_texels: sky_texels / 2,
            }
        };
        Self {
            to_sun,
            sun_lit: environment.sun_intensity > 0.0,
            zenith_color: environment.sky_zenith_color,
            horizon_color: environment.sky_horizon_color,
            ground_color: environment.ground_color,
            source,
            sample_count: advanced.sky_light_sample_count,
            sizes,
        }
    }

    pub fn panorama(&self) -> Option<&Lease<Texture>> {
        match &self.source {
            SkySource::Panorama { texture, .. } => Some(texture),
            _ => None,
        }
    }

    fn looks_like(&self, other: &Self) -> bool {
        // 0.03 degrees of the sun: near the horizon the light of the sky changes by about 1 % over that.
        const TOLERANCE: f32 = 0.0005;
        // The sky looks the same from places this close in height.
        const HEIGHT_TOLERANCE_KM: f32 = 0.02;
        let close = |a: Vec3, b: Vec3| (a - b).length() <= TOLERANCE;
        let same_source = match (&self.source, &other.source) {
            (SkySource::Atmosphere(a), SkySource::Atmosphere(b)) => {
                a.settings == b.settings
                    && (a.camera_radius_km - b.camera_radius_km).abs() <= HEIGHT_TOLERANCE_KM
                    && look_alike(&a.clouds, &b.clouds)
            }
            (a, b) => a == b,
        };
        // A panorama has its own sun and colors.
        let same_colors = matches!(self.source, SkySource::Panorama { .. })
            || close(self.to_sun, other.to_sun)
                && self.sun_lit == other.sun_lit
                && close(self.zenith_color, other.zenith_color)
                && close(self.horizon_color, other.horizon_color)
                && close(self.ground_color, other.ground_color);
        same_source
            && same_colors
            && self.sample_count == other.sample_count
            && self.sizes == other.sizes
    }

    /// Replaced, set up anew or put to another time of day. What moves gradually is not.
    fn is_another(&self, other: &Self) -> bool {
        // 10 degrees. A sun that travels a day in minutes stays below it during a refresh, a cut to another time of day
        // does not.
        const SUN_JUMP_COS: f32 = 0.985;
        self.to_sun.dot(other.to_sun) < SUN_JUMP_COS
            || match (&self.source, &other.source) {
                (SkySource::Atmosphere(_), SkySource::Atmosphere(_)) => false,
                (a, b) => a != b,
            }
            || self.sample_count != other.sample_count
            || self.sizes != other.sizes
    }
}

struct Refresh {
    sky: Sky,
    /// The place of its texture, which only the first step reads.
    panorama_place: Option<u32>,
    step: u32,
}

/// The tables with the sky cube, the irradiance, then the mips of the prefiltered cube.
const REFRESH_STEPS: u32 = 2 + PREFILTERED_MIPS;

/// A sky that stayed the same for this long gives back what only a change needs. The sun of a day that lasts an hour
/// changes the sky more often.
const FRAMES_UNTIL_SETTLED: u32 = 30;

struct Tables {
    transmittance: TargetTexture,
    multi_scattering: TargetTexture,
    sky: TargetTexture,
    air: TargetTexture,
}

/// A pattern that repeats, coarser in each mip.
struct CloudNoise {
    mips: Vec<wgpu::TextureView>,
    all: wgpu::TextureView,
    is_drawn: bool,
}

impl CloudNoise {
    fn new(gpu: &Gpu) -> Self {
        let texture = gpu.device.create_texture(&wgpu::TextureDescriptor {
            label: Some("cloud noise"),
            size: wgpu::Extent3d {
                width: CLOUD_NOISE_DIMENSION,
                height: CLOUD_NOISE_DIMENSION,
                depth_or_array_layers: 1,
            },
            mip_level_count: CLOUD_NOISE_MIPS,
            sample_count: 1,
            dimension: wgpu::TextureDimension::D2,
            format: LIGHT_FORMAT,
            usage: wgpu::TextureUsages::RENDER_ATTACHMENT | wgpu::TextureUsages::TEXTURE_BINDING,
            view_formats: &[],
            texture_binding_view_dimension: None,
        });
        let mip = |mip| {
            texture.create_view(&wgpu::TextureViewDescriptor {
                base_mip_level: mip,
                mip_level_count: Some(1),
                ..Default::default()
            })
        };
        Self {
            mips: (0..CLOUD_NOISE_MIPS).map(mip).collect(),
            all: texture.create_view(&wgpu::TextureViewDescriptor::default()),
            is_drawn: false,
        }
    }
}

struct Pipelines {
    cube: RenderPipeline,
    brdf: RenderPipeline,
    transmittance: RenderPipeline,
    multi_scattering: RenderPipeline,
    sky_table: RenderPipeline,
    air_table: RenderPipeline,
    atmosphere_cube: RenderPipeline,
    cloud_noise: RenderPipeline,
}

impl Pipelines {
    fn new(gpu: &Gpu) -> Result<Self> {
        let pipeline = |module, entry, format: wgpu::TextureFormat| {
            gpu.render_pipeline(&RenderRecipe {
                targets: &[Some(format.into())],
                ..RenderRecipe::fullscreen(module, entry)
            })
        };
        let table = |entry| pipeline("SkyAtmosphereTables", entry, LIGHT_FORMAT);
        Ok(Self {
            cube: pipeline("IblBake", "FragmentMain", LIGHT_FORMAT)?,
            brdf: pipeline("IblBake", "FragmentMain", wgpu::TextureFormat::Rg16Float)?,
            transmittance: table("TransmittanceMain")?,
            multi_scattering: table("MultiScatteringMain")?,
            sky_table: table("SkyTableMain")?,
            air_table: table("AirTableMain")?,
            atmosphere_cube: table("SkyCubeMain")?,
            cloud_noise: table("CloudNoiseMain")?,
        })
    }
}

pub struct SkyLight {
    pipelines: Pipelines,
    brdf: TargetTexture,
    brdf_drawn: bool,
    tables: Tables,
    /// The camera's distance from the center of the planet for which the tables hold the sky.
    tables_radius_km: Option<f32>,
    cloud_noise: CloudNoise,
    shown: SkyCubes,
    /// Those that a change is drawn into.
    hidden: Option<SkyCubes>,
    shown_sky: Option<Sky>,
    /// Counts how often another sky was finished.
    pub changes: u32,
    refresh: Option<Refresh>,
    unchanged_frames: u32,
}

impl SkyLight {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        let table = |label, size| gpu.target(label, size, LIGHT_FORMAT);
        let smallest = CubeSizes {
            sky_texels: 64,
            prefiltered_texels: 32,
        };
        Ok(Self {
            pipelines: Pipelines::new(gpu)?,
            brdf: gpu.target(
                "brdf table",
                (BRDF_TEXELS, BRDF_TEXELS),
                wgpu::TextureFormat::Rg16Float,
            ),
            brdf_drawn: false,
            tables: Tables {
                transmittance: table("sky transmittance", (256, 64)),
                multi_scattering: table("sky multi scattering", (32, 32)),
                sky: table("sky table", (SKY_TABLE_WIDTH, SKY_TABLE_HEIGHT)),
                air: table(
                    "air table",
                    (AIR_TABLE_WIDTH * AIR_TABLE_SLICES, AIR_TABLE_HEIGHT),
                ),
            },
            tables_radius_km: None,
            cloud_noise: CloudNoise::new(gpu),
            shown: SkyCubes::new(gpu, smallest),
            hidden: None,
            shown_sky: None,
            changes: 0,
            refresh: None,
            unchanged_frames: 0,
        })
    }

    pub fn cubes(&self) -> &SkyCubes {
        &self.shown
    }
    pub fn brdf(&self) -> &wgpu::TextureView {
        &self.brdf.read_view
    }
    pub fn sky_table(&self) -> &wgpu::TextureView {
        &self.tables.sky.read_view
    }
    pub fn air_table(&self) -> &wgpu::TextureView {
        &self.tables.air.read_view
    }
    pub fn cloud_noise(&self) -> &wgpu::TextureView {
        &self.cloud_noise.all
    }
    /// The texture that the shown sky has its clouds near the horizon from.
    pub fn cloud_towers(&self) -> Option<u32> {
        match &self.shown_sky.as_ref()?.source {
            SkySource::Atmosphere(atmosphere) => atmosphere.cloud_towers,
            _ => None,
        }
    }
    pub fn tables_radius_km(&self) -> Option<f32> {
        self.tables_radius_km
    }

    /// Nothing is left to draw for this sky.
    pub fn shows(&self, sky: &Sky) -> bool {
        let shown = self.shown_sky.as_ref();
        self.refresh.is_none() && shown.is_some_and(|shown| shown.looks_like(sky))
    }

    /// The sky has not changed for a while.
    pub fn is_settled(&self) -> bool {
        self.unchanged_frames >= FRAMES_UNTIL_SETTLED
    }

    /// Draws one step of a change, or all of it when the sky jumped or `at_once` is set. `panorama_place`: of its
    /// texture, needed unless `shows` this sky.
    pub fn record(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        table: &wgpu::BindGroup,
        sky: Sky,
        panorama_place: Option<u32>,
        at_once: bool,
    ) -> Result<()> {
        if !self.brdf_drawn {
            self.draw_brdf(gpu, encoder, table)?;
            self.brdf_drawn = true;
        }
        if self.shows(&sky) {
            self.unchanged_frames = self.unchanged_frames.saturating_add(1);
            if self.is_settled() {
                self.hidden = None;
            }
            return Ok(());
        }
        self.unchanged_frames = 0;
        let at_once = at_once
            || self
                .shown_sky
                .as_ref()
                .is_none_or(|shown| shown.is_another(&sky));
        if self.refresh.is_none() || at_once {
            self.refresh = Some(Refresh {
                sky,
                panorama_place,
                step: 0,
            });
        }
        let Some(mut refresh) = self.refresh.take() else {
            return Ok(());
        };
        let sizes = refresh.sky.sizes;
        let hidden = self.hidden.take().filter(|cubes| cubes.sizes == sizes);
        let hidden = hidden.unwrap_or_else(|| SkyCubes::new(gpu, sizes));
        let end = if at_once {
            REFRESH_STEPS
        } else {
            refresh.step + 1
        };
        while refresh.step < end {
            self.draw_step(gpu, encoder, table, &refresh, &hidden)?;
            refresh.step += 1;
        }
        if refresh.step == REFRESH_STEPS {
            self.hidden = Some(std::mem::replace(&mut self.shown, hidden));
            self.changes += 1;
            self.shown_sky = Some(refresh.sky);
        } else {
            self.hidden = Some(hidden);
            self.refresh = Some(refresh);
        }
        Ok(())
    }

    fn draw_step(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        table: &wgpu::BindGroup,
        refresh: &Refresh,
        cubes: &SkyCubes,
    ) -> Result<()> {
        let sky = &refresh.sky;
        match refresh.step {
            0 => {
                self.tables_radius_km = None;
                if let SkySource::Atmosphere(atmosphere) = &sky.source {
                    self.draw_tables(gpu, encoder, sky, atmosphere)?;
                    self.tables_radius_km = Some(atmosphere.camera_radius_km);
                    if atmosphere.clouds.cover > 0.0 && !self.cloud_noise.is_drawn {
                        self.draw_cloud_noise(encoder);
                        self.cloud_noise.is_drawn = true;
                    }
                    self.draw_atmosphere_cube(gpu, encoder, table, &cubes.sky, sky, atmosphere)
                } else {
                    self.draw_painted_cube(gpu, encoder, table, &cubes.sky, refresh)
                }
            }
            1 => {
                let light = IblBakePushConstants {
                    mode: IblBakeMode::Irradiance,
                    ..Self::light_constants(sky)
                };
                self.gather(
                    gpu,
                    encoder,
                    table,
                    &cubes.irradiance.faces,
                    0,
                    &cubes.sky,
                    light,
                )
            }
            step => {
                let mip = step - 2;
                let roughness = mip as f32 / (PREFILTERED_MIPS - 1) as f32;
                let light = IblBakePushConstants {
                    mode: IblBakeMode::Prefilter,
                    sun_direction_and_roughness: sky.to_sun.extend(roughness).to_array(),
                    ..Self::light_constants(sky)
                };
                self.gather(
                    gpu,
                    encoder,
                    table,
                    &cubes.prefiltered.faces,
                    mip,
                    &cubes.sky,
                    light,
                )
            }
        }
    }

    fn draw_brdf(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        table: &wgpu::BindGroup,
    ) -> Result<()> {
        let nothing = [("SourceCube", BindResource::Nothing)];
        let group = self.pipelines.brdf.bind(gpu, &nothing)?;
        let constants = IblBakePushConstants {
            mode: IblBakeMode::BrdfLut,
            sample_count: 128,
            ..Default::default()
        };
        let pipeline = &self.pipelines.brdf;
        draw_bake(
            encoder,
            &self.brdf.view,
            pipeline,
            table,
            &group,
            &constants,
        );
        Ok(())
    }

    fn draw_tables(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        sky: &Sky,
        atmosphere: &Atmosphere,
    ) -> Result<()> {
        let colors = &atmosphere.settings.colors;
        let constants = SkyAtmospherePushConstants {
            light_direction: sky.to_sun.extend(0.0).to_array(),
            ground_color: sky.ground_color.extend(1.0).to_array(),
            haze_scale: atmosphere.settings.haze_scale,
            camera_radius_km: atmosphere.camera_radius_km,
            zenith_factor: colors.zenith_factor.extend(0.0).to_array(),
            horizon_factor: colors.horizon_factor.extend(0.0).to_array(),
            toward_sun_factor: colors.toward_sun_factor.extend(0.0).to_array(),
            ..Default::default()
        };
        let (pipelines, tables) = (&self.pipelines, &self.tables);
        let transmittance = ("Transmittance", (&tables.transmittance.read_view).into());
        let multi_scattering = (
            "MultiScattering",
            (&tables.multi_scattering.read_view).into(),
        );
        let both = [transmittance, multi_scattering];
        // Each table reads the ones before it.
        let draws = [
            (&pipelines.transmittance, &tables.transmittance, &both[..0]),
            (
                &pipelines.multi_scattering,
                &tables.multi_scattering,
                &both[..1],
            ),
            (&pipelines.sky_table, &tables.sky, &both),
            (&pipelines.air_table, &tables.air, &both),
        ];
        for (pipeline, table, reads) in draws {
            let group = match pipeline.group(3) {
                Some(_) => Some(pipeline.bind(gpu, reads)?),
                None => None,
            };
            draw_fullscreen(encoder, &table.view, pipeline, group.as_ref(), &constants);
        }
        Ok(())
    }

    fn draw_cloud_noise(&self, encoder: &mut wgpu::CommandEncoder) {
        for (target, octaves) in self
            .cloud_noise
            .mips
            .iter()
            .zip((1..=CLOUD_NOISE_MIPS).rev())
        {
            let constants = SkyAtmospherePushConstants {
                noise_octaves: octaves,
                ..Default::default()
            };
            draw_fullscreen(
                encoder,
                target,
                &self.pipelines.cloud_noise,
                None,
                &constants,
            );
        }
    }

    fn draw_atmosphere_cube(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        table: &wgpu::BindGroup,
        cube: &Cube,
        sky: &Sky,
        atmosphere: &Atmosphere,
    ) -> Result<()> {
        let pipeline = &self.pipelines.atmosphere_cube;
        let tables = [
            ("SkyTable", (&self.tables.sky.read_view).into()),
            ("AirTable", (&self.tables.air.read_view).into()),
            ("CloudNoise", (&self.cloud_noise.all).into()),
        ];
        let group = pipeline.bind(gpu, &tables)?;
        for faces in &cube.faces.views {
            for (face_index, face) in (0..).zip(faces) {
                let constants = SkyCubePushConstants {
                    light_direction: sky.to_sun.extend(0.0).to_array(),
                    camera_radius_km: atmosphere.camera_radius_km,
                    face_index,
                    clouds: atmosphere.clouds,
                    padding0: [0; 2],
                };
                draw_bake(encoder, face, pipeline, table, &group, &constants);
            }
        }
        Ok(())
    }

    /// From the colors or the panorama.
    fn draw_painted_cube(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        table: &wgpu::BindGroup,
        cube: &Cube,
        refresh: &Refresh,
    ) -> Result<()> {
        let sky = &refresh.sky;
        let pipeline = &self.pipelines.cube;
        let nothing = [("SourceCube", BindResource::Nothing)];
        let group = pipeline.bind(gpu, &nothing)?;
        let sky_texture_bindless = refresh.panorama_place.unwrap_or(u32::MAX);
        let sky_yaw_radians = match sky.source {
            SkySource::Panorama { yaw_radians, .. } => yaw_radians,
            _ => 0.0,
        };
        for (mip, faces) in (0..).zip(&cube.faces.views) {
            for (face_index, face) in (0..).zip(faces) {
                let constants = IblBakePushConstants {
                    mode: IblBakeMode::Sky,
                    sun_direction_and_roughness: sky.to_sun.extend(0.0).to_array(),
                    sun_lit: u32::from(sky.sun_lit),
                    zenith_color: sky.zenith_color.extend(1.0).to_array(),
                    horizon_color: sky.horizon_color.extend(1.0).to_array(),
                    ground_color: sky.ground_color.extend(1.0).to_array(),
                    sample_count: 1,
                    panorama_cube_dimension: cube.faces.mip_texels(mip),
                    face_index,
                    sky_texture_bindless,
                    sky_yaw_radians,
                    ..Default::default()
                };
                draw_bake(encoder, face, pipeline, table, &group, &constants);
            }
        }
        Ok(())
    }

    fn light_constants(sky: &Sky) -> IblBakePushConstants {
        IblBakePushConstants {
            sample_count: sky.sample_count,
            has_sky_table: u32::from(matches!(sky.source, SkySource::Atmosphere(_))),
            panorama_cube_dimension: match sky.source {
                SkySource::Panorama { .. } => sky.sizes.sky_texels,
                _ => 0,
            },
            ..Default::default()
        }
    }

    /// Draws one mip of the light that matte or glossy surfaces get from all around, by the mode of `light`.
    pub fn gather(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        table: &wgpu::BindGroup,
        faces: &CubeFaces,
        mip: u32,
        source: &Cube,
        light: IblBakePushConstants,
    ) -> Result<()> {
        let pipeline = &self.pipelines.cube;
        let reads = [("SourceCube", (&source.view).into())];
        let group = pipeline.bind(gpu, &reads)?;
        for (face_index, face) in (0..).zip(&faces.views[mip as usize]) {
            let constants = IblBakePushConstants {
                face_index,
                ..light
            };
            draw_bake(encoder, face, pipeline, table, &group, &constants);
        }
        Ok(())
    }
}

fn draw_bake<T: bytemuck::NoUninit>(
    encoder: &mut wgpu::CommandEncoder,
    target: &wgpu::TextureView,
    pipeline: &RenderPipeline,
    table: &wgpu::BindGroup,
    own_group: &wgpu::BindGroup,
    constants: &T,
) {
    let mut pass = begin_fullscreen(encoder, &pipeline.label, [target]);
    pass.set_pipeline(&pipeline.pipeline);
    pass.set_bind_group(0, table, &[]);
    finish_fullscreen(&mut pass, Some(own_group), constants);
}
