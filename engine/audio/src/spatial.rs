use plana_core::math::Vec3;

pub(crate) const MIN_ATTENUATION_DISTANCE_M: f32 = 0.01;

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct SpatialAttenuation {
    pub min_distance_m: f32,
    pub max_distance_m: f32,
}

impl Default for SpatialAttenuation {
    fn default() -> Self {
        Self {
            min_distance_m: 1.0,
            max_distance_m: 30.0,
        }
    }
}

#[derive(Clone, Copy, Debug, PartialEq)]
pub struct SpatialMix {
    pub gain: f32,
    /// A unit vector in the listener's axes, or zero for a sound heard from no direction.
    pub direction: Vec3,
}

impl Default for SpatialMix {
    fn default() -> Self {
        Self::of_gain(1.0)
    }
}

impl SpatialMix {
    pub fn of_gain(gain: f32) -> Self {
        Self {
            gain,
            direction: Vec3::ZERO,
        }
    }

    /// `listener_relative` is where the sound is, in the listener's axes.
    pub fn at(listener_relative: Vec3, attenuation: &SpatialAttenuation) -> Self {
        let distance_m = listener_relative.length();
        let min_distance_m = attenuation.min_distance_m.max(MIN_ATTENUATION_DISTANCE_M);
        let max_distance_m = attenuation.max_distance_m.max(min_distance_m);
        let gain = if distance_m >= max_distance_m {
            0.0
        } else if distance_m > min_distance_m {
            let fade = (max_distance_m - distance_m) / (max_distance_m - min_distance_m);
            min_distance_m / distance_m * fade
        } else {
            1.0
        };
        let direction = if distance_m > 0.0 {
            listener_relative / distance_m
        } else {
            Vec3::ZERO
        };
        Self { gain, direction }
    }
}

pub fn decibels_to_gain(volume_db: f32) -> f32 {
    10.0_f32.powf(volume_db / 20.0)
}
