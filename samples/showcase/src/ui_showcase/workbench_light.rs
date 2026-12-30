//! The light of the workbench: it grows with the parts that are built.

use plana_core::math::{FloatExt, smoothing_blend};
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_world::components::PointLight;
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::Res;
use plana_world::{Component, Reflect};

use super::workbench::Workbench;

/// UI showcase: a light that grows with the parts that are built
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(PointLight))]
pub struct BenchLight {
    /// Without any part
    pub intensity_lm: f32,
    #[field(default = 2.0)]
    pub follow_per_sec: f32,
}

fn light_bench(
    time: Res<FixedTime>,
    benches: Query<&Workbench>,
    mut lights: Query<(&BenchLight, &mut PointLight)>,
) {
    let Some(bench) = benches.first() else {
        return;
    };
    let built = bench.parts.iter().filter(|part| part.built);
    let scale: f32 = built.map(|part| part.light_scale).product();
    for (light, point) in &mut lights {
        let blend = smoothing_blend(light.follow_per_sec, time.delta_sec);
        point.intensity_lm = point.intensity_lm.lerp(light.intensity_lm * scale, blend);
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<BenchLight>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::Gameplay, light_bench);
}
