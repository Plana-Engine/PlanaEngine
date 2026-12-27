//! Everything a game may use, as one dynamic library: the running program and each version of the game share its one
//! copy of the code and the statics.

#[allow(unsafe_code)]
pub mod game_library;
pub mod interaction;
pub mod session;

#[cfg(feature = "game_side")]
mod game_side {
    extern crate glam as _;
    extern crate rapier3d as _;
    extern crate rayon as _;
    extern crate rerecast as _;
}
#[cfg(feature = "everything")]
mod everything {
    extern crate harfrust as _;
    extern crate image as _;
    extern crate skrifa as _;
    extern crate symphonia as _;
    extern crate taffy as _;
    extern crate wgpu as _;
}

use plana_core::json::Json;
use plana_world::scheduler::Scheduler;
use plana_world::world::World;

pub trait GameModule {
    fn register(&self, world: &mut World);
    fn add_systems(&self, systems: &mut Scheduler);
    fn scene(&self) -> Json;
}

/// The one function that a game library has for the engine.
#[macro_export]
macro_rules! game_module {
    ($module:expr) => {
        #[unsafe(no_mangle)]
        #[allow(unsafe_code)]
        pub extern "Rust" fn plana_create_game_module() -> Box<dyn $crate::GameModule> {
            Box::new($module)
        }
    };
}
