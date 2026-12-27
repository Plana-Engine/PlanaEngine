//! What characters without a player see and hear, the states they go through, and where they can walk.

pub mod behavior;
mod behavior_file;
pub mod navigation;
pub mod perception;

use std::rc::Rc;

use plana_platform::files::Files;
use plana_world::scheduler::Scheduler;
use plana_world::system::SystemStage::Gameplay;
use plana_world::world::World;
use plana_world::write_key;

use behavior::{AiController, Behavior, BehaviorEventRequest, BehaviorRuntime, BehaviorService};
use perception::{NoiseRequest, Perceivable, Perception, PerceptionRuntime};

write_key! {
    /// For this module alone.
    pub AiKey;
}
const AI_WRITE: AiKey = AiKey(());

/// Adds the components, requests, service and systems. Behavior files are read from `files`.
pub fn add_ai(world: &mut World, systems: &mut Scheduler, files: Rc<dyn Files>) {
    world.register::<Perception>();
    world.register::<Perceivable>();
    world.register::<PerceptionRuntime>();
    world.register::<AiController>();
    world.register::<Behavior>();
    world.register::<BehaviorRuntime>();
    world.register_request::<NoiseRequest>();
    world.register_request::<BehaviorEventRequest>();
    world.set_service(BehaviorService::new(files));
    systems.add_with(&AI_WRITE, Gameplay, perception::perceive);
    systems.add_with(&AI_WRITE, Gameplay, behavior::run_behaviors);
}
