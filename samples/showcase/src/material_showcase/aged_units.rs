//! The Model of the units: a row of units built from the same materials, each aged in its own way. The parts of a unit
//! follow its aging through the shader params of their `MaterialOverride`.

use plana_core::math::{Vec3, smoothing_blend};
use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_world::components::{ChildOf, MaterialOverride, Transform};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::Entities;
use plana_world::world::params::Res;
use plana_world::{Component, Reflect};

/// Material showcase: ages the layered materials of its children
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Transform))]
pub struct AgedUnit {
    /// Place in the row, from 0
    pub order: u32,
    /// Its texts are the keys aged_unit.<Name> and .note
    pub name: StringId,
    pub label_offset_m: Vec3,
    /// x wetness, y dirt, z wear, each 0 to 1, that the unit starts with
    pub aging: Vec3,
    /// How fast the surfaces follow a new aging
    #[field(default = 3.0)]
    pub follow_per_sec: f32,
    #[field(transient)]
    pub placed: bool,
    /// The aging that was asked for last
    #[field(transient)]
    pub goal: Vec3,
    #[field(transient)]
    pub shown: Vec3,
}

pub(super) fn age_units(
    entities: &Entities,
    time: Res<FixedTime>,
    mut units: Query<&mut AgedUnit>,
    mut parts: Query<(&ChildOf, &mut MaterialOverride)>,
) {
    for unit in &mut units {
        if !unit.placed {
            unit.goal = unit.aging;
            unit.shown = unit.aging;
            unit.placed = true;
        }
        let blend = smoothing_blend(unit.follow_per_sec, time.delta_sec);
        unit.shown = unit.shown.lerp(unit.goal, blend);
    }
    for (child_of, material) in &mut parts {
        let parent = entities.resolve(&child_of.parent);
        if let Some(unit) = parent.and_then(|parent| units.get(parent)) {
            material.shader_params = unit.shown.extend(material.shader_params.w);
        }
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<AgedUnit>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::Gameplay, age_units);
}
