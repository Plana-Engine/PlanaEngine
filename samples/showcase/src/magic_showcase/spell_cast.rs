//! A mage casts one spell at a target. The cast prefab opens at the caster, the bolt prefab flies to the target, and
//! the impact prefab replaces it there.

use plana_core::asset_path::PrefabPath;
use plana_core::math::{Vec3, WorldPosition, rotation_facing};
use plana_gameplay::character_systems::move_by_root_motion;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_world::components::{GlobalTransform, Transform};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::prefab::SpawnOptions;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::Res;
use plana_world::world::{Commands, Entities};
use plana_world::{Component, Reflect};

/// A bolt starts at this share of its average speed and gathers speed on the way.
const BOLT_START_SPEED_RATIO: f32 = 0.55;
const BOLT_LOOK_AHEAD_RATIO: f32 = 0.02;

/// Showcase: casts a spell at its target once: cast, bolt, impact
#[derive(Clone, Debug, Reflect, Component)]
pub struct SpellCaster {
    pub cast: PrefabPath,
    pub bolt: PrefabPath,
    pub impact: PrefabPath,
    pub target: Option<EntityRef>,
    pub first_cast_sec: f32,
    /// From the start of the cast until the bolt leaves
    #[field(default = 1.0)]
    pub release_sec: f32,
    #[field(default = 30.0)]
    pub bolt_speed_mps: f32,
    pub bolt_arc_m: f32,
    #[field(transient, read_only)]
    pub time_sec: f32,
    #[field(transient, read_only)]
    pub cast_spawned: bool,
    #[field(transient, read_only)]
    pub bolt_spawned: bool,
}

/// Showcase: a flying spell that spawns its impact where it arrives
#[derive(Clone, Debug, Reflect, Component)]
pub struct SpellBolt {
    pub impact: PrefabPath,
    pub from: WorldPosition,
    pub to: WorldPosition,
    #[field(default = 1.0)]
    pub duration_sec: f32,
    pub arc_m: f32,
    pub age_sec: f32,
}

impl SpellBolt {
    /// From where the bolt left, at a share of its flight.
    fn way_at(&self, time_ratio: f32) -> Vec3 {
        let along =
            time_ratio * (BOLT_START_SPEED_RATIO + (1.0 - BOLT_START_SPEED_RATIO) * time_ratio);
        let path = self.to.offset_from(self.from).as_vec3();
        path * along + Vec3::Y * (4.0 * along * (1.0 - along) * self.arc_m)
    }
}

pub(super) fn cast_spells(
    entities: &Entities,
    time: Res<FixedTime>,
    mut casters: Query<(&mut SpellCaster, &GlobalTransform)>,
    places: Query<&GlobalTransform>,
    commands: Commands,
) {
    for (caster, hand) in &mut casters {
        caster.time_sec += time.delta_sec;
        let target = entities.resolve(&caster.target);
        let Some(target) = target.and_then(|target| places.get(target)) else {
            continue;
        };
        let to_target = target.position.offset_from(hand.position).as_vec3();
        let at_hand = || SpawnOptions::at(hand.position).with_rotation(rotation_facing(to_target));
        if !caster.cast_spawned && caster.time_sec >= caster.first_cast_sec {
            caster.cast_spawned = true;
            commands.spawn_prefab(&caster.cast, at_hand());
        }
        if !caster.bolt_spawned && caster.time_sec >= caster.first_cast_sec + caster.release_sec {
            caster.bolt_spawned = true;
            let bolt = SpellBolt {
                impact: caster.impact.clone(),
                from: hand.position,
                to: target.position,
                duration_sec: to_target.length() / caster.bolt_speed_mps,
                arc_m: caster.bolt_arc_m,
                age_sec: 0.0,
            };
            commands.spawn_prefab(&caster.bolt, at_hand().with_root(bolt));
        }
    }
}

pub(super) fn fly_bolts(
    time: Res<FixedTime>,
    mut bolts: Query<(EntityId, &mut SpellBolt, &mut Transform)>,
    commands: Commands,
) {
    for (entity, bolt, mut place) in &mut bolts {
        if bolt.age_sec >= bolt.duration_sec {
            continue;
        }
        bolt.age_sec += time.delta_sec;
        let time_ratio = (bolt.age_sec / bolt.duration_sec).min(1.0);
        let here = bolt.way_at(time_ratio);
        let next = bolt.way_at(time_ratio + BOLT_LOOK_AHEAD_RATIO);
        place.edit(|place| {
            place.position = bolt.from.translated(here);
            place.rotation = rotation_facing(next - here);
        });
        if time_ratio >= 1.0 {
            let back = bolt.from.offset_from(bolt.to).as_vec3();
            let impact = SpawnOptions::at(bolt.to).with_rotation(rotation_facing(back));
            commands.spawn_prefab(&bolt.impact, impact);
            commands.despawn(entity);
        }
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<SpellCaster>();
    types.component::<SpellBolt>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::PrePhysics, cast_spells);
    systems
        .add(SystemStage::PrePhysics, fly_bolts)
        .after(cast_spells)
        .after(move_by_root_motion);
}
