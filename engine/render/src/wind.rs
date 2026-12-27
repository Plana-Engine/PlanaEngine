//! How far the gusts of the wind have moved over the world.

use plana_core::math::Vec2;

use crate::globals::within_pattern;
use crate::gpu_types::GpuSceneGlobals;
use crate::settings::Wind;

/// Added up from frame to frame, so that a change of the wind does not move the gusts that are under way.
#[derive(Clone, Copy, Default)]
struct Gusts {
    travel_m: Vec2,
    time_sec: f32,
}

#[derive(Default)]
pub struct BlowingWind {
    now: Gusts,
    before: Gusts,
}

impl BlowingWind {
    /// Without a last frame plants stand still.
    pub fn blow(&mut self, wind: &Wind, has_last_frame: bool) {
        let last = self.now;
        let carry = |travel_m: f32, velocity_mps: f32| {
            let step_m = velocity_mps * (wind.time_sec - last.time_sec);
            within_pattern(f64::from(travel_m + step_m))
        };
        self.now = Gusts {
            travel_m: Vec2::new(
                carry(last.travel_m.x, wind.velocity_mps.x),
                carry(last.travel_m.y, wind.velocity_mps.y),
            ),
            time_sec: wind.time_sec,
        };
        self.before = if has_last_frame { last } else { self.now };
    }

    pub fn fill(&self, wind: &Wind, globals: &mut GpuSceneGlobals) {
        let Self { now, before } = self;
        globals.wind_velocity_mps = wind.velocity_mps.to_array();
        globals.wind_gust_strength = wind.gustiness;
        globals.wind_sec = [now.time_sec, before.time_sec];
        globals.wind_travel_m = [
            now.travel_m.x,
            now.travel_m.y,
            before.travel_m.x,
            before.travel_m.y,
        ];
    }
}
