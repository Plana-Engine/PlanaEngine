//! Lets one weather follow another, so that marks fill up with snow and the snow melts.

use plana_core::asset_path::PrefabPath;
use plana_core::log;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_world::entity::EntityId;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::weather::{self, Weather};
use plana_world::world::World;
use plana_world::{Component, Reflect};

/// Marsh showcase: the scene's weather turns into one of these after the other, again and again
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(Weather))]
pub struct WeatherCycle {
    /// The scene starts with the first one
    pub weathers: Vec<PrefabPath>,
    #[field(default = 60.0, at_least = 1.0)]
    pub each_sec: f32,
    /// How long the current one has lasted
    #[field(read_only)]
    pub passed_sec: f32,
    #[field(read_only)]
    pub current: u32,
}

fn next_weather(cycle: &mut WeatherCycle, delta_sec: f32) -> Option<PrefabPath> {
    cycle.passed_sec += delta_sec;
    if cycle.passed_sec < cycle.each_sec || cycle.weathers.is_empty() {
        return None;
    }
    cycle.passed_sec = 0.0;
    cycle.current = (cycle.current + 1) % cycle.weathers.len() as u32;
    Some(cycle.weathers[cycle.current as usize].clone())
}

/// Takes the whole world because it reads a prefab.
fn change_weather(world: &mut World) {
    let delta_sec = (world.resource::<FixedTime>()).map_or(0.0, |time| time.delta_sec);
    let Some((entity, _)) = world.query::<(EntityId, &WeatherCycle)>().first() else {
        return;
    };
    let cycle = world.get_mut::<WeatherCycle>(entity);
    let Some(prefab) = cycle.and_then(|cycle| next_weather(cycle, delta_sec)) else {
        return;
    };
    match world.read_prefab_root::<Weather>(&prefab) {
        Ok(weather) => {
            world.insert(entity, weather);
        }
        Err(problem) => log::error!("{problem}"),
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<WeatherCycle>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .add(SystemStage::Gameplay, change_weather)
        .before(weather::update::update);
}
