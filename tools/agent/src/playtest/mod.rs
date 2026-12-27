//! Plays a `.playtest.json` scenario through the commands that agents have.

mod player_view;
mod run;
mod scenario;

pub use run::play;
pub use scenario::{PLAYTEST_SUFFIX, Scenario};
