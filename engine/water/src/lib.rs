//! Rivers, still water and the sea: surface, depth and flow at a place, buoyancy, what touches the surface.

pub mod components;
pub mod contacts;
mod files;
mod float_bodies;
mod move_seas;
pub mod sea_waves;
pub mod shore_waves;
pub mod spray;
pub mod water_at;

use std::rc::Rc;
use std::sync::Arc;

use plana_asset::asset_manager::AssetManager;
use plana_platform::files::Files;
use plana_world::scheduler::Scheduler;
use plana_world::system::SystemStage::{Animation, Input, PrePhysics};
use plana_world::system::WhilePaused;
use plana_world::world::World;
use plana_world::write_key;

use components::{
    River, RiverRuntime, Sea, SeaRuntime, SeaShore, SeaShoreRuntime, StillWater, WaterSplash,
    WaterSpray,
};
use contacts::{WaterContacts, record_contacts};
use files::{WaterFiles, load_flows};
use float_bodies::float_bodies;
use move_seas::move_seas;
use spray::{WaterSpraySources, raise_spray};

write_key! {
    /// For this module alone.
    pub WaterKey;
}
const WATER_WRITE: WaterKey = WaterKey(());

/// Adds the components, resources and systems. Baked flows and shores are read from `files`, by the cooked paths that
/// `assets` knows.
pub fn add_water(
    world: &mut World,
    systems: &mut Scheduler,
    files: Rc<dyn Files>,
    assets: Arc<AssetManager>,
) {
    world.register::<River>();
    world.register::<RiverRuntime>();
    world.register::<StillWater>();
    world.register::<Sea>();
    world.register::<SeaRuntime>();
    world.register::<SeaShore>();
    world.register::<SeaShoreRuntime>();
    world.register::<WaterSplash>();
    world.register::<WaterSpray>();
    world.set_service(WaterFiles::new(files, assets));
    world.set_resource(WaterContacts::default());
    world.set_resource(WaterSpraySources::default());
    systems
        .add_with(&WATER_WRITE, Input, load_flows)
        .in_pause(WhilePaused::RunsInAnyPause);
    systems
        .add_with(&WATER_WRITE, Input, move_seas)
        .after(load_flows)
        .in_pause(WhilePaused::RunsInAnyPause);
    systems.add(PrePhysics, float_bodies);
    systems.add_with(&WATER_WRITE, Animation, record_contacts);
    systems.add_with(&WATER_WRITE, Animation, raise_spray);
}
