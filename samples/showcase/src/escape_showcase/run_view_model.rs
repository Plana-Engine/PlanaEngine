//! What a screen shows of a run through the game. The rules are in `run`.

use plana_gameplay::game::GameTypes;
use plana_world::query::Query;
use plana_world::world::params::Res;
use plana_world::{Reflect, ViewModel};

use crate::escape_showcase::run::{EscapeClock, EscapeRun};

/// Showcase: how long the run through the escape takes
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct EscapeRunViewModel {
    /// Only in the scenes of the escape
    pub shown: bool,
    pub minutes: u32,
    pub seconds: u32,
}

fn escape_run_view_model(clocks: Query<&EscapeClock>, run: Res<EscapeRun>) -> EscapeRunViewModel {
    let played_sec = run.play_sec as u32;
    EscapeRunViewModel {
        shown: clocks.first().is_some(),
        minutes: played_sec / 60,
        seconds: played_sec % 60,
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.view_model(escape_run_view_model);
}
