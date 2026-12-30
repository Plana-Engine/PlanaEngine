//! Light that surfaces throw on each other. Grids of probes around the camera trace rays all around, and every surface
//! reads the probes near it.

use std::f32::consts::TAU;
use std::sync::LazyLock;

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{
    BindResource, ComputePipeline, Gpu, RenderPipeline, RenderRecipe, ShaderEntry, StorageBuffer,
    TargetTexture,
};

use super::fog::Fog;
use super::taa::halton;
use super::{SharedGroups, dispatch_with, draw_fullscreen, draw_fullscreen_with};
use crate::frustum::Frustum;
use crate::globals::FrameView;
use crate::gpu_types::{
    GI_ATLAS_PROBES_PER_ROW, GI_DISTANCE_TEXELS, GI_IRRADIANCE_TEXELS, GI_RAY_GROUP_SIZE,
    GiLookupPushConstants, GiPushConstants, GpuGiGrid, GpuGiProbeUpdate,
};
use crate::probe_grids::{
    AxisBox, DueProbe, ProbeGrid, ProbeSchedule, count_settle_frames, history_weight_of_update,
    round_rays_per_probe,
};
use crate::reflection_probes::GiAround;
use crate::scene::{ParticleEmitter, ParticleShape, RenderScene};

const IRRADIANCE_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba16Float;
const DISTANCE_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rg16Float;
const LOOKUP_FORMAT: wgpu::TextureFormat = wgpu::TextureFormat::Rgba16Float;

/// The probes as textures, so that a shader can blend between the directions of one.
struct Atlases {
    irradiance: TargetTexture,
    distance: TargetTexture,
}

impl Atlases {
    fn new(gpu: &Gpu, rows: u32) -> Self {
        let atlas = |label, texels: u32, format| {
            let tile = texels + 2;
            let size = (GI_ATLAS_PROBES_PER_ROW * tile, rows * tile);
            gpu.target(label, size, format)
        };
        Self {
            irradiance: atlas(
                "irradiance of probes",
                GI_IRRADIANCE_TEXELS,
                IRRADIANCE_FORMAT,
            ),
            distance: atlas("distance of probes", GI_DISTANCE_TEXELS, DISTANCE_FORMAT),
        }
    }
}

/// What the probes know. They keep it from frame to frame.
struct Probes {
    grids: Vec<ProbeGrid>,
    schedule: ProbeSchedule,
    /// Counted from when they began to gather their light.
    frame: u64,
    atlases: Atlases,
    constants: GiPushConstants,
    /// Over how many probes the turns go until a still picture has all light.
    settling_count: u32,
    /// The rays read the light of earlier bounces from the atlas, which holds it for the exposure of its last frame.
    exposure_changed: bool,
}

/// Which probes gather light first.
#[derive(Clone, Copy)]
pub enum ProbesFirst<'a> {
    /// In a running game, those in view.
    InView(&'a Frustum),
    /// For a still picture none but those that anything in these boxes reads.
    ReadBy(&'a [AxisBox]),
}

pub struct ProbeGi {
    trace: ComputePipeline,
    blend_irradiance: ComputePipeline,
    blend_distance: ComputePipeline,
    relocate: ComputePipeline,
    draw_irradiance: RenderPipeline,
    draw_distance: RenderPipeline,
    look_up: RenderPipeline,
    gpu_grids: StorageBuffer<GpuGiGrid>,
    updates: StorageBuffer<GpuGiProbeUpdate>,
    rays: StorageBuffer<[f32; 4]>,
    irradiance: StorageBuffer<[f32; 4]>,
    distance: StorageBuffer<[f32; 2]>,
    /// How far each probe moved out of a wall, and whether it knows anything.
    states: StorageBuffer<[f32; 4]>,
    probes: Option<Probes>,
}

fn atlas_pipeline(
    gpu: &Gpu,
    entry: &'static str,
    format: wgpu::TextureFormat,
) -> Result<RenderPipeline> {
    gpu.render_pipeline(&RenderRecipe {
        targets: &[Some(format.into())],
        ..RenderRecipe::fullscreen("ProbeGiAtlas", entry)
    })
}

/// Random turns of the ray directions, evenly spread also over a few that follow each other.
static RAY_ROTATIONS: LazyLock<Vec<[f32; 4]>> = LazyLock::new(|| {
    let rotation = |index| {
        let [share, first, second] = [2, 3, 5].map(|base| halton(index, base));
        let (outer, inner) = ((1.0 - share).sqrt(), share.sqrt());
        let (first, second) = (TAU * first, TAU * second);
        [
            outer * first.sin(),
            outer * first.cos(),
            inner * second.sin(),
            inner * second.cos(),
        ]
    };
    (1..=4096).map(rotation).collect()
});

/// Each probe begins at another one and takes the next with each update.
fn ray_rotation(due: &DueProbe) -> [f32; 4] {
    let start = due.probe.wrapping_mul(0x9E37_79B9) >> 20;
    let index = start.wrapping_add(due.updates_before);
    RAY_ROTATIONS[index as usize % RAY_ROTATIONS.len()]
}

fn constants_of(scene: &RenderScene, schedule: &ProbeSchedule) -> GiPushConstants {
    let post = &scene.post_process;
    let probe_count = schedule.due().len() as u32;
    // When many probes come in at once, as at the start, they share the rays of a usual frame.
    let usual_rays = post.gi.probes_per_frame * post.advanced.gi_rays_per_probe;
    let rays = (usual_rays / probe_count.max(1)).min(post.advanced.gi_rays_per_probe);
    GiPushConstants {
        total_probes: schedule.probe_count(),
        probe_count,
        rays_per_probe: round_rays_per_probe(rays),
        fast_history_weight: post.advanced.gi_fast_history_weight,
        exposure: (-post.camera_exposure_ev100).exp2(),
    }
}

fn rows_of_atlas(probes: u32) -> u32 {
    probes.div_ceil(GI_ATLAS_PROBES_PER_ROW)
}

/// The probes, counted over all grids, that were not in them before.
fn entered_probes(before: &[ProbeGrid], now: &[ProbeGrid]) -> Vec<u32> {
    let mut entered = Vec::new();
    let mut first = 0;
    for (now, before) in now.iter().zip(before) {
        entered.extend(now.entered_since(before).map(|probe| first + probe));
        first += now.probe_count();
    }
    entered
}

/// For each grid, counted over all of them.
fn probes_in_view(grids: &[ProbeGrid], scene: &RenderScene, view: &Frustum) -> Vec<Vec<u32>> {
    let mut first = 0;
    let of_grid = |grid: &ProbeGrid| {
        let mut probes = grid.list_seen(scene.camera.world_origin, view);
        probes.iter_mut().for_each(|probe| *probe += first);
        first += grid.probe_count();
        probes
    };
    grids.iter().map(of_grid).collect()
}

/// Whether something reads the probes that is not in the boxes of the instances.
pub fn are_read_in_air(scene: &RenderScene) -> bool {
    let is_mesh = |emitter: &ParticleEmitter| matches!(emitter.shape, ParticleShape::Mesh(_));
    Fog::is_wanted(scene) || scene.particle_emitters.iter().any(is_mesh)
}

/// Probes that something in these boxes reads, counted over all grids.
fn probes_read_by(grids: &[ProbeGrid], scene: &RenderScene, boxes: &[AxisBox]) -> Vec<u32> {
    let reads_air = are_read_in_air(scene);
    /// `GiLookupPoint` adds 0.3 of it along the normal and 0.8 toward the viewer.
    const BIAS_SHARE: f32 = 1.1;
    let bias = BIAS_SHARE * scene.post_process.advanced.gi_surface_bias_fraction;
    let mut read = Vec::new();
    let mut first = 0;
    for grid in grids {
        let mut is_read = vec![reads_air; grid.probe_count() as usize];
        if !reads_air {
            for of in boxes {
                grid.mark_read(scene.camera.world_origin, of, bias, &mut is_read);
            }
        }
        let probes = (first..).zip(&is_read).filter(|(_, is_read)| **is_read);
        read.extend(probes.map(|(probe, _)| probe));
        first += grid.probe_count();
    }
    read
}

impl ProbeGi {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        let update = |entry| gpu.compute_pipeline(&ShaderEntry::new("ProbeGiUpdate", entry));
        Ok(Self {
            trace: gpu.compute_pipeline(&ShaderEntry::new("ProbeGiTrace", "TraceMain"))?,
            blend_irradiance: update("BlendIrradianceMain")?,
            blend_distance: update("BlendDistanceMain")?,
            relocate: update("RelocateMain")?,
            draw_irradiance: atlas_pipeline(gpu, "IrradianceMain", IRRADIANCE_FORMAT)?,
            draw_distance: atlas_pipeline(gpu, "DistanceMain", DISTANCE_FORMAT)?,
            look_up: gpu.render_pipeline(&RenderRecipe {
                targets: &[Some(LOOKUP_FORMAT.into())],
                ..RenderRecipe::fullscreen("GiLookup", "LookupMain")
            })?,
            gpu_grids: StorageBuffer::new(gpu, "gi grids"),
            updates: StorageBuffer::new(gpu, "gi probe updates"),
            rays: StorageBuffer::new(gpu, "gi rays"),
            irradiance: StorageBuffer::new(gpu, "gi irradiance"),
            distance: StorageBuffer::new(gpu, "gi distance"),
            states: StorageBuffer::new(gpu, "gi probe states"),
            probes: None,
        })
    }

    pub fn is_wanted(scene: &RenderScene) -> bool {
        scene.post_process.gi.enabled && !scene.gi_grids.is_empty()
    }

    /// The light of the probes for each pixel.
    pub fn lookup_target(gpu: &Gpu, size: (u32, u32)) -> TargetTexture {
        gpu.target("gi lookup", size, LOOKUP_FORMAT)
    }

    pub fn forget(&mut self) {
        self.probes = None;
    }

    /// Returns how many grids there are.
    pub fn place(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        scene: &RenderScene,
        first: ProbesFirst<'_>,
    ) -> u32 {
        let grids = ProbeGrid::of_scene(scene);
        let is_same = |(a, b): (&ProbeGrid, &ProbeGrid)| {
            (a.probe_counts, a.spacing_m) == (b.probe_counts, b.spacing_m)
        };
        let known = self.probes.take().filter(|probes| {
            probes.grids.len() == grids.len() && probes.grids.iter().zip(&grids).all(is_same)
        });
        let (frame, atlases, last_exposure, mut schedule, mut settling_count, mut entered) =
            if let Some(known) = known {
                let entered = entered_probes(&known.grids, &grids);
                let (atlases, exposure) = (known.atlases, known.constants.exposure);
                let settling_count = known.settling_count;
                (
                    known.frame + 1,
                    atlases,
                    exposure,
                    known.schedule,
                    settling_count,
                    entered,
                )
            } else {
                let total = grids.iter().map(ProbeGrid::probe_count).sum();
                let schedule = ProbeSchedule::new(total);
                let texels = |per_side: u32| (total * per_side * per_side) as usize;
                self.irradiance.reserve(gpu, texels(GI_IRRADIANCE_TEXELS));
                self.distance.reserve(gpu, texels(GI_DISTANCE_TEXELS));
                self.states.reserve(gpu, total as usize);
                // Nobody reads the light of a probe whose state is 0.
                encoder.clear_buffer(&self.states.buffer, 0, None);
                let atlases = Atlases::new(gpu, rows_of_atlas(total));
                (0, atlases, 0.0, schedule, total, Vec::new())
            };
        let probes_per_frame = scene.post_process.gi.probes_per_frame;
        match first {
            ProbesFirst::InView(view) => {
                entered.extend(schedule.list_unlit());
                let in_view = probes_in_view(&grids, scene, view);
                schedule.next_frame(&entered, &in_view, probes_per_frame);
            }
            ProbesFirst::ReadBy(boxes) => {
                let read = probes_read_by(&grids, scene, boxes);
                settling_count = read.len() as u32;
                let is_unlit = |probe: &u32| schedule.is_unlit(*probe);
                entered.extend(read.iter().copied().filter(is_unlit));
                schedule.next_settling_frame(&entered, &read, probes_per_frame);
            }
        }

        let rows = rows_of_atlas(schedule.probe_count());
        let mut first_probe = 0;
        let gpu_grids: Vec<_> = grids
            .iter()
            .map(|grid| {
                let origin = grid
                    .first_probe()
                    .offset_from(scene.camera.world_origin)
                    .as_vec3();
                let first = first_probe;
                first_probe += grid.probe_count();
                let [x, y, z] = grid.probe_counts;
                let [wrap_x, wrap_y, wrap_z] = grid.wrap();
                GpuGiGrid {
                    origin_and_spacing: origin.extend(grid.spacing_m).to_array(),
                    counts_and_first: [x, y, z, first],
                    wrap_and_atlas_rows: [wrap_x, wrap_y, wrap_z, rows],
                }
            })
            .collect();
        self.gpu_grids.write(gpu, &gpu_grids);

        let constants = constants_of(scene, &schedule);
        let ray_count = constants.probe_count * constants.rays_per_probe;
        self.rays.reserve(gpu, ray_count as usize);
        self.probes = Some(Probes {
            grids,
            schedule,
            settling_count,
            frame,
            atlases,
            exposure_changed: constants.exposure != last_exposure,
            constants,
        });
        self.write_updates(gpu, scene);
        gpu_grids.len() as u32
    }

    fn write_updates(&mut self, gpu: &Gpu, scene: &RenderScene) {
        let due = self.probes.iter().flat_map(|probes| probes.schedule.due());
        let settled_weight = scene.post_process.gi.history_weight;
        let updates: Vec<_> = due
            .map(|due| GpuGiProbeUpdate {
                ray_rotation: ray_rotation(due),
                probe: due.probe,
                history_weight: if due.is_new {
                    -1.0
                } else {
                    history_weight_of_update(u64::from(due.updates_before), settled_weight)
                },
                ..GpuGiProbeUpdate::default()
            })
            .collect();
        self.updates.write(gpu, &updates);
    }

    /// Of the group with the scene.
    pub fn grids(&self) -> (&'static str, BindResource<'_>) {
        ("GiGrids", (&self.gpu_grids.buffer).into())
    }

    /// Of the group with the light; empty without probes.
    pub fn light(&self) -> Vec<(&'static str, BindResource<'_>)> {
        let Some(Probes { atlases, .. }) = &self.probes else {
            return Vec::new();
        };
        vec![
            ("GiIrradianceAtlas", (&atlases.irradiance.read_view).into()),
            ("GiDistanceAtlas", (&atlases.distance.read_view).into()),
            ("GiProbeState", (&self.states.buffer).into()),
        ]
    }

    /// Traces some of the probes anew. The structure of the scene has to be built.
    pub fn record(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
    ) -> Result<()> {
        let Some(probes) = &self.probes else {
            return Ok(());
        };
        let (atlases, constants) = (&probes.atlases, &probes.constants);
        let count = constants.probe_count;
        let source = ("GiIrradiance", (&self.irradiance.buffer).into());
        let group = self.draw_irradiance.bind(gpu, &[source])?;
        let draw_irradiance = |encoder: &mut wgpu::CommandEncoder| {
            let target = &atlases.irradiance.view;
            draw_fullscreen(encoder, target, &self.draw_irradiance, &group, constants);
        };
        if probes.exposure_changed {
            draw_irradiance(encoder);
        }
        let updates = ("Update", (&self.updates.buffer).into());
        let rays = ("Ray", (&self.rays.buffer).into());
        let states = ("ProbeState", (&self.states.buffer).into());
        let distance = ("GiDistance", (&self.distance.buffer).into());
        let ray_groups = constants.rays_per_probe / GI_RAY_GROUP_SIZE;
        for (pipeline, reads, groups) in [
            (&self.trace, &[updates, rays][..], (ray_groups, count, 1)),
            (
                &self.blend_irradiance,
                &[updates, rays, source],
                (1, count, 1),
            ),
            (
                &self.blend_distance,
                &[updates, rays, distance],
                (1, count, 1),
            ),
            (
                &self.relocate,
                &[updates, rays, states],
                (count.div_ceil(32), 1, 1),
            ),
        ] {
            let own_group = pipeline.bind(gpu, reads)?;
            dispatch_with(encoder, pipeline, shared, &own_group, constants, groups);
        }
        draw_irradiance(encoder);
        let group = self.draw_distance.bind(gpu, &[distance])?;
        let target = &atlases.distance.view;
        draw_fullscreen(encoder, target, &self.draw_distance, &group, constants);
        Ok(())
    }

    /// Reads the probes once for each visible surface, so that overlapping surfaces do not each pay for it.
    pub fn look_up(
        &self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        view: &FrameView,
        depth: &wgpu::TextureView,
        normal_roughness: &wgpu::TextureView,
        target: &TargetTexture,
    ) -> Result<()> {
        let reads = [
            ("Depth", depth.into()),
            ("NormalRoughness", normal_roughness.into()),
        ];
        let group = self.look_up.bind(gpu, &reads)?;
        let constants = GiLookupPushConstants {
            screen: view.screen_shape(),
        };
        let into = [&target.view];
        draw_fullscreen_with(encoder, into, &self.look_up, shared, &group, &constants);
        Ok(())
    }

    /// What captures of the light around reflection probes need to know of the light around them in this frame.
    pub fn around_reflection_probes(
        &self,
        scene: &RenderScene,
        is_settled: bool,
    ) -> Option<GiAround> {
        let probes = self.probes.as_ref()?;
        let probes_per_frame = scene.post_process.gi.probes_per_frame;
        Some(GiAround {
            starts_over: probes.frame == 0,
            is_settled,
            frames_per_update: probes.settling_count.div_ceil(probes_per_frame.max(1)),
        })
    }

    /// Frames until the probes show the light of the scene as it is now.
    pub fn settle_frames(&self, scene: &RenderScene) -> u32 {
        let probes_per_frame = scene.post_process.gi.probes_per_frame;
        let probes = self.probes.as_ref().filter(|_| Self::is_wanted(scene));
        probes.map_or(0, |probes| {
            count_settle_frames(probes.settling_count, probes_per_frame)
        })
    }
}
