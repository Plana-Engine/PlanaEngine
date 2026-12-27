//! Small components that play once on their own clock: light up, grow, sway, disappear, spawn a prefab, or fall apart
//! under physics.

use plana_core::angle::{Degrees, Radians};
use plana_core::asset_path::{ParticleEffectPath, PrefabPath};
use plana_core::math::{Quat, Vec3};
use plana_core::particle_playback::ParticlePlayback;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_physics::components::{Collider, RigidBody, RigidBodyRuntime};
use plana_world::components::{GlobalTransform, ParticleEffect, PointLight, Transform};
use plana_world::entity::EntityId;
use plana_world::prefab::SpawnOptions;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::Commands;
use plana_world::world::params::Res;
use plana_world::{Component, Reflect};

use super::spell_cast::fly_bolts;
use super::{smooth_ramp, wobble};

const SHORTEST_SEC: f32 = 1e-3;
const SMALLEST_SCALE: f32 = 1e-3;

/// Showcase: brings its point light up and down once
#[derive(Clone, Debug, Reflect, Component)]
pub struct LightPulse {
    #[field(default = 1000.0)]
    pub peak_lm: f32,
    pub delay_sec: f32,
    #[field(default = 0.05)]
    pub rise_sec: f32,
    pub hold_sec: f32,
    #[field(default = 0.5)]
    pub fall_sec: f32,
    #[field(transient, read_only)]
    pub age_sec: f32,
}

/// Showcase: grows its entity from nothing, holds it and shrinks it away
#[derive(Clone, Debug, Reflect, Component)]
pub struct Grow {
    pub delay_sec: f32,
    #[field(default = 0.12)]
    pub grow_sec: f32,
    #[field(default = 1.0)]
    pub hold_sec: f32,
    #[field(default = 0.4)]
    pub shrink_sec: f32,
    #[field(default = Vec3::splat(1.0))]
    pub scale: Vec3,
    #[field(transient, read_only)]
    pub age_sec: f32,
}

/// Showcase: swings its entity a little, like cloth in the wind
#[derive(Clone, Debug, Reflect, Component)]
pub struct Sway {
    #[field(default = Degrees(3.0))]
    pub pitch_deg: Degrees,
    #[field(default = 0.3)]
    pub speed_hz: f32,
    #[field(default = 0.06)]
    pub stretch_ratio: f32,
    #[field(transient, read_only)]
    pub age_sec: f32,
}

/// Showcase: removes its entity after a time
#[derive(Clone, Debug, Reflect, Component)]
pub struct Expire {
    #[field(default = 1.0)]
    pub remaining_sec: f32,
}

/// Showcase: spawns a prefab at its place once, after a delay
#[derive(Clone, Debug, Reflect, Component)]
pub struct SpawnAfter {
    pub prefab: PrefabPath,
    pub delay_sec: f32,
    #[field(transient, read_only)]
    pub age_sec: f32,
    #[field(transient, read_only)]
    pub spawned: bool,
}

/// Showcase: hands its entity to physics after a time
#[derive(Clone, Debug, Reflect, Component)]
pub struct BreakAway {
    pub delay_sec: f32,
    /// Spawned where the loose piece hits something
    pub dust: PrefabPath,
    /// Effect the entity's ParticleEffect plays once it is loose
    pub trail: Option<ParticleEffectPath>,
    /// Losing this much speed in one tick counts as a hit
    #[field(default = 2.5)]
    pub dust_slowdown_mps: f32,
    /// Most hits that throw up dust
    #[field(default = 2)]
    pub dust_puffs: u32,
    #[field(transient, read_only)]
    pub age_sec: f32,
    #[field(transient, read_only)]
    pub speed_mps: f32,
    #[field(transient, read_only)]
    pub loose: bool,
}

fn pulse_lights(time: Res<FixedTime>, mut lights: Query<(&mut LightPulse, &mut PointLight)>) {
    for (pulse, light) in &mut lights {
        pulse.age_sec += time.delta_sec;
        let lit_sec = pulse.age_sec - pulse.delay_sec;
        let rise = smooth_ramp(lit_sec / pulse.rise_sec.max(SHORTEST_SEC));
        let falling_sec = lit_sec - pulse.rise_sec - pulse.hold_sec;
        let left = 1.0 - (falling_sec / pulse.fall_sec.max(SHORTEST_SEC)).clamp(0.0, 1.0);
        light.intensity_lm = pulse.peak_lm * rise * left * left * left;
    }
}

pub(super) fn move_parts(
    time: Res<FixedTime>,
    mut growing: Query<(EntityId, &mut Grow)>,
    mut swaying: Query<(EntityId, &mut Sway)>,
    mut places: Query<&mut Transform>,
) {
    for (entity, grow) in &mut growing {
        grow.age_sec += time.delta_sec;
        let grown_sec = grow.age_sec - grow.delay_sec;
        let missing = 1.0 - (grown_sec / grow.grow_sec.max(SHORTEST_SEC)).clamp(0.0, 1.0);
        let shrinking_sec = grown_sec - grow.grow_sec - grow.hold_sec;
        let shrunk = smooth_ramp(shrinking_sec / grow.shrink_sec.max(SHORTEST_SEC));
        let size = (1.0 - missing * missing * missing) * (1.0 - shrunk);
        if let Some(mut place) = places.get_mut(entity) {
            place.edit(|place| place.scale = grow.scale * size.max(SMALLEST_SCALE));
        }
    }
    for (entity, sway) in &mut swaying {
        sway.age_sec += time.delta_sec;
        let wind = wobble(sway.age_sec, sway.speed_hz);
        let pitch_rad = Radians::from(sway.pitch_deg).0;
        if let Some(mut place) = places.get_mut(entity) {
            place.edit(|place| {
                place.rotation = Quat::from_axis_angle(Vec3::X, wind.x * pitch_rad)
                    * Quat::from_axis_angle(Vec3::NEG_Z, wind.y * pitch_rad * 0.5);
                place.scale = Vec3::new(
                    1.0 + wind.z * sway.stretch_ratio * 0.5,
                    1.0,
                    1.0 + wind.x * sway.stretch_ratio,
                );
            });
        }
    }
}

fn end_and_start(
    time: Res<FixedTime>,
    mut expiring: Query<(EntityId, &mut Expire)>,
    mut spawning: Query<(&mut SpawnAfter, &GlobalTransform)>,
    commands: Commands,
) {
    for (entity, expire) in &mut expiring {
        if expire.remaining_sec <= 0.0 {
            continue;
        }
        expire.remaining_sec -= time.delta_sec;
        if expire.remaining_sec <= 0.0 {
            commands.despawn(entity);
        }
    }
    for (later, place) in &mut spawning {
        later.age_sec += time.delta_sec;
        if !later.spawned && later.age_sec >= later.delay_sec {
            later.spawned = true;
            let here = SpawnOptions::at(place.position).with_rotation(place.rotation);
            commands.spawn_prefab(&later.prefab, here);
        }
    }
}

impl BreakAway {
    /// Whether the loose piece hit something: it suddenly slowed down.
    fn has_hit(&mut self, velocity_mps: Vec3) -> bool {
        let before_mps = std::mem::replace(&mut self.speed_mps, velocity_mps.length());
        let is_still_falling = velocity_mps.y < -2.0;
        before_mps - self.speed_mps > self.dust_slowdown_mps && !is_still_falling
    }
}

fn break_pieces(
    time: Res<FixedTime>,
    mut pieces: Query<(
        &mut BreakAway,
        &GlobalTransform,
        Option<&RigidBodyRuntime>,
        Option<&mut RigidBody>,
        Option<&mut Collider>,
        Option<&mut ParticleEffect>,
    )>,
    commands: Commands,
) {
    for (piece, place, moving, body, shape, effect) in &mut pieces {
        piece.age_sec += time.delta_sec;
        if piece.loose {
            if let Some(moving) = moving
                && piece.dust_puffs > 0
                && piece.has_hit(moving.linear_velocity_mps)
            {
                piece.dust_puffs -= 1;
                commands.spawn_prefab(&piece.dust, SpawnOptions::at(place.position));
            }
            continue;
        }
        if piece.age_sec < piece.delay_sec {
            continue;
        }
        piece.loose = true;
        if let Some(body) = body {
            body.enabled = true;
        }
        if let Some(shape) = shape {
            shape.enabled = true;
        }
        if let Some(effect) = effect {
            effect.effect_path = piece.trail.clone();
            effect.playback = ParticlePlayback::Once;
        }
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<LightPulse>();
    types.component::<Grow>();
    types.component::<Sway>();
    types.component::<Expire>();
    types.component::<SpawnAfter>();
    types.component::<BreakAway>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::PrePhysics, pulse_lights);
    systems
        .add(SystemStage::PrePhysics, move_parts)
        .after(fly_bolts);
    systems
        .add(SystemStage::PrePhysics, end_and_start)
        .after(move_parts);
    systems
        .add(SystemStage::PrePhysics, break_pieces)
        .after(end_and_start);
}
