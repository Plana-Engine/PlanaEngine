//! Lets a game have its rules in Luau: `content/scripts/*.luau` of the game define components, resources and systems, as
//! the Rust code of a game does, and use the same scheduler, saves, rewind and replays.
//!
//! A script holds no state between ticks: what it reads and writes are components and resources of the world.

mod definitions;
mod engine_types;
mod game;
mod handles;
mod running;
mod systems;
mod type_file;
mod values;

pub use definitions::TypeRef;
pub use engine_types::EngineTypes;
pub use game::{LuauGame, SCRIPT_SUFFIX, first_lines, scripts_folder};
pub use handles::{field_index, running};
pub use type_file::write_type_file;
pub use values::{entity_of, fields_from_lua, fields_to_lua, position_of, script_error};
