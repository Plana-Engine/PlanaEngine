use std::ops::{Deref, DerefMut};
use std::rc::Rc;

use plana_core::angle::{Degrees, Radians};
use plana_core::asset_path::MaterialPath;
use plana_core::files::Files;
use plana_core::math::Vec2;
use plana_core::uuid::Uuid;
use plana_particles::effect::{BlendMode, Emitter, Facing, Light, Lighting, Render, Sprite};
use plana_particles::simulation::{EffectInstance, EmitterState, Instances, Simulation, Source};
use plana_particles::values::{OverLife, Range};
use plana_render::scene::{
    LocalLight, LocalLightShape, ParticleCollision, ParticleCurveKey, ParticleDissolve,
    ParticleEmitter, ParticleFlipbook, ParticleShape, ParticleSpawn, ParticleStep, RenderScene,
};
use plana_water::spray::WaterSpraySources;
use plana_world::Resource;
use plana_world::components::{
    GlobalTransform, GlobalVisibility, ParticleBurstRequest, ParticleEffect, ParticleEffectRuntime,
    ParticlePlayback, RenderExtractKey,
};
use plana_world::entity::EntityId;
use plana_world::light_units::{candela_from_lumens, weighted_exposure};
use plana_world::query::Query;
use plana_world::time::{FixedTime, FrameTime};
use plana_world::world::commands::Commands;
use plana_world::world::params::{Res, ResMut, SrvMut, Taker};
use plana_world::world::{Entities, Service};

/// The effects that play in the world.
#[derive(Clone, Debug, Default, Resource)]
#[resource(key = RenderExtractKey)]
pub struct ParticleInstances(pub Instances);

impl Deref for ParticleInstances {
    type Target = Instances;
    fn deref(&self) -> &Instances {
        &self.0
    }
}
impl DerefMut for ParticleInstances {
    fn deref_mut(&mut self) -> &mut Instances {
        &mut self.0
    }
}

/// Reads the effect files and steps the effects.
pub struct ParticleEngine {
    pub simulation: Simulation,
    files: Rc<dyn Files>,
}

impl ParticleEngine {
    pub fn new(files: Rc<dyn Files>) -> Self {
        Self {
            simulation: Simulation::default(),
            files,
        }
    }
}

impl Service for ParticleEngine {
    const SERVICE_NAME: &'static str = "ParticleSimulation";
    type Key = RenderExtractKey;
}

type PlayingEffect = (
    EntityId,
    &'static GlobalTransform,
    &'static GlobalVisibility,
    &'static ParticleEffect,
    &'static mut ParticleEffectRuntime,
);

pub(crate) fn particles_step(
    entities: &Entities,
    time: Res<FixedTime>,
    mut engine: SrvMut<ParticleEngine>,
    mut instances: ResMut<ParticleInstances>,
    mut bursts: Taker<ParticleBurstRequest>,
    mut effects: Query<PlayingEffect>,
    spray: Option<Res<WaterSpraySources>>,
    commands: Commands<(ParticleEffect,)>,
) {
    let bursts = bursts.take();
    let mut played = Vec::new();
    let mut sources = Vec::new();
    for (entity, place, visibility, effect, runtime) in &effects {
        let Some(id) = entities.uuid(entity) else {
            continue;
        };
        let requested_bursts = bursts.iter().filter(|burst| burst.effect.id == id).count();
        played.push(entity);
        sources.push(Source {
            entity: id,
            effect_path: effect.effect_path.clone(),
            origin: place.position,
            teleport_serial: place.teleport_serial,
            axis: place.forward(),
            emitting: visibility.visible,
            playback: effect.playback,
            requested_bursts: u32::try_from(requested_bursts).unwrap_or(u32::MAX),
            played_sec: runtime.played_sec,
        });
    }
    if let Some(spray) = spray {
        sources.extend(spray_sources(&spray));
    }
    let ParticleEngine { simulation, files } = &mut *engine;
    let ended = simulation.step(
        &mut instances,
        &mut sources,
        files.as_ref(),
        time.delta_sec,
        time.is_paused(),
    );
    for (entity, source) in played.into_iter().zip(&sources) {
        if let Some((_, _, _, _, runtime)) = effects.get_mut(entity) {
            runtime.played_sec = source.played_sec;
        }
        if !ended.contains(&source.entity) {
            continue;
        }
        if source.playback == ParticlePlayback::OnceThenDespawn {
            commands.despawn(entity);
        } else {
            commands.remove::<ParticleEffect, _>(entity);
        }
    }
}

fn spray_sources(spray: &WaterSpraySources) -> impl Iterator<Item = Source> {
    const ID_SEED: u64 = 0x5072_6179;
    let sources = (0..).zip(&spray.sources);
    let playing = sources.filter(|(_, source)| source.effect.is_some());
    playing.map(|(index, source)| Source {
        effect_path: source.effect.clone(),
        origin: source.position,
        teleport_serial: source.jump_serial,
        axis: source.direction,
        emitting: source.left_sec > 0.0,
        ..Source::new(Uuid::from_seed(ID_SEED, index))
    })
}

pub(crate) fn particles_frame(time: Res<FrameTime>, mut instances: ResMut<ParticleInstances>) {
    instances.advance(time.game_delta_sec as f32, time.frame);
}

pub(crate) fn extract_particles(instances: &Instances, exposure: f32, scene: &mut RenderScene) {
    scene.particle_frame = instances.frame;
    scene.particle_steps = instances
        .frame_steps
        .iter()
        .map(|step| ParticleStep {
            delta_sec: step.delta_sec,
            spawns: step
                .spawns
                .iter()
                .map(|spawn| ParticleSpawn {
                    emitter_key: spawn.render_key,
                    count: spawn.count,
                    seed: spawn.seed,
                    origin: spawn.origin,
                    previous_origin: spawn.previous_origin,
                    axis: spawn.axis,
                })
                .collect(),
        })
        .collect();
    for instance in instances.by_entity.values() {
        let Some(effect) = &instance.effect else {
            continue;
        };
        let offset = instance.origin.offset_from(scene.camera.world_origin);
        if offset.as_vec3().length() > effect.cull_distance_m {
            continue;
        }
        for (emitter, state) in effect.emitters.iter().zip(&instance.states) {
            if let Render::Light(light) = &emitter.render {
                let light = particle_light(instance, emitter, light, state, exposure);
                scene.local_lights.extend(light);
            } else {
                let emitter = render_emitter(instance, emitter, state, exposure);
                scene.particle_emitters.push(emitter);
            }
        }
    }
}

/// The light of the newest particle; none when it is out.
fn particle_light(
    instance: &EffectInstance,
    emitter: &Emitter,
    light: &Light,
    state: &EmitterState,
    exposure: f32,
) -> Option<LocalLight> {
    let life_fraction = state.since_spawn_sec / emitter.lifetime.sec.max.max(0.01);
    if state.spawned_total == 0 || life_fraction >= 1.0 {
        return None;
    }
    let color = emitter.color.color.max * emitter.color_over_life.color.evaluate(life_fraction);
    let intensity_lm = light.intensity_lm * color.w;
    let offset_m = instance.axis * light.forward_offset_m;
    (intensity_lm > 0.0).then(|| LocalLight {
        direction: instance.axis,
        color: color.truncate(),
        intensity: candela_from_lumens(intensity_lm)
            * weighted_exposure(exposure, light.exposure_weight),
        range_m: light.range_m,
        cast_shadows: light.cast_shadows,
        effect_key: Some(instance.states[0].render_key),
        ..LocalLight::new(LocalLightShape::Point, instance.origin.translated(offset_m))
    })
}

fn ends_of(range: Range<f32>) -> Vec2 {
    Vec2::new(range.min, range.max)
}
fn radians_of(range: Range<f32>) -> Vec2 {
    let radians = |degrees| Radians::from(Degrees(degrees)).0;
    Vec2::new(radians(range.min), radians(range.max))
}
fn curve_of<T: Copy>(curve: &OverLife<T>) -> Vec<ParticleCurveKey<T>> {
    let keys = curve.keys.iter().map(|key| ParticleCurveKey {
        life_fraction: key.life_fraction,
        value: key.value,
    });
    keys.collect()
}

fn render_emitter(
    instance: &EffectInstance,
    emitter: &Emitter,
    state: &EmitterState,
    exposure: f32,
) -> ParticleEmitter {
    let look = Look::of(&emitter.render);
    let sprite = &look.sprite;
    let glow_exposure = weighted_exposure(exposure, sprite.exposure_weight);
    let six_way = sprite.six_way_light.as_ref();
    let distortion = sprite.uv_distortion.as_ref();
    let flipbook = sprite.flipbook.clone().unwrap_or_default();
    let vortex = &emitter.vortex;
    ParticleEmitter {
        key: state.render_key,
        effect_key: instance.states[0].render_key,
        max_particles: emitter.max_particles,
        origin: instance.origin,
        axis: instance.axis,
        moves_with_effect: emitter.moves_with_effect,
        spawns_continuously: emitter.spawn.rate_per_sec > 0.0,
        cone_half_angle_radians: Radians::from(emitter.cone_velocity.half_angle_deg).0,
        cone_inner_half_angle_radians: Radians::from(emitter.cone_velocity.inner_half_angle_deg).0,
        spawn_sphere_radius_m: emitter.spawn_sphere.radius_m.max(0.0),
        spawn_ring_radius_m: emitter.spawn_ring.radius_m,
        spawn_ring_width_m: emitter.spawn_ring.width_m,
        speed_mps: ends_of(emitter.cone_velocity.speed_mps),
        lifetime_sec: ends_of(emitter.lifetime.sec),
        size_m: ends_of(emitter.size.m),
        color_min: emitter.color.color.min,
        color_max: emitter.color.color.max,
        acceleration_mps2: emitter.acceleration.mps2,
        drag_per_sec: emitter.drag.per_sec.max(0.0),
        turbulence_strength_mps2: emitter.turbulence.strength_mps2.max(0.0),
        turbulence_scale_m: emitter.turbulence.scale_m,
        vortex_pull_mps2: vortex.pull_mps2,
        vortex_swirl_mps2: vortex.swirl_mps2,
        vortex_end_radius_m: vortex.end_radius_m,
        size_over_life: curve_of(&emitter.size_over_life.scale),
        color_over_life: curve_of(&emitter.color_over_life.color),
        collision: emitter
            .depth_collision
            .as_ref()
            .map(|collision| ParticleCollision {
                bounce: collision.bounce,
                friction: collision.friction,
                lifetime_loss: collision.lifetime_loss,
                surface_thickness_m: collision.surface_thickness_m,
            }),
        rotation_radians: radians_of(emitter.rotation.angle_deg),
        rotation_speed_radians_per_sec: radians_of(emitter.rotation.speed_deg_per_sec),
        emissive_scale: sprite.emissive_nits.max(0.0) * glow_exposure,
        lit: sprite.lighting == Lighting::Lit,
        additive: sprite.blend_mode == BlendMode::Additive,
        refraction_strength: sprite.refraction_strength,
        texture: six_way
            .map(|light| light.positive_texture.clone())
            .or_else(|| sprite.texture.clone()),
        six_way_negative_texture: six_way.map(|light| light.negative_texture.clone()),
        self_shadow: six_way.map_or(1.0, |light| light.self_shadow_scale.max(0.0)),
        shades_effect: six_way.is_some_and(|light| light.shades_effect),
        flipbook: ParticleFlipbook {
            columns: flipbook.columns,
            rows: flipbook.rows,
            motion_texture: flipbook.motion_texture.clone(),
            frames_per_sec: flipbook.frames_per_sec,
            random_start_frame: flipbook.random_start_frame,
            skip_frames: flipbook.skip_frames,
        },
        standing_height_ratio: sprite
            .standing
            .as_ref()
            .map_or(0.0, |standing| standing.height_ratio.max(0.0)),
        faces_effect: sprite.facing == Facing::Effect,
        velocity_stretch_sec: sprite.velocity_stretch_sec.max(0.0),
        uv_scroll_per_sec: sprite.uv_scroll,
        alpha_mask: sprite.alpha_mask.clone(),
        emission_texture: sprite.emission_texture.clone(),
        distortion_texture: distortion.map(|distortion| distortion.texture.clone()),
        distortion_strength: distortion.map_or(0.0, |distortion| distortion.strength),
        distortion_scroll_per_sec: distortion.map_or(Vec2::ZERO, |distortion| distortion.scroll),
        dissolve: emitter.dissolve.as_ref().map(|dissolve| ParticleDissolve {
            texture: dissolve.texture.clone(),
            amount: curve_of(&dissolve.amount),
            edge_width: dissolve.edge_width,
            aligned: dissolve.aligned,
            edge_radiance: dissolve.edge_color * (dissolve.edge_nits.max(0.0) * glow_exposure),
        }),
        shape: look.shape,
        sort_priority: sprite.sort_priority,
        material: look.material,
    }
}

/// A ribbon and a mesh look like a sprite in what they share with it.
struct Look {
    sprite: Sprite,
    shape: ParticleShape,
    material: Option<MaterialPath>,
}

impl Look {
    fn of(render: &Render) -> Self {
        let sprite = Self {
            sprite: Sprite::default(),
            shape: ParticleShape::Sprite,
            material: None,
        };
        match render {
            Render::Sprite(own) => Self {
                sprite: (**own).clone(),
                ..sprite
            },
            Render::Ribbon(ribbon) => Self {
                sprite: Sprite {
                    blend_mode: ribbon.blend_mode,
                    lighting: ribbon.lighting,
                    emissive_nits: ribbon.emissive_nits,
                    exposure_weight: ribbon.exposure_weight,
                    texture: ribbon.texture.clone(),
                    sort_priority: ribbon.sort_priority,
                    ..sprite.sprite
                },
                shape: ParticleShape::Ribbon,
                ..sprite
            },
            Render::Mesh(mesh) => Self {
                shape: ParticleShape::Mesh(mesh.mesh.clone()),
                material: mesh.material.clone(),
                ..sprite
            },
            Render::Light(_) => sprite,
        }
    }
}
