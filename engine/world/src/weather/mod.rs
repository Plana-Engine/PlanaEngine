//! The weather of a scene: clouds, wind, rain, snow and what they leave on the ground.

mod components;
pub mod update;

pub use components::{Weather, WeatherRuntime, WeatherTuning, lightning_brightness};

use crate::scheduler::Scheduler;
use crate::system::{SystemStage, WhilePaused};
use crate::world::{TuningOwner, World};

crate::write_key! {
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
