//! How a run through the game went. It outlives the scenes, so that the last one can tell it.

use plana_gameplay::game::{GameSystems, GameTypes};
use plana_world::query::Query;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Messages, Res, ResMut};
use plana_world::{Component, Reflect, Resource, ViewModel};

use crate::play::PlayState;
use crate::play::messages::ExitReachedMessage;

/// Showcase: a scene of the escape: the clock of the run goes on in it, or stands still once the player is out, where
/// the exit starts a new run
#[derive(Clone, Debug, Reflect, Component)]
pub struct EscapeClock {
    pub running: bool,
}

/// Showcase: how the run through the escape went; a catch takes it back to the checkpoint with everything else
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Keep)]
pub struct EscapeRun {
    pub play_sec: f64,
}

fn time_run(
    time: Res<FixedTime>,
    clocks: Query<&EscapeClock>,
    left: Messages<ExitReachedMessage>,
    mut run: ResMut<EscapeRun>,
) {
    let Some(clock) = clocks.first() else {
        return;
    };
    if !clock.running {
        if !left.is_empty() {
            *run = EscapeRun::default();
        }
        return;
    }
    run.play_sec += f64::from(time.delta_sec);
}

/// Showcase: how long the run through the escape takes
#[derive(Clone, Debug, PartialEq, Reflect, ViewModel)]
pub struct EscapeRunViewModel {
    /// Only in the scenes of the escape
    pub shown: bool,
    pub minutes: u32,
    pub seconds: u32,
}

fn view_escape_run(clocks: Query<&EscapeClock>, run: Res<EscapeRun>) -> EscapeRunViewModel {
    let played_sec = run.play_sec as u32;
    EscapeRunViewModel {
        shown: clocks.first().is_some(),
        minutes: played_sec / 60,
        seconds: played_sec % 60,
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<EscapeClock>();
    types.resource::<EscapeRun>();
    types.view_model(view_escape_run);
}

pub fn add_systems(systems: &mut GameSystems) {
    systems
        .during_state(PlayState::Playing)
        .add(SystemStage::Gameplay, time_run);
}
