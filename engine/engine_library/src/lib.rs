//! Everything that a game may use, as one shared library: the running program and each build of the game share its one
//! copy of the code and the statics. Names and types come from the crates themselves.

extern crate plana_ai as _;
extern crate plana_anim as _;
extern crate plana_asset as _;
extern crate plana_landscape as _;
extern crate plana_navigation as _;
extern crate plana_particles as _;
extern crate plana_physics as _;
extern crate plana_platform as _;
extern crate plana_ui as _;
extern crate plana_water as _;
extern crate plana_weather as _;
extern crate plana_world as _;

pub use plana_gameplay::game::Game;

/// The symbol that `game_library!` makes.
pub const CREATE_GAME: &str = "plana_create_game";
/// What is behind it.
pub type CreateGame = extern "Rust" fn() -> Box<dyn Game>;

/// Makes the crate of a game one that a running engine can load: `game_library!(HorrorSample);`
#[macro_export]
macro_rules! game_library {
    ($game:expr) => {
        #[unsafe(no_mangle)]
        #[allow(unsafe_code)]
        pub extern "Rust" fn plana_create_game() -> Box<dyn $crate::Game> {
            Box::new($game)
        }
    };
}
