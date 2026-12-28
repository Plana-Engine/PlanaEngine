//! What touches a water surface, for the waves the renderer draws, and the splashes of what drops in.

use std::collections::VecDeque;

use plana_core::math::{Vec3, WorldPosition};
use plana_physics::movers::{Movers, MovingBody};
use plana_world::Resource;
use plana_world::prefab::SpawnOptions;
use plana_world::query::Query;
use plana_world::time::FixedTime;
use plana_world::world::commands::Commands;
use plana_world::world::params::{Res, ResMut};

use crate::WaterKey;
use crate::components::WaterSplash;
use crate::water_at::{WaterInfo, Waters};

/// A dynamic body or a character that reaches through the surface, taken as an ellipsoid.
#[derive(Clone, Copy, Debug)]
pub struct WaterContact {
    pub center: WorldPosition,
    /// Through the water, since the tick before.
    pub moved_m: Vec3,
    pub water_velocity_mps: Vec3,
    pub surface_y: f64,
    pub half_width_m: f32,
    pub half_height_m: f32,
}

#[derive(Clone, Debug, Default)]
pub struct WaterStep {
    pub tick: u64,
    pub delta_sec: f32,
    pub contacts: Vec<WaterContact>,
}

/// What touched water in the ticks that a picture may still have to show.
#[derive(Clone, Debug, Default, Resource)]
#[resource(key = WaterKey)]
pub struct WaterContacts {
    /// One per tick, oldest first.
    pub recent_steps: VecDeque<WaterStep>,
}

impl WaterContacts {
    /// A picture may be the first in so many ticks, and still shows the waves of all of them.
    pub const MAX_STEPS: usize = 600;
}

/// Takes the body as an ellipsoid.
trait InWater {
    fn reaches_through(&self, water: &WaterInfo) -> bool;
    fn drops_in(&self, water: &WaterInfo, splash: &WaterSplash, delta_sec: f32) -> bool;
}

impl InWater for MovingBody {
    fn reaches_through(&self, water: &WaterInfo) -> bool {
        let half_height_m = f64::from(self.half_height_m);
        self.center.y - half_height_m < water.surface.y
            && self.center.y + half_height_m > water.surface.y - f64::from(self.half_width_m)
    }

    /// Whether it was above the water a tick ago and drops fast enough.
    fn drops_in(&self, water: &WaterInfo, splash: &WaterSplash, delta_sec: f32) -> bool {
        let bottom_y = self.center.y - f64::from(self.half_height_m);
        let bottom_before_y = bottom_y - f64::from(self.velocity_mps.y * delta_sec);
        self.is_main_part()
            && bottom_before_y >= water.surface.y
            && -self.velocity_mps.y >= splash.min_drop_speed_mps
    }
}

pub(crate) fn record_contacts(
    time: Res<FixedTime>,
    waters: Waters,
    movers: Movers,
    splashes: Query<&WaterSplash>,
    mut recorded: ResMut<WaterContacts>,
    commands: Commands,
) {
    // What drifts with the water leaves it smooth.
    const STILL_M: f32 = 0.0002;
    let mut contacts = Vec::new();
    for body in movers.find() {
        let Some(water) = waters.find(body.center) else {
            continue;
        };
        if !body.reaches_through(&water) {
            continue;
        }
        if let Some(splash) = splashes.get(water.water)
            && let Some(prefab) = &splash.prefab
            && body.drops_in(&water, splash, time.delta_sec)
        {
            commands.spawn_prefab(prefab, SpawnOptions::at(water.surface));
        }
        let moved_m = (body.velocity_mps - water.velocity_mps) * time.delta_sec;
        if moved_m.length() >= STILL_M {
            contacts.push(WaterContact {
                center: body.center,
                moved_m,
                water_velocity_mps: water.velocity_mps,
                surface_y: water.surface.y,
                half_width_m: body.half_width_m,
                half_height_m: body.half_height_m,
            });
        }
    }
    let steps = &mut recorded.recent_steps;
    if steps.len() == WaterContacts::MAX_STEPS {
        steps.pop_front();
    }
    steps.push_back(WaterStep {
        tick: time.tick,
        delta_sec: time.delta_sec,
        contacts,
    });
}
