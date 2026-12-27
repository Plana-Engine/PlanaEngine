//! The weather of a scene: clouds, wind, rain, snow and what they leave on the ground.

mod components;
mod update;

pub use components::{Weather, WeatherRuntime, WeatherTuning, lightning_brightness};

use plana_world::scheduler::Scheduler;
use plana_world::system::{SystemStage, WhilePaused};
use plana_world::world::{TuningOwner, World};

plana_world::write_key! {
    pub WeatherKey;
}

pub fn register_types(world: &mut World) {
    world.register::<Weather>();
    world.register::<WeatherRuntime>();
    world.register_tuning::<WeatherTuning>(TuningOwner::Game);
}

pub fn add_systems(systems: &mut Scheduler) {
    systems
        .add_with(&WeatherKey(()), SystemStage::Gameplay, update::update)
        .named("weather.update")
        .in_pause(WhilePaused::RunsInAnyPause);
}
