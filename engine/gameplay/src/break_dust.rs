//! Dust and crumbs where something breaks.

use std::f32::consts::FRAC_PI_2;

use plana_core::math::Quat;
use plana_physics::breakable::BrokenMessage;
use plana_world::prefab::SpawnOptions;
use plana_world::scheduler::Scheduler;
use plana_world::system::SystemStage;
use plana_world::world::Commands;
use plana_world::world::params::Messages;

/// So many clouds hide the loose pieces of one hit; more only cost.
const MOST_CLOUDS: usize = 6;

fn raise_dust(broken: Messages<BrokenMessage>, commands: Commands) {
    for broken in broken.iter() {
        // Effects go forward, and this one is to go up.
        let up = Quat::from_rotation_x(FRAC_PI_2);
        let every = broken.positions.len().div_ceil(MOST_CLOUDS).max(1);
        for &position in broken.positions.iter().step_by(every) {
            commands.spawn_prefab(&broken.dust, SpawnOptions::at(position).with_rotation(up));
        }
    }
}

pub(crate) fn add_break_dust_systems(systems: &mut Scheduler) {
    systems.add(SystemStage::PostPhysics, raise_dust);
}
