//! Everything that a game may use, as one shared library: the running program and each build of the game share its one
//! copy of the code and the statics. It holds no feature code: names and types come from the crates themselves.

extern crate plana_ai as _;
extern crate plana_anim as _;
extern crate plana_asset as _;
extern crate plana_core as _;
extern crate plana_particles as _;
extern crate plana_physics as _;
extern crate plana_platform as _;
extern crate plana_ui as _;
extern crate plana_water as _;
extern crate plana_world as _;

pub use plana_gameplay::game::Game;

/// The symbol that `game_library!` makes.
pub const CREATE_GAME: &str = "plana_create_game";
/// What is behind it.
pub type CreateGame = extern "Rust" fn() -> Box<dyn Game>;

/// Which build of the engine this is. Empty in a checkout, where cargo builds the game with the engine.
pub const ENGINE_BUILD: &str = match option_env!("PLANA_ENGINE_BUILD") {
    Some(build) => build,
    None => "",
};
/// Stands before the build in the file of a game library, where it is read without loading the library.
pub const BUILD_MARK: &str = "plana engine build: ";
const MARK_SIZE: usize = 96;

/// The mark and the build, with zeros behind them.
pub const fn build_mark() -> [u8; MARK_SIZE] {
    let (mark, build) = (BUILD_MARK.as_bytes(), ENGINE_BUILD.as_bytes());
    assert!(mark.len() + build.len() < MARK_SIZE);
    let mut bytes = [0; MARK_SIZE];
    let mut place = 0;
    while place < mark.len() + build.len() {
        bytes[place] = if place < mark.len() {
            mark[place]
        } else {
            build[place - mark.len()]
        };
        place += 1;
    }
    bytes
}

/// Makes the crate of a game one that a running engine can load: `game_library!(HorrorSample);`
#[macro_export]
macro_rules! game_library {
    ($game:expr) => {
        #[unsafe(no_mangle)]
        #[allow(unsafe_code)]
        pub extern "Rust" fn plana_create_game() -> Box<dyn $crate::Game> {
            Box::new($game)
        }
        #[unsafe(no_mangle)]
        #[allow(unsafe_code)]
        pub static PLANA_ENGINE_BUILD: [u8; 96] = const { $crate::build_mark() };
    };
}
