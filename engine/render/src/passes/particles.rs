//! Particles live on the GPU: it spawns, moves, lights, sorts and draws them. Those that are meshes are drawn with the
//! other surfaces, the rest with what one can see through.

use std::collections::{HashMap, HashSet, VecDeque};

use plana_asset::asset_manager::AssetManager;
use plana_core::asset_path::TexturePath;
use plana_core::error::Result;
use plana_core::math::{Vec2, Vec3, WorldPosition, safe_normalize};
use plana_core::string_id::StringId;
use plana_rhi::OWN_GROUP;
use plana_rhi::wgpu;
use plana_rhi::{
    BindResource, ComputePipeline, Gpu, Readback, RenderPipeline, RenderRecipe, ShaderEntry,
    StorageBuffer,
};

use super::particle_refraction::SHIFT_FORMAT;
use super::ray_scene::SceneRays;
use super::surfaces::SurfaceTargets;
use super::{SharedGroups, TRANSMITTANCE_BLEND, color_attachment};
use crate::assets::GpuAssets;
use crate::geometry::{MeshPart, Winding};
use crate::globals::FrameView;
use crate::gpu_types::{
    GpuParticle, GpuParticleEmitter, GpuParticleMeshLod, GpuParticlePuff, GpuParticleRibbonSegment,
    GpuParticleSpawn, GpuParticleState, MATERIAL_FLAG_ALPHA_BLEND, PARTICLE_FLAG_MESH,
    PARTICLE_FLAG_SIX_WAY_LIGHT, ParticlePushConstants, ParticleSimulatePushConstants,
};
use crate::instances::{Instances, ParticleMeshes};
use crate::materials::BuiltinMaterial;
use crate::particle_emitters::{EmitterTextures, gpu_emitter};
use crate::particle_slots::{GpuStep, ParticleSlots};
use crate::scene::{BuiltinMesh, ParticleEmitter, ParticleShape, RenderScene};
use crate::surface_pipelines::{HDR_FORMAT, REACTIVE_FORMAT};
use crate::transparent_order::{Transparent, TransparentItem, TransparentRun};
use crate::uploads::Urgency;

const MOST_MESH_INSTANCES_OF_EMITTER: u64 = 65_536;
const VERTICES_OF_SPRITE: u32 = 6;

/// How many particles or emitters one group of the shaders takes.
const GROUP_PARTICLES: u32 = 64;
/// What the sort brings in order within one group.
const SORT_BLOCK: u32 = 1024;
const SORT_STEP_GROUP: u32 = 256;

/// Pairs of a key and the draw it stands for.
type SortPair = [u32; 2];

struct Pipelines {
    spawn: ComputePipeline,
    update: ComputePipeline,
    update_meshes: ComputePipeline,
    light_smoke: ComputePipeline,
    join_ribbons: ComputePipeline,
    find_runs: ComputePipeline,
    sort_blocks: ComputePipeline,
    sort_step: ComputePipeline,
    merge_blocks: ComputePipeline,
    draw: RenderPipeline,
}

struct Buffers {
    emitters: StorageBuffer<GpuParticleEmitter>,
    spawns: StorageBuffer<GpuParticleSpawn>,
    /// How many draws there are, how many particles each emitter has, and how many draws each run has and where they
    /// start.
    counts: StorageBuffer<u32>,
    sprites: StorageBuffer<GpuParticle>,
    ribbons: StorageBuffer<GpuParticleRibbonSegment>,
    puffs: StorageBuffer<GpuParticlePuff>,
    sort_pairs: StorageBuffer<SortPair>,
    mesh_lods: StorageBuffer<GpuParticleMeshLod>,
}

/// What the passes of one frame need to know.
struct ParticleFrame {
    /// Of the emitters.
    keys: Vec<u64>,
    constants: ParticleSimulatePushConstants,
    /// At least one, as an empty step still says where everything is.
    steps: Vec<GpuStep>,
    start_sec: f32,
    largest_emitter: u32,
    has_ribbons: bool,
    has_smoke: bool,
    has_meshes: bool,
    /// The slots of the emitters in each run.
    run_slots: Vec<u32>,
    axes: [[f32; 4]; 3],
    draw_group: Option<wgpu::BindGroup>,
}

pub struct Particles {
    pipelines: Pipelines,
    slots: ParticleSlots,
    buffers: Buffers,
    frame: Option<ParticleFrame>,
    /// None until the first frame, whose number is 0.
    last_particle_frame: Option<u64>,
    has_reported_no_room: bool,
    too_large_meshes: HashSet<String>,
    live_counts: LiveCounts,
}

/// What particles are made from.
pub struct ParticleSource<'a> {
    pub scene: &'a RenderScene,
    pub view: &'a FrameView,
    pub manager: &'a AssetManager,
    pub runs: &'a [TransparentRun],
}

/// `addresses`: of the meshes for rays, one for each level, if there are rays.
fn mesh_lods(meshes: &[ParticleMeshes], addresses: &[u64]) -> Vec<GpuParticleMeshLod> {
    let mut addresses = addresses.iter().copied();
    let mut lods = Vec::new();
    for parts in meshes.iter().flat_map(|meshes| &meshes.levels) {
        let address = addresses.next().unwrap_or(0);
        let errors_m = parts.iter().map(|part| part.simplify_error_m);
        let simplify_error_m = errors_m.fold(0.0, f32::max);
        lods.extend(parts.iter().map(|part| GpuParticleMeshLod {
            first_index: part.first_index,
            index_count: part.index_count,
            simplify_error_m,
            ray_mesh_address_low: address as u32,
            ray_mesh_address_high: (address >> 32) as u32,
        }));
    }
    lods
}

/// The emitters for `transparent_runs`.
pub fn transparent_items(
    emitters: &[ParticleEmitter],
    camera: WorldPosition,
) -> impl Iterator<Item = TransparentItem> {
    emitters.iter().enumerate().map(move |(index, emitter)| {
        let offset = emitter.origin.offset_from(camera).as_vec3();
        TransparentItem {
            what: Transparent::Emitter(index),
            sort_priority: emitter.sort_priority,
            distance_squared: offset.dot(offset),
        }
    })
}

/// The slots of the emitters in each run, and the run of each emitter.
fn count_runs(runs: &[TransparentRun], emitters: &[ParticleEmitter]) -> (Vec<u32>, Vec<u32>) {
    let mut run_of = vec![0; emitters.len()];
    let mut run_slots = Vec::new();
    for run in runs {
        let TransparentRun::Emitters(members) = run else {
            continue;
        };
        let mut slots = 0;
        for &member in members {
            run_of[member] = run_slots.len() as u32;
            if !matches!(emitters[member].shape, ParticleShape::Mesh(_)) {
                slots += emitters[member].max_particles.max(1);
            }
        }
        run_slots.push(slots);
    }
    (run_slots, run_of)
}

/// The solid parts of the mesh that each particle is.
fn mesh_parts(
    gpu: &Gpu,
    manager: &AssetManager,
    assets: &mut GpuAssets,
    path: &str,
    material: Option<&str>,
    urgency: Urgency,
) -> Vec<MeshPart> {
    let parts = if let Some(builtin) = BuiltinMesh::from_path(path) {
        let mut part = assets.geometry.builtin(builtin, Winding::AsCooked);
        part.material_index = material.map_or(BuiltinMaterial::Solid as u32, |material| {
            assets.material(gpu, manager, material, urgency)
        });
        vec![part]
    } else {
        let material = material.map(StringId::new);
        let drawn = assets.mesh(
            gpu,
            manager,
            StringId::new(path),
            material,
            Winding::AsCooked,
            urgency,
        );
        drawn.map_or_else(Vec::new, |drawn| drawn.parts.to_vec())
    };
    let is_solid = |part: &MeshPart| {
        let material = assets.materials.get(part.material_index);
        material.material_flags & MATERIAL_FLAG_ALPHA_BLEND == 0 && part.lods[0].index_count > 0
    };
    let parts: Vec<_> = parts.into_iter().filter(is_solid).collect();
    for part in &parts {
        // Only the GPU knows where they fly.
        assets.materials.need(part.material_index, f32::INFINITY);
    }
    parts
}

fn load_textures(
    gpu: &Gpu,
    manager: &AssetManager,
    assets: &mut GpuAssets,
    emitter: &ParticleEmitter,
    urgency: Urgency,
) -> EmitterTextures {
    let mut load =
        |path: Option<&TexturePath>| assets.texture(gpu, manager, path?.as_str(), urgency);
    // Without an amount nothing dissolves.
    let dissolve = emitter.dissolve.as_ref();
    let dissolve = dissolve.filter(|dissolve| !dissolve.amount.is_empty());
    EmitterTextures {
        color: load(emitter.texture.as_ref()),
        six_way_negative: load(emitter.six_way_negative_texture.as_ref()),
        flipbook_motion: load(emitter.flipbook.motion_texture.as_ref()),
        alpha_mask: load(emitter.alpha_mask.as_ref()),
        emission: load(emitter.emission_texture.as_ref()),
        distortion: load(emitter.distortion_texture.as_ref()),
        dissolve: dissolve.and_then(|dissolve| load(Some(&dissolve.texture))),
    }
}

/// Brings what the emitters show to the GPU, as much as fits into a frame.
pub fn prepare_assets(
    gpu: &Gpu,
    manager: &AssetManager,
    assets: &mut GpuAssets,
    scene: &RenderScene,
) {
    let urgency = scene.urgency();
    for emitter in &scene.particle_emitters {
        load_textures(gpu, manager, assets, emitter, urgency);
        if let ParticleShape::Mesh(path) = &emitter.shape {
            let material = emitter.material.as_deref();
            mesh_parts(gpu, manager, assets, path.as_str(), material, urgency);
        }
    }
}

/// Tells each emitter which others belong to its effect. They stand next to each other.
fn join_effects(emitters: &[ParticleEmitter], packed: &mut [GpuParticleEmitter]) {
    let mut first = 0;
    for effect in emitters.chunk_by(|a, b| a.effect_key == b.effect_key) {
        for emitter in &mut packed[first..first + effect.len()] {
            emitter.first_effect_emitter = first as u32;
            emitter.effect_emitter_count = effect.len() as u32;
        }
        first += effect.len();
    }
}

impl Particles {
    pub fn new(gpu: &Gpu) -> Result<Self> {
        let compute = |entry| gpu.compute_pipeline(&ShaderEntry::new("ParticleSimulate", entry));
        let target = |format| {
            Some(wgpu::ColorTargetState {
                format,
                blend: Some(TRANSMITTANCE_BLEND),
                write_mask: wgpu::ColorWrites::ALL,
            })
        };
        let draw = RenderRecipe {
            vertex: ShaderEntry::new("Particles", "VertexMain"),
            targets: &[HDR_FORMAT, REACTIVE_FORMAT, SHIFT_FORMAT].map(target),
            ..RenderRecipe::fullscreen("Particles", "FragmentMain")
        };
        Ok(Self {
            pipelines: Pipelines {
                spawn: compute("SpawnMain")?,
                update: compute("UpdateMain")?,
                update_meshes: compute("MeshUpdateMain")?,
                light_smoke: compute("SixWayLightMain")?,
                join_ribbons: compute("RibbonMain")?,
                find_runs: compute("RunRangesMain")?,
                sort_blocks: compute("SortLocalMain")?,
                sort_step: compute("SortStepMain")?,
                merge_blocks: compute("SortMergeMain")?,
                draw: gpu.render_pipeline(&draw)?,
            },
            slots: ParticleSlots::new(gpu),
            buffers: Buffers {
                emitters: StorageBuffer::new(gpu, "particle emitters"),
                spawns: StorageBuffer::new(gpu, "particle spawns"),
                counts: StorageBuffer::with_usage(
                    gpu,
                    "particle counts",
                    wgpu::BufferUsages::STORAGE | wgpu::BufferUsages::COPY_SRC,
                ),
                sprites: StorageBuffer::new(gpu, "particle sprites"),
                ribbons: StorageBuffer::new(gpu, "particle ribbons"),
                puffs: StorageBuffer::new(gpu, "smoke puffs"),
                sort_pairs: StorageBuffer::new(gpu, "particle sort pairs"),
                mesh_lods: StorageBuffer::new(gpu, "particle mesh LODs"),
            },
            frame: None,
            last_particle_frame: None,
            has_reported_no_room: false,
            too_large_meshes: HashSet::new(),
            live_counts: LiveCounts::default(),
        })
    }

    /// By the key of the emitter, as they were a few frames ago.
    pub fn live_counts(&self) -> &HashMap<u64, u32> {
        &self.live_counts.newest
    }

    /// Before the instances go to the GPU, as particles that are meshes are among them.
    pub fn prepare(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        source: &ParticleSource<'_>,
        assets: &mut GpuAssets,
        instances: &mut Instances,
    ) -> Result<()> {
        self.frame = None;
        self.live_counts.collect(gpu)?;
        let scene = source.scene;
        let last_frame = self.last_particle_frame.replace(scene.particle_frame);
        let is_new_step = last_frame != Some(scene.particle_frame);
        let left_out = scene.left_out.as_ref();
        let left_out = left_out.map_or(&[][..], |left_out| &left_out.emitters);
        let new_ranges = match self.slots.lay_out(gpu, &scene.particle_emitters, left_out) {
            Ok(new_ranges) => new_ranges,
            Err(error) => {
                if !self.has_reported_no_room {
                    log::warn!("No particles are drawn: {error}");
                    self.has_reported_no_room = true;
                }
                return Ok(());
            }
        };
        self.has_reported_no_room = false;
        if scene.particle_emitters.is_empty() {
            self.live_counts.newest.clear();
            return Ok(());
        }
        for range in new_ranges {
            const STATE_BYTES: u64 = size_of::<GpuParticleState>() as u64;
            encoder.clear_buffer(
                &self.slots.states.buffer,
                u64::from(range.start) * STATE_BYTES,
                Some(u64::from(range.end - range.start) * STATE_BYTES),
            );
        }

        let steps: &[_] = if is_new_step {
            &scene.particle_steps
        } else {
            &[]
        };
        let (mut steps, spawns) = self.slots.spawn(steps);
        if steps.is_empty() {
            steps.push(GpuStep::default());
        }
        let (run_slots, run_of) = count_runs(source.runs, &scene.particle_emitters);
        let mut emitters = Vec::new();
        let mut ray_instance_count = 0;
        let mut mesh_lod_count = 0;
        let mut draws = 0;
        for (emitter, run) in scene.particle_emitters.iter().zip(run_of) {
            let textures = load_textures(gpu, source.manager, assets, emitter, Urgency::Now);
            let slots = self.slots.of(emitter);
            let camera = source.view.camera.world_origin;
            let mut packed = gpu_emitter(emitter, &textures, slots.anchor, camera);
            packed.draw_run = run;
            packed.slot_offset = slots.range.start;
            packed.capacity = slots.count();
            packed.next_particle = slots.next_particle;
            if let ParticleShape::Mesh(path) = &emitter.shape {
                let (path, material) = (path.as_str(), emitter.material.as_deref());
                let urgency = source.scene.urgency();
                let parts = mesh_parts(gpu, source.manager, assets, path, material, urgency);
                let needed = parts.len() as u64 * u64::from(packed.capacity);
                if needed > MOST_MESH_INSTANCES_OF_EMITTER {
                    if self.too_large_meshes.insert(path.to_owned()) {
                        log::warn!(
                            "Particles of '{path}' are not drawn. They need {needed} instances, but there are \
                             {MOST_MESH_INSTANCES_OF_EMITTER} at most."
                        );
                    }
                } else if !parts.is_empty() {
                    packed.first_mesh_instance =
                        instances.add_particles(&parts, &assets.materials, packed.capacity);
                    packed.instances_per_particle = parts.len() as u32;
                    packed.first_mesh_lod = mesh_lod_count;
                    packed.mesh_lod_count = instances
                        .particle_meshes
                        .last()
                        .map_or(0, |meshes| meshes.levels.len() as u32);
                    mesh_lod_count += packed.mesh_lod_count * packed.instances_per_particle;
                    packed.first_ray_instance = ray_instance_count;
                    ray_instance_count += packed.capacity;
                }
            } else {
                packed.first_draw = draws;
                draws += packed.capacity;
            }
            emitters.push(packed);
        }
        join_effects(&scene.particle_emitters, &mut emitters);
        self.start_frame(gpu, encoder, source, &emitters, &spawns, steps, run_slots);
        Ok(())
    }

    fn start_frame(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        source: &ParticleSource<'_>,
        emitters: &[GpuParticleEmitter],
        spawns: &[GpuParticleSpawn],
        steps: Vec<GpuStep>,
        run_slots: Vec<u32>,
    ) {
        let (scene, view) = (source.scene, source.view);
        let shapes = || scene.particle_emitters.iter().map(|emitter| &emitter.shape);
        let has_ribbons = shapes().any(|shape| *shape == ParticleShape::Ribbon);
        let has_smoke = emitters
            .iter()
            .any(|emitter| emitter.flags & PARTICLE_FLAG_SIX_WAY_LIGHT != 0);
        let are_drawn = emitters
            .iter()
            .filter(|emitter| emitter.flags & PARTICLE_FLAG_MESH == 0);
        let draws: u32 = are_drawn.map(|emitter| emitter.capacity).sum();
        let sort_count = draws.next_power_of_two().max(SORT_BLOCK);

        let buffers = &mut self.buffers;
        buffers.emitters.write(gpu, emitters);
        buffers.spawns.write(gpu, spawns);
        buffers.sprites.reserve(gpu, draws as usize);
        buffers.sort_pairs.reserve(gpu, sort_count as usize);
        if has_ribbons {
            buffers.ribbons.reserve(gpu, draws as usize);
        }
        if has_smoke {
            let slots = self.slots.states.used_end();
            buffers.puffs.reserve(gpu, slots as usize);
        }
        let count_words = emitters.len() + 2 * run_slots.len();
        buffers.counts.reserve(gpu, count_words);
        encoder.clear_buffer(&buffers.counts.buffer, 0, None);
        let sort_bytes = u64::from(sort_count) * size_of::<SortPair>() as u64;
        encoder.clear_buffer(&buffers.sort_pairs.buffer, 0, Some(sort_bytes));

        let camera = &view.camera;
        let forward = safe_normalize(camera.forward, Vec3::NEG_Z);
        let right = safe_normalize(forward.cross(camera.up), Vec3::X);
        let axes = [right, right.cross(forward), forward].map(|axis| axis.extend(0.0).to_array());
        let camera_moved = camera
            .world_origin
            .offset_from(view.previous.camera)
            .as_vec3();
        let shape = camera.view_shape();
        let pixel_m = 2.0 * Vec2::new(shape.half_slope.y, shape.half_offset.y) / view.size.1 as f32;
        self.frame = Some(ParticleFrame {
            keys: scene
                .particle_emitters
                .iter()
                .map(|emitter| emitter.key)
                .collect(),
            constants: ParticleSimulatePushConstants {
                emitter_count: emitters.len() as u32,
                sort_count,
                run_count: run_slots.len() as u32,
                camera_move_x: camera_moved.x,
                camera_move_y: camera_moved.y,
                camera_move_z: camera_moved.z,
                pixel_slope: pixel_m.x,
                pixel_offset_m: pixel_m.y,
                ..Default::default()
            },
            start_sec: scene.elapsed_sec - steps.iter().map(|step| step.delta_sec).sum::<f32>(),
            steps,
            largest_emitter: emitters
                .iter()
                .map(|emitter| emitter.capacity)
                .max()
                .unwrap_or(0),
            has_ribbons,
            has_smoke,
            has_meshes: shapes().any(|shape| matches!(shape, ParticleShape::Mesh(_))),
            run_slots,
            axes,
            draw_group: None,
        });
    }

    /// Particles that are meshes, before the culling. No group of the scene may be in use, as it has the instances too.
    /// `rays`: if there are any in this frame, after they were placed.
    pub fn record_meshes(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        instances: &Instances,
        instance_buffer: &wgpu::Buffer,
        rays: Option<&SceneRays>,
    ) -> Result<()> {
        let Some(frame) = self.frame.as_ref().filter(|frame| frame.has_meshes) else {
            return Ok(());
        };
        let addresses = rays.map_or(&[][..], |rays| &rays.particle_mesh_addresses);
        let lods = mesh_lods(&instances.particle_meshes, addresses);
        self.buffers.mesh_lods.write(gpu, &lods);
        let buffers = &self.buffers;
        let reads = [
            ("Emitter", (&buffers.emitters.buffer).into()),
            ("Spawn", (&buffers.spawns.buffer).into()),
            ("State", (&self.slots.states.buffer).into()),
            ("Stats", (&buffers.counts.buffer).into()),
            ("Instance", instance_buffer.into()),
            ("RayInstances", rays.map(SceneRays::instances).into()),
            ("MeshLod", (&buffers.mesh_lods.buffer).into()),
        ];
        let own = self.pipelines.update_meshes.bind(gpu, &reads)?;
        let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
            label: Some("particle meshes"),
            ..Default::default()
        });
        pass.set_bind_group(OWN_GROUP, &own, &[]);
        let constants = ParticleSimulatePushConstants {
            mesh_pass: 1,
            has_ray_instances: u32::from(rays.is_some()),
            ..frame.constants
        };
        self.record_steps(&mut pass, frame, constants, |pass| {
            pass.set_pipeline(&self.pipelines.update_meshes.pipeline);
        });
        Ok(())
    }

    fn record_steps(
        &self,
        pass: &mut wgpu::ComputePass<'_>,
        frame: &ParticleFrame,
        mut constants: ParticleSimulatePushConstants,
        set_update: impl Fn(&mut wgpu::ComputePass<'_>),
    ) {
        constants.time_sec = frame.start_sec;
        for (index, step) in frame.steps.iter().enumerate() {
            constants.delta_sec = step.delta_sec;
            constants.time_sec += step.delta_sec;
            constants.first_spawn = step.spawns.start;
            constants.last_step = u32::from(index + 1 == frame.steps.len());
            if !step.spawns.is_empty() {
                pass.set_pipeline(&self.pipelines.spawn.pipeline);
                pass.set_immediates(0, bytemuck::bytes_of(&constants));
                let groups = step.most_spawned.div_ceil(GROUP_PARTICLES);
                pass.dispatch_workgroups(groups, step.spawns.len() as u32, 1);
            }
            set_update(pass);
            pass.set_immediates(0, bytemuck::bytes_of(&constants));
            let groups = frame.largest_emitter.div_ceil(GROUP_PARTICLES);
            pass.dispatch_workgroups(groups, constants.emitter_count, 1);
        }
    }

    /// All other particles, after the depth and the light that they need.
    pub fn record_sprites(
        &mut self,
        gpu: &Gpu,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        depth: &wgpu::TextureView,
    ) -> Result<()> {
        let Some(mut frame) = self.frame.take() else {
            return Ok(());
        };
        let buffers = &self.buffers;
        let optional = |is_used: bool, buffer| BindResource::from(is_used.then_some(buffer));
        let ribbons = optional(frame.has_ribbons, &buffers.ribbons.buffer);
        let drawn = [
            ("Emitter", (&buffers.emitters.buffer).into()),
            ("Stats", (&buffers.counts.buffer).into()),
            ("Draw", (&buffers.sprites.buffer).into()),
            ("SortKey", (&buffers.sort_pairs.buffer).into()),
            ("Ribbon", ribbons),
            ("Depth", depth.into()),
        ];
        let mut reads = drawn.to_vec();
        reads.extend([
            ("Spawn", (&buffers.spawns.buffer).into()),
            ("State", (&self.slots.states.buffer).into()),
            ("Puff", optional(frame.has_smoke, &buffers.puffs.buffer)),
        ]);
        let pipelines = &self.pipelines;
        let own = pipelines.update.bind(gpu, &reads)?;
        let mut pass = encoder.begin_compute_pass(&wgpu::ComputePassDescriptor {
            label: Some("particles"),
            ..Default::default()
        });
        pass.set_bind_group(OWN_GROUP, &own, &[]);
        self.record_steps(&mut pass, &frame, frame.constants, |pass| {
            shared.set_for_computing(pass, &pipelines.update);
        });
        let by_emitter = (
            frame.largest_emitter.div_ceil(GROUP_PARTICLES),
            frame.constants.emitter_count,
        );
        let mut run = |pipeline: &ComputePipeline,
                       (x, y): (u32, u32),
                       constants: &ParticleSimulatePushConstants| {
            shared.set_for_computing(&mut pass, pipeline);
            pass.set_immediates(0, bytemuck::bytes_of(constants));
            pass.dispatch_workgroups(x, y, 1);
        };
        if frame.has_smoke {
            run(&pipelines.light_smoke, by_emitter, &frame.constants);
        }
        if frame.has_ribbons {
            run(&pipelines.join_ribbons, by_emitter, &frame.constants);
        }
        run(&pipelines.find_runs, (1, 1), &frame.constants);
        pipelines.sort(frame.constants, run);
        drop(pass);
        let keys = std::mem::take(&mut frame.keys);
        let live = Readback::record(gpu, encoder, &buffers.counts.buffer, 0, keys.len() as u32);
        self.live_counts.on_the_way.push_back((keys, live));
        frame.draw_group = Some(pipelines.draw.bind(gpu, &drawn)?);
        self.frame = Some(frame);
        Ok(())
    }

    /// `run`: how many runs of particles were drawn before.
    pub fn record_run(
        &self,
        encoder: &mut wgpu::CommandEncoder,
        shared: &SharedGroups,
        run: usize,
        targets: &SurfaceTargets,
        shift: &wgpu::TextureView,
    ) {
        let Some(frame) = &self.frame else {
            return;
        };
        let slot_count = frame.run_slots[run];
        let Some(own) = frame.draw_group.as_ref().filter(|_| slot_count > 0) else {
            return;
        };
        let run_count_word = frame.constants.emitter_count + run as u32;
        let [camera_right, camera_up, camera_forward] = frame.axes;
        let constants = ParticlePushConstants {
            slot_count,
            run_count_word,
            run_first_word: run_count_word + frame.constants.run_count,
            camera_right,
            camera_up,
            camera_forward,
            padding0: [0; 1],
        };
        let mut pass = encoder.begin_render_pass(&wgpu::RenderPassDescriptor {
            label: Some("particles"),
            color_attachments: &[
                Some(color_attachment(&targets.color.view, None)),
                Some(color_attachment(&targets.reactive.view, None)),
                Some(color_attachment(shift, None)),
            ],
            ..Default::default()
        });
        shared.set_for_drawing(&mut pass, &self.pipelines.draw);
        pass.set_bind_group(OWN_GROUP, own, &[]);
        pass.set_immediates(0, bytemuck::bytes_of(&constants));
        pass.draw(0..slot_count * VERTICES_OF_SPRITE, 0..1);
    }
}

impl Pipelines {
    /// Bitonic: each block is sorted inside one group, then blocks of twice the size are merged until one is left.
    fn sort(
        &self,
        mut constants: ParticleSimulatePushConstants,
        mut run: impl FnMut(&ComputePipeline, (u32, u32), &ParticleSimulatePushConstants),
    ) {
        let count = constants.sort_count;
        let blocks = (count / SORT_BLOCK, 1);
        run(&self.sort_blocks, blocks, &constants);
        let mut size = SORT_BLOCK * 2;
        while size <= count {
            constants.sort_block_size = size;
            let mut distance = size / 2;
            while distance >= SORT_BLOCK {
                constants.sort_compare_distance = distance;
                let groups = (count / 2).div_ceil(SORT_STEP_GROUP);
                run(&self.sort_step, (groups, 1), &constants);
                distance /= 2;
            }
            run(&self.merge_blocks, blocks, &constants);
            size *= 2;
        }
    }
}

/// How many particles are alive. The GPU knows, and tells it a few frames later.
#[derive(Default)]
struct LiveCounts {
    newest: HashMap<u64, u32>,
    /// From old to new, with the keys of the emitters.
    on_the_way: VecDeque<(Vec<u64>, Readback)>,
}

impl LiveCounts {
    fn collect(&mut self, gpu: &Gpu) -> Result<()> {
        while let Some((keys, counts)) = self.on_the_way.front()
            && let Some(counts) = counts.words(gpu)?
        {
            self.newest = keys.iter().copied().zip(counts).collect();
            self.on_the_way.pop_front();
        }
        Ok(())
    }
}
