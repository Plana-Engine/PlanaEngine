//! Light that surfaces throw on each other. A grid of probes in each GI volume traces rays all around, and every surface
//! in the volume reads the probes near it.

use std::f32::consts::TAU;

use plana_core::error::Result;
use plana_rhi::wgpu;
use plana_rhi::{
    BindResource, ComputePipeline, Gpu, RenderPipeline, RenderRecipe, ShaderEntry, StorageBuffer,
    TargetTexture,
};

use super::taa::halton;
use super::{SharedGroups, dispatch_with, draw_fullscreen, draw_fullscreen_with};
use crate::camera::Camera;
use crate::gi_volumes::{
    GiVolumeLayout, ProbeUpdate, count_settle_frames, history_weight_of_update,
    round_rays_per_probe, select_gi_volumes,
};
use crate::globals::FrameView;
use crate::gpu_types::{
    GI_ATLAS_PROBES_PER_ROW, GI_DISTANCE_TEXELS, GI_IRRADIANCE_TEXELS, GI_MAX_PROBES,
    GI_MAX_VOLUMES, GI_RAY_GROUP_SIZE, GiLookupPushConstants, GiPushConstants, GpuGiVolume,
};
use crate::reflection_probes::GiAround;
use crate::scene::{GiVolume, RenderScene};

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

/// What the probes know. They keep it from frame to frame as long as their volumes stay the same.
struct Probes {
    volumes: Vec<GiVolume>,
    /// Counted from when they began to gather their light.
    frame: u64,
    atlases: Atlases,
    constants: GiPushConstants,
    /// The rays read the light of earlier bounces from the atlas, which holds it for the exposure of its last frame.
    exposure_changed: bool,
}

pub struct ProbeGi {
    trace: ComputePipeline,
    blend_irradiance: ComputePipeline,
    blend_distance: ComputePipeline,
    relocate: ComputePipeline,
    draw_irradiance: RenderPipeline,
    draw_distance: RenderPipeline,
    look_up: RenderPipeline,
    gpu_volumes: StorageBuffer<GpuGiVolume>,
    rays: StorageBuffer<[f32; 4]>,
    irradiance: StorageBuffer<[f32; 4]>,
    distance: StorageBuffer<[f32; 2]>,
    /// How far each probe moved out of a wall, and whether it knows anything.
    states: StorageBuffer<[f32; 4]>,
    probes: Option<Probes>,
    unlit: Vec<GiVolume>,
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

/// A random turn of the ray directions, different in each frame.
fn ray_rotation(frame: u64) -> [f32; 4] {
    let index = (frame % 4096) as u32 + 1;
    let [share, first, second] = [2, 3, 5].map(|base| halton(index, base));
    let (outer, inner) = ((1.0 - share).sqrt(), share.sqrt());
    let (first, second) = (TAU * first, TAU * second);
    [
        outer * first.sin(),
        outer * first.cos(),
        inner * second.sin(),
        inner * second.cos(),
    ]
}

fn constants_of(scene: &RenderScene, total_probes: u32, frame: u64) -> GiPushConstants {
    let post = &scene.post_process;
    let update = ProbeUpdate::of_frame(total_probes, post.gi.probes_per_frame, frame);
    let updates_before = frame * u64::from(update.probe_count) / u64::from(total_probes);
    GiPushConstants {
        total_probes,
        first_probe: update.first_probe,
        probe_count: update.probe_count,
        rays_per_probe: round_rays_per_probe(post.advanced.gi_rays_per_probe),
        history_weight: history_weight_of_update(updates_before, post.gi.history_weight),
        fast_history_weight: post.advanced.gi_fast_history_weight,
        ray_rotation: ray_rotation(frame),
        exposure: (-post.camera_exposure_ev100).exp2(),
        padding0: [0; 1],
    }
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
            gpu_volumes: StorageBuffer::new(gpu, "gi volumes"),
            rays: StorageBuffer::new(gpu, "gi rays"),
            irradiance: StorageBuffer::new(gpu, "gi irradiance"),
            distance: StorageBuffer::new(gpu, "gi distance"),
            states: StorageBuffer::new(gpu, "gi probe states"),
            probes: None,
            unlit: Vec::new(),
        })
    }

    pub fn is_wanted(scene: &RenderScene) -> bool {
        scene.post_process.gi.enabled && !scene.gi_volumes.is_empty()
    }

    /// The light of the probes for each pixel.
    pub fn lookup_target(gpu: &Gpu, size: (u32, u32)) -> TargetTexture {
        gpu.target("gi lookup", size, LOOKUP_FORMAT)
    }

    pub fn forget(&mut self) {
        self.probes = None;
        self.unlit.clear();
    }

    /// Places the probes. Returns how many volumes have some.
    pub fn place(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        scene: &RenderScene,
        camera: &Camera,
    ) -> u32 {
        let selected = select_gi_volumes(&scene.gi_volumes);
        self.report_unlit(&scene.gi_volumes, &selected);
        let volumes: Vec<GiVolume> = selected.iter().map(|&i| scene.gi_volumes[i]).collect();
        let layouts: Vec<_> = volumes.iter().map(GiVolumeLayout::of).collect();
        let total: u32 = layouts.iter().map(GiVolumeLayout::probe_count).sum();
        if total == 0 {
            self.probes = None;
            return 0;
        }
        let rows = total.div_ceil(GI_ATLAS_PROBES_PER_ROW);
        let mut first_probe = 0;
        let gpu_volumes: Vec<_> = volumes
            .iter()
            .zip(&layouts)
            .map(|(volume, layout)| {
                let center = volume.position.offset_from(camera.world_origin).as_vec3();
                let first = first_probe;
                first_probe += layout.probe_count();
                let [x, y, z] = layout.probe_counts;
                GpuGiVolume {
                    origin: (center + layout.first_probe_offset_m)
                        .extend(1.0 / rows as f32)
                        .to_array(),
                    spacing: layout.probe_spacing_m.extend(0.0).to_array(),
                    counts_and_first: [x, y, z, first],
                }
            })
            .collect();
        self.gpu_volumes.write(gpu, &gpu_volumes);

        let known = self.probes.take();
        let known = known.filter(|probes| probes.volumes == volumes);
        let (frame, atlases, last_exposure) = if let Some(known) = known {
            (known.frame + 1, known.atlases, known.constants.exposure)
        } else {
            let texels = |per_side: u32| (total * per_side * per_side) as usize;
            self.irradiance.reserve(gpu, texels(GI_IRRADIANCE_TEXELS));
            self.distance.reserve(gpu, texels(GI_DISTANCE_TEXELS));
            self.states.reserve(gpu, total as usize);
            // Nobody reads the light of a probe whose state is 0.
            encoder.clear_buffer(&self.states.buffer, 0, None);
            (0, Atlases::new(gpu, rows), 0.0)
        };
        let constants = constants_of(scene, total, frame);
        let ray_count = constants.probe_count * constants.rays_per_probe;
        self.rays.reserve(gpu, ray_count as usize);
        self.probes = Some(Probes {
            volumes,
            frame,
            atlases,
            exposure_changed: constants.exposure != last_exposure,
            constants,
        });
        gpu_volumes.len() as u32
    }

    /// What the probes hold counts for nothing from this frame on.
    pub fn gather_anew(&mut self, scene: &RenderScene) {
        if let Some(probes) = &mut self.probes {
            probes.frame = 0;
            probes.constants = constants_of(scene, probes.constants.total_probes, 0);
        }
    }

    /// Says once which volumes get no probes, and again when that changes.
    fn report_unlit(&mut self, volumes: &[GiVolume], selected: &[usize]) {
        let is_unlit = |(index, _): &(usize, &GiVolume)| !selected.contains(index);
        let unlit = volumes.iter().enumerate().filter(is_unlit);
        let unlit: Vec<_> = unlit.map(|(_, volume)| *volume).collect();
        if unlit == self.unlit {
            return;
        }
        for volume in &unlit {
            log::warn!(
                "The GI volume at ({:.1}, {:.1}, {:.1}) is off: it needs {} probes, and all volumes together get \
                 {GI_MAX_PROBES} probes and {GI_MAX_VOLUMES} volumes. A larger probe_spacing_m needs fewer",
                volume.position.x,
                volume.position.y,
                volume.position.z,
                GiVolumeLayout::of(volume).probe_count(),
            );
        }
        self.unlit = unlit;
    }

    /// Of the group with the scene.
    pub fn volumes(&self) -> (&'static str, BindResource<'_>) {
        ("GiVolumes", (&self.gpu_volumes.buffer).into())
    }

    /// Of the group with the light; empty when no volume has probes.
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
        let group = self.draw_irradiance.bind(gpu, 3, &[source])?;
        let draw_irradiance = |encoder: &mut wgpu::CommandEncoder| {
            let target = &atlases.irradiance.view;
            draw_fullscreen(encoder, target, &self.draw_irradiance, &group, constants);
        };
        if probes.exposure_changed {
            draw_irradiance(encoder);
        }
        let rays = ("Ray", (&self.rays.buffer).into());
        let states = ("ProbeState", (&self.states.buffer).into());
        let distance = ("GiDistance", (&self.distance.buffer).into());
        let ray_groups = constants.rays_per_probe / GI_RAY_GROUP_SIZE;
        for (pipeline, reads, groups) in [
            (&self.trace, &[rays][..], (ray_groups, count, 1)),
            (&self.blend_irradiance, &[rays, source], (1, count, 1)),
            (&self.blend_distance, &[rays, distance], (1, count, 1)),
            (&self.relocate, &[rays, states], (count.div_ceil(32), 1, 1)),
        ] {
            let own_group = pipeline.bind(gpu, 3, reads)?;
            dispatch_with(encoder, pipeline, shared, &own_group, constants, groups);
        }
        draw_irradiance(encoder);
        let group = self.draw_distance.bind(gpu, 3, &[distance])?;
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
        let group = self.look_up.bind(gpu, 3, &reads)?;
        let constants = GiLookupPushConstants {
            screen: view.screen_shape(),
        };
        let into = [&target.view];
        draw_fullscreen_with(encoder, into, &self.look_up, shared, &group, &constants);
        Ok(())
    }

    /// What captures of the light around reflection probes need to know of the volumes in this frame.
    pub fn around_reflection_probes(&self, is_settled: bool) -> Option<GiAround> {
        let probes = self.probes.as_ref()?;
        let constants = &probes.constants;
        Some(GiAround {
            starts_over: probes.frame == 0,
            is_settled,
            frames_per_update: constants
                .total_probes
                .div_ceil(constants.probe_count.max(1)),
        })
    }

    /// Frames until the probes show the light of the scene as it is now.
    pub fn settle_frames(&self, scene: &RenderScene) -> u32 {
        let probes_per_frame = scene.post_process.gi.probes_per_frame;
        let probes = self.probes.as_ref().filter(|_| Self::is_wanted(scene));
        probes.map_or(0, |probes| {
            count_settle_frames(probes.constants.total_probes, probes_per_frame)
        })
    }
}
