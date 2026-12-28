//! All passes with their pipelines. They are made in the background when the renderer starts and again when a shader
//! has changed.

use std::sync::Arc;

use plana_core::error::Result;
use plana_core::files::Files;
use plana_rhi::{StorageBuffer, Gpu, RayTracing};

use crate::background::{Background, finish};
use crate::passes::culling::Culling;
use crate::passes::debug_lines::DebugLines;
use crate::passes::deform::Deform;
use crate::passes::fog::Fog;
use crate::passes::local_shadows::LocalShadows;
use crate::passes::mix_cloth_folds::MixClothFolds;
use crate::passes::occlusion_culling::OcclusionCulling;
use crate::passes::particle_refraction::ParticleRefraction;
use crate::passes::particles::Particles;
use crate::passes::precipitation::Precipitation;
use crate::passes::present::Present;
use crate::passes::probe_gi::ProbeGi;
use crate::passes::ray_scene::SceneRays;
use crate::passes::rect_light_visibility::RectLightVisibility;
use crate::passes::reflection_probes::ReflectionProbes;
use crate::passes::screen_occlusion::ScreenOcclusion;
use crate::passes::screen_reflections::ScreenReflections;
use crate::gpu_types::GpuPlantLean;
use crate::passes::ground_marks::GroundMarks;
use crate::passes::sea::Sea;
use crate::passes::snow_mesh::SnowMesh;
use crate::passes::selection_outline::SelectionOutline;
use crate::passes::shadows::SunShadows;
use crate::passes::sky_cover::SkyCover;
use crate::passes::sky_light::SkyLight;
use crate::passes::sun_visibility::SunVisibility;
use crate::passes::surfaces::Surfaces;
use crate::passes::toon::Toon;
use crate::passes::ui_overlay::UiOverlay;
use crate::passes::water_ripples::WaterRipples;
use crate::post_process::PostProcess;
use crate::surface_pipelines::SurfaceCode;
use crate::toon::ToonImages;

/// The passes that trace rays, on graphics cards that can.
pub struct RayPasses {
    pub scene: SceneRays,
    pub sun_visibility: SunVisibility,
    pub rect_light_visibility: RectLightVisibility,
    pub probe_gi: ProbeGi,
}

impl RayPasses {
    fn new(gpu: &Gpu) -> Result<Self> {
        Ok(Self {
            scene: SceneRays::new(gpu)?,
            sun_visibility: SunVisibility::new(gpu)?,
            rect_light_visibility: RectLightVisibility::new(gpu)?,
            probe_gi: ProbeGi::new(gpu)?,
        })
    }
}

/// The passes that draw the world.
pub struct WorldPasses {
    pub deform: Deform,
    pub mix_cloth_folds: MixClothFolds,
    pub sky_light: SkyLight,
    pub culling: Culling,
    pub occlusion_culling: OcclusionCulling,
    pub sun_shadows: SunShadows,
    pub local_shadows: LocalShadows,
    pub sky_cover: SkyCover,
    pub surfaces: Surfaces,
    pub toon: Toon,
    pub toon_images: ToonImages,
    pub rays: Option<RayPasses>,
    pub occlusion: ScreenOcclusion,
    pub reflections: ScreenReflections,
    pub reflection_probes: ReflectionProbes,
    pub sea: Sea,
    pub ground_marks: GroundMarks,
    pub plant_leans: StorageBuffer<GpuPlantLean>,
    pub snow_mesh: SnowMesh,
    pub water_ripples: WaterRipples,
    pub fog: Fog,
    pub particles: Particles,
    pub particle_refraction: ParticleRefraction,
    pub precipitation: Precipitation,
    pub post_process: PostProcess,
    pub selection_outline: SelectionOutline,
    pub debug_lines: DebugLines,
}

impl WorldPasses {
    /// Side by side, as the drivers of graphics cards take most of the time to compile.
    fn new(gpu: &Gpu, surface_code: Vec<SurfaceCode>) -> Result<Self> {
        let traces_rays = gpu.ray_tracing == RayTracing::Supported;
        std::thread::scope(|scope| {
            let sky_light = scope.spawn(move || SkyLight::new(gpu));
            let culling = scope.spawn(move || Culling::new(gpu));
            let occlusion_culling = scope.spawn(move || OcclusionCulling::new(gpu));
            let sun_shadows = scope.spawn(move || SunShadows::new(gpu));
            let local_shadows = scope.spawn(move || LocalShadows::new(gpu));
            let surfaces = scope.spawn(move || Surfaces::new(gpu, surface_code));
            let toon = scope.spawn(move || Toon::new(gpu));
            let rays = scope.spawn(move || traces_rays.then(|| RayPasses::new(gpu)).transpose());
            let occlusion = scope.spawn(move || ScreenOcclusion::new(gpu));
            let reflections = scope.spawn(move || ScreenReflections::new(gpu));
            let reflection_probes = scope.spawn(move || ReflectionProbes::new(gpu));
            let sea = scope.spawn(move || Sea::new(gpu));
            let ground_marks = scope.spawn(move || GroundMarks::new(gpu));
            let snow_mesh = scope.spawn(move || SnowMesh::new(gpu));
            let water_ripples = scope.spawn(move || WaterRipples::new(gpu));
            let fog = scope.spawn(move || Fog::new(gpu));
            let particles = scope.spawn(move || Particles::new(gpu));
            let particle_refraction = scope.spawn(move || ParticleRefraction::new(gpu));
            let precipitation = scope.spawn(move || Precipitation::new(gpu));
            let post_process = scope.spawn(move || PostProcess::new(gpu));
            let selection_outline = scope.spawn(move || SelectionOutline::new(gpu));
            let debug_lines = scope.spawn(move || DebugLines::new(gpu));
            let deform = scope.spawn(move || Deform::new(gpu));
            let mix_cloth_folds = scope.spawn(move || MixClothFolds::new(gpu));
            Ok(Self {
                sky_light: finish(sky_light)?,
                culling: finish(culling)?,
                occlusion_culling: finish(occlusion_culling)?,
                sun_shadows: finish(sun_shadows)?,
                local_shadows: finish(local_shadows)?,
                surfaces: finish(surfaces)?,
                toon: finish(toon)?,
                rays: finish(rays)?,
                occlusion: finish(occlusion)?,
                reflections: finish(reflections)?,
                reflection_probes: finish(reflection_probes)?,
                sea: finish(sea)?,
                ground_marks: finish(ground_marks)?,
                plant_leans: StorageBuffer::new(gpu, "plant leans"),
                snow_mesh: finish(snow_mesh)?,
                water_ripples: finish(water_ripples)?,
                fog: finish(fog)?,
                particles: finish(particles)?,
                particle_refraction: finish(particle_refraction)?,
                precipitation: finish(precipitation)?,
                post_process: finish(post_process)?,
                selection_outline: finish(selection_outline)?,
                debug_lines: finish(debug_lines)?,
                deform: finish(deform)?,
                sky_cover: SkyCover::default(),
                mix_cloth_folds: finish(mix_cloth_folds)?,
                toon_images: ToonImages::new(gpu),
            })
        })
    }
}

/// The passes that need no world, which a loading screen is drawn with.
pub struct ScreenPasses {
    pub ui_overlay: UiOverlay,
    pub present: Present,
}

impl ScreenPasses {
    fn new(gpu: &Gpu) -> Result<Self> {
        Ok(Self {
            ui_overlay: UiOverlay::new(gpu)?,
            present: Present::default(),
        })
    }
}

type MadePasses = Result<(ScreenPasses, WorldPasses)>;

pub struct PassSet {
    pub screen: ScreenPasses,
    /// `None` until they are made for the first time.
    pub world: Option<WorldPasses>,
    making: Option<Background<MadePasses>>,
    /// A shader changed since the passes began to be made.
    is_outdated: bool,
    /// What became of the last reload, until somebody asks.
    reloaded: Option<Result<()>>,
}

fn make_in_background(gpu: &Arc<Gpu>, surface_code: Vec<SurfaceCode>) -> Background<MadePasses> {
    let gpu = Arc::clone(gpu);
    Background::start("render passes", move || {
        gpu.prepare_shaders();
        let made = (
            ScreenPasses::new(&gpu)?,
            WorldPasses::new(&gpu, surface_code)?,
        );
        gpu.save_pipelines();
        Ok(made)
    })
}

impl PassSet {
    pub fn new(gpu: &Arc<Gpu>) -> Result<Self> {
        Ok(Self {
            screen: ScreenPasses::new(gpu)?,
            world: None,
            making: Some(make_in_background(gpu, Vec::new())),
            is_outdated: false,
            reloaded: None,
        })
    }

    /// Makes everything again with the shaders as they are now on disk. Until then the old passes draw, and they stay
    /// when a shader has a mistake.
    pub fn reload(&mut self) {
        self.is_outdated = true;
    }

    pub fn take_reloaded(&mut self) -> Option<Result<()>> {
        self.reloaded.take()
    }

    /// Takes over what was made in the background. Returns whether other passes draw from now on.
    pub fn update(&mut self, gpu: &Arc<Gpu>, files: &dyn Files) -> Result<bool> {
        let mut is_new = false;
        if let Some(finished) = self.making.take_if(|making| making.is_finished()) {
            is_new = self.take_over(finished.finish())?;
        }
        if self.is_outdated && self.making.is_none() {
            self.is_outdated = false;
            gpu.forget_shaders();
            let surfaces = self.world.as_ref().map(|world| &world.surfaces);
            let code = surfaces.map_or_else(Vec::new, |surfaces| surfaces.read_code_again(files));
            self.making = Some(make_in_background(gpu, code));
        }
        Ok(is_new)
    }

    /// The same, but waits until nothing is left to make.
    pub fn finish(&mut self, gpu: &Arc<Gpu>, files: &dyn Files) -> Result<bool> {
        let mut is_new = self.update(gpu, files)?;
        while let Some(making) = self.making.take() {
            is_new |= self.take_over(making.finish())?;
            is_new |= self.update(gpu, files)?;
        }
        Ok(is_new)
    }

    fn take_over(&mut self, made: MadePasses) -> Result<bool> {
        let is_first = self.world.is_none();
        let failed = match made {
            Ok((screen, world)) => {
                self.screen = screen;
                self.world = Some(world);
                Ok(())
            }
            Err(error) if is_first => return Err(error),
            Err(error) => Err(error),
        };
        let is_new = failed.is_ok();
        if !is_first {
            self.reloaded = Some(failed);
        }
        Ok(is_new)
    }
}
