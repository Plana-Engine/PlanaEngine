//! The components of the modules that are ported.

use std::rc::Rc;
use std::sync::Arc;

use first_person_sample::FirstPersonSample;
use horror_sample::HorrorSample;
use plana_asset::asset_manager::AssetManager;
use plana_gameplay::game::{Game, GameTypes};
use plana_physics::physics_world::PhysicsWorld;
use plana_platform::file_system::FileSystem;
use plana_platform::files::Files;
use plana_world::scheduler::Scheduler;
use plana_world::world::World;
use third_person_sample::ThirdPersonSample;

pub fn register(world: &mut World, files: &Rc<dyn Files>, module: &str) {
    let mut systems = Scheduler::default();
    // Components need no content, only services that load some do.
    let assets = Arc::new(AssetManager::new(Arc::new(FileSystem::default())));
    PhysicsWorld::new(None).add_to(world, &mut systems);
    plana_ai::navigation::add_navigation(world, &mut systems);
    plana_ai::add_ai(world, &mut systems, files.clone());
    plana_water::add_water(world, &mut systems, files.clone(), assets);
    plana_physics::landscape::register_landscape(world);
    plana_world::weather::register_types(world);
    plana_anim::register_types(world);
    plana_render_extract::register_types(world);
    plana_gameplay::register_types(world);
    let games: [&dyn Game; 3] = [&FirstPersonSample, &HorrorSample, &ThirdPersonSample];
    for game in games {
        if module == game.name() || module == "ported" {
            game.register_types(&mut GameTypes::new(world));
        }
    }
}
