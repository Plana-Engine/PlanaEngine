use std::f32::consts::TAU;

use crate::components::Environment;
use crate::entity::EntityId;
use crate::query::Query;
use crate::time::FixedTime;
use crate::world::Entities;
use crate::world::params::{Res, TickRandom};
use plana_core::math::{FloatExt, Vec3};
use plana_core::random::RandomStream;

use super::{Weather, WeatherRuntime, WeatherTuning};

/// The air is never still at the height of the clouds.
const CALM_CLOUD_SPEED_MPS: f32 = 10.0;
const RAIN_FALL_SPEED_MPS: f32 = 8.0;
const SNOW_FALL_SPEED_MPS: f32 = 1.2;
const SETTLED_PUDDLE_FILL: f32 = 0.8;
const NEAREST_LIGHTNING_M: f32 = 700.0;
const FARTHEST_LIGHTNING_M: f32 = 3500.0;

pub fn update(
    entities: &Entities,
    time: Res<FixedTime>,
    tuning: Res<WeatherTuning>,
    random: TickRandom,
    skies: Query<&Environment>,
    mut weathers: Query<(EntityId, &Weather, &mut WeatherRuntime)>,
) {
    let calm = Environment::default();
    let environment = skies.first().unwrap_or(&calm);
    let wind_direction = environment.wind_direction();
    let delta_sec = time.delta_sec;
    for (entity, wanted, weather) in &mut weathers {
        let share_of_left = weather.follow(wanted, &time);
        weather.now = approach(&weather.now, wanted, share_of_left);

        weather.age_sec += f64::from(delta_sec);
        weather.change_strength(environment.wind_gust_strength.clamp(0.0, 1.0));
        weather.blow(wind_direction);
        if delta_sec > 0.0 {
            weather.travel(delta_sec);
            weather.change_ground(&tuning, share_of_left, delta_sec);
            let id = entities.expect_uuid(entity);
            weather.change_lightning(random.stream(id, 0), delta_sec);
        }
    }
}

/// Wanders between -1 and 1, from 0 at the start, and turns about once in `period_sec`.
fn wander(age_sec: f64, period_sec: f64, seed: u64) -> f32 {
    let turns = age_sec / period_sec;
    let turn = turns.floor();
    let at = |index: u64| match index {
        0 => 0.0,
        _ => RandomStream::from_keys(&[seed, index]).next_f32_in(-1.0, 1.0),
    };
    let index = turn as u64;
    let share = ((turns - turn) as f32).smoothstep(0.0, 1.0);
    at(index).lerp(at(index + 1), share)
}

/// Rain washes away its share of the snow, so sleet leaves slush.
fn lasting_snow_cover(weather: &Weather) -> f32 {
    let snow = weather.snow_per_hour_mm;
    if snow > 0.0 {
        snow / (snow + weather.rain_per_hour_mm)
    } else {
        0.0
    }
}

/// Every value of `wanted`, and those that blend this share of the way from `now`.
fn approach(now: &Weather, wanted: &Weather, share: f32) -> Weather {
    macro_rules! blended {
        ($($field:ident),*) => {
            Weather { $($field: now.$field.lerp(wanted.$field, share),)* ..wanted.clone() }
        };
    }
    blended!(
        cloud_cover_ratio,
        cloud_transmittance_ratio,
        cloud_color,
        rain_per_hour_mm,
        snow_per_hour_mm,
        fog_density_per_m,
        dust_density_per_m,
        wind_speed_mps,
        lightnings_per_sec,
        snow_depth_m
    )
}

fn asks_for_another(following: &Weather, wanted: &Weather) -> bool {
    *following
        != Weather {
            change_sec: following.change_sec,
            ..wanted.clone()
        }
}

/// Wraps to half of `period_m` on both sides of 0, so that a start at 0 does not wrap in its first tick.
fn wrapped(travel_m: Vec3, period_m: f32) -> Vec3 {
    let wrap = |value: f32| value - period_m * (value / period_m + 0.5).floor();
    Vec3::new(wrap(travel_m.x), wrap(travel_m.y), wrap(travel_m.z))
}

impl WeatherRuntime {
    /// Takes over what the scene asks for. Gives the share of the way that a change still has to go which this tick
    /// covers.
    fn follow(&mut self, wanted: &Weather, time: &FixedTime) -> f32 {
        let changes = asks_for_another(&self.following, wanted);
        if !self.started || (changes && time.is_paused_by_tools()) {
            self.settle(wanted);
            self.started = true;
        } else if changes {
            self.change_left_sec = wanted.change_sec;
        }
        self.following = wanted.clone();
        let share_of_left = if self.change_left_sec > time.delta_sec {
            time.delta_sec / self.change_left_sec
        } else {
            1.0
        };
        self.change_left_sec = (self.change_left_sec - time.delta_sec).max(0.0);
        share_of_left
    }

    /// The state long after a weather began: how a scene starts, and what the paused Editor shows.
    fn settle(&mut self, wanted: &Weather) {
        let rains = wanted.rain_per_hour_mm > 0.0;
        let (wetness, fill) = if rains {
            (1.0, SETTLED_PUDDLE_FILL)
        } else {
            (0.0, 0.0)
        };
        self.change_left_sec = 0.0;
        self.ground_wetness_ratio = wanted.ground_wetness_ratio.unwrap_or(wetness);
        self.puddle_fill_ratio = wanted.puddle_fill_ratio.unwrap_or(fill);
        self.snow_cover_ratio = wanted
            .snow_cover_ratio
            .unwrap_or_else(|| lasting_snow_cover(wanted));
    }

    /// Measured winds swing by about a quarter around their mean, in gusts of a few seconds on slower swells, and rise
    /// more than they drop. Rain comes in spells of about a minute, heavier in the gusts that carry it down.
    fn change_strength(&mut self, gust_strength: f32) {
        let wander = |period_sec, seed| wander(self.age_sec, period_sec, seed);
        let gust = 0.3 * wander(2.7, 51) + 0.45 * wander(8.0, 52) + 0.4 * wander(29.0, 53);
        let spell = 0.6 * wander(43.0, 54) + 0.3 * wander(13.0, 55);
        self.gust_scale = (gust_strength * gust).exp();
        self.spell_scale = (0.6 * (spell + 0.4 * gust)).exp();
    }

    fn blow(&mut self, wind_direction: Vec3) {
        let wind = wind_direction * (self.now.wind_speed_mps * self.gust_scale);
        self.wind_velocity_mps = wind;
        self.rain_velocity_mps = wind - Vec3::Y * RAIN_FALL_SPEED_MPS;
        self.snow_velocity_mps = wind - Vec3::Y * SNOW_FALL_SPEED_MPS;
        self.cloud_velocity_mps = wind + wind_direction * CALM_CLOUD_SPEED_MPS;
    }

    fn travel(&mut self, delta_sec: f32) {
        let on = |travel_m: Vec3, velocity_mps: Vec3, period_m| {
            wrapped(travel_m + velocity_mps * delta_sec, period_m)
        };
        let period_m = Self::TRAVEL_PERIOD_M;
        self.rain_travel_m = on(self.rain_travel_m, self.rain_velocity_mps, period_m);
        self.snow_travel_m = on(self.snow_travel_m, self.snow_velocity_mps, period_m);
        self.air_travel_m = on(self.air_travel_m, self.wind_velocity_mps, period_m);
        let period_m = Self::CLOUD_TRAVEL_PERIOD_M;
        self.cloud_travel_m = on(self.cloud_travel_m, self.cloud_velocity_mps, period_m);
    }

    fn change_ground(&mut self, tuning: &WeatherTuning, share_of_left: f32, delta_sec: f32) {
        let rains = self.now.rain_per_hour_mm > 0.1;
        let snows = self.now.snow_per_hour_mm > 0.1;
        let melts = !snows && self.snow_cover_ratio > 0.0;
        let change = |value: &mut f32, set: Option<f32>, target, rate_per_sec: f32| {
            *value = match set {
                Some(set) => (*value).lerp(set, share_of_left),
                None => (*value).move_towards(target, delta_sec * rate_per_sec),
            };
        };

        let (target, rate) = if rains || melts {
            (1.0, 1.0 / tuning.ground_wet_sec)
        } else {
            (0.0, 1.0 / tuning.ground_dry_sec)
        };
        let set = self.following.ground_wetness_ratio;
        change(&mut self.ground_wetness_ratio, set, target, rate);

        let (target, rate) = if rains {
            (1.0, 1.0 / tuning.puddle_fill_sec)
        } else {
            (0.0, 1.0 / tuning.puddle_dry_sec)
        };
        let set = self.following.puddle_fill_ratio;
        change(&mut self.puddle_fill_ratio, set, target, rate);

        let rate = if snows {
            1.0 / tuning.snow_cover_sec
        } else {
            (if rains { 2.0 } else { 1.0 }) / tuning.snow_melt_sec
        };
        let target = lasting_snow_cover(&self.now);
        let set = self.following.snow_cover_ratio;
        change(&mut self.snow_cover_ratio, set, target, rate);
        if snows {
            let filled_m = self.now.snow_depth_m / tuning.snow_mark_fill_sec;
            self.fallen_snow_m += filled_m * delta_sec;
        }
    }

    fn change_lightning(&mut self, mut random: RandomStream, delta_sec: f32) {
        self.lightning_age_sec = (self.lightning_age_sec + delta_sec).min(1.0e6);
        if random.next_f32() >= self.now.lightnings_per_sec * delta_sec {
            return;
        }
        self.lightning_age_sec = 0.0;
        self.lightning_bearing_rad = random.next_f32_in(0.0, TAU);
        self.lightning_distance_m = random.next_f32_in(NEAREST_LIGHTNING_M, FARTHEST_LIGHTNING_M);
        self.lightning_seed = (random.next_u64() >> 40) as u32;
    }
}
