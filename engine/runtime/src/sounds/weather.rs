//! Rain, wind and thunder of the scene's weather, muffled where the listener stands under a roof.

use std::f32::consts::TAU;

use plana_audio::{AudioEngine, SoundCategory, SpatialMix, StreamHandle};
use plana_core::asset_path::SoundPath;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{FloatExt, Quat, Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_physics::layers::DEFAULT_LAYER;
use plana_physics::queries::{Physics, PhysicsQueryFilter, Raycast};
use plana_world::Resource;
use plana_world::components::RuntimeKey;
use plana_world::query::Query;
use plana_world::time::FixedTime;
use plana_world::weather::WeatherRuntime;
use plana_world::world::params::{Res, ResMut, SrvMut};

use super::Audio;
use super::player::Surroundings;

const SPEED_OF_SOUND_MPS: f32 = 343.0;
const NEAR_THUNDER_M: f32 = 1600.0;
const LOUDEST_THUNDER_M: f32 = 600.0;
const SHELTER_CHANGE_SEC: f32 = 0.5;
const SHELTERED_GAIN: f32 = 0.3;
const SHELTERED_LOW_PASS_HZ: f32 = 900.0;
const OPEN_LOW_PASS_HZ: f32 = 20_000.0;
const SILENT_GAIN: f32 = 0.001;
const HIGHEST_ROOF_M: f64 = 60.0;
const FULL_RAIN_MM_PER_HOUR: f32 = 6.0;
const FULL_DOWNPOUR_MM_PER_HOUR: f32 = 40.0;
const FULL_WIND_MPS: f32 = 11.0;

const RAIN: &str = "engine://audio/weather/rain.wav";
const DOWNPOUR: &str = "engine://audio/weather/downpour.wav";
const WIND: &str = "engine://audio/weather/wind.wav";
const NEAR_THUNDER: &str = "engine://audio/weather/thunder_near.wav";
const FAR_THUNDER: &str = "engine://audio/weather/thunder_far.wav";

/// A sound that goes on while its gain is above 0.
#[derive(Default)]
struct Loop {
    gain: f32,
    stream: Option<StreamHandle>,
}

#[derive(Clone, Copy)]
pub struct Thunder {
    /// Until the sound has come from the lightning to the listener.
    wait_sec: f32,
    distance_m: f32,
    bearing_rad: f32,
}

/// Of the lightnings that were seen and not heard yet.
#[derive(Clone, Default, Resource)]
#[resource(key = RuntimeKey)]
pub struct ComingThunders(pub(super) Vec<Thunder>);

struct HeardThunder {
    thunder: Thunder,
    stream: StreamHandle,
}

pub struct WeatherSounds {
    rain: Loop,
    downpour: Loop,
    wind: Loop,
    thunders: Vec<HeardThunder>,
    listener_rotation: Quat,
    /// Share of the sky that is open above the listener.
    openness: f32,
    is_paused: bool,
}

impl Default for WeatherSounds {
    fn default() -> Self {
        Self {
            rain: Loop::default(),
            downpour: Loop::default(),
            wind: Loop::default(),
            thunders: Vec::new(),
            listener_rotation: Quat::IDENTITY,
            openness: 1.0,
            is_paused: false,
        }
    }
}

fn measure_openness(physics: &Physics, listener: WorldPosition) -> f32 {
    const SIDES: usize = 8;
    const SIDE_SLOPE: f32 = 0.8;
    let layers = physics.world().layer_mask([StringId::new(DEFAULT_LAYER)]);
    let is_open = |direction: Vec3| {
        let ray = Raycast {
            origin: listener,
            direction,
            max_distance_m: HIGHEST_ROOF_M,
            filter: PhysicsQueryFilter {
                layers,
                ..PhysicsQueryFilter::default()
            },
        };
        physics.raycast_closest(&ray).is_none()
    };
    let is_side_open = |side: &usize| {
        let (sin, cos) = (TAU * *side as f32 / SIDES as f32).sin_cos();
        is_open(Vec3::new(cos, SIDE_SLOPE, sin))
    };
    let open_sides = (0..SIDES).filter(is_side_open).count();
    // What is right above counts as much as all around.
    let above = if is_open(Vec3::Y) { 0.5 } else { 0.0 };
    above + 0.5 * open_sides as f32 / SIDES as f32
}

impl WeatherSounds {
    pub(super) fn release(&mut self) -> Vec<StreamHandle> {
        let streams = self.streams().collect();
        *self = Self {
            is_paused: self.is_paused,
            ..Self::default()
        };
        streams
    }

    fn streams(&self) -> impl Iterator<Item = StreamHandle> {
        let loops = [&self.rain, &self.downpour, &self.wind].map(|sound| sound.stream);
        let thunders = self.thunders.iter().map(|thunder| thunder.stream);
        loops.into_iter().flatten().chain(thunders)
    }

    pub(super) fn inspect(&self, coming_thunders: usize) -> Json {
        json_object! {
            "rain_gain": self.rain.gain,
            "downpour_gain": self.downpour.gain,
            "wind_gain": self.wind.gain,
            "thunders": coming_thunders + self.thunders.len(),
            "openness": self.openness,
        }
    }

    fn set_paused(&mut self, paused: bool, engine: &mut AudioEngine) {
        if std::mem::replace(&mut self.is_paused, paused) == paused {
            return;
        }
        for stream in self.streams() {
            if paused {
                engine.pause(stream);
            } else {
                engine.play(stream, 0);
            }
        }
    }

    fn hear_from(&mut self, scene: &Surroundings, is_heard: bool, delta_sec: f32) {
        let Some(listener) = scene.listener() else {
            return;
        };
        self.listener_rotation = listener.rotation;
        if is_heard {
            let step = delta_sec / SHELTER_CHANGE_SEC;
            let open = measure_openness(scene.physics(), listener.position);
            self.openness += (open - self.openness).clamp(-step, step);
        }
    }

    fn shelter(&self) -> Shelter {
        let opening = OPEN_LOW_PASS_HZ / SHELTERED_LOW_PASS_HZ;
        Shelter {
            gain: SHELTERED_GAIN.lerp(1.0, self.openness),
            low_pass_hz: SHELTERED_LOW_PASS_HZ * opening.powf(self.openness),
            is_paused: self.is_paused,
        }
    }

    fn start_thunders(&mut self, coming: &mut ComingThunders, delta_sec: f32, audio: &mut Audio) {
        for thunder in &mut coming.0 {
            thunder.wait_sec -= delta_sec;
        }
        let shelter = self.shelter();
        for thunder in coming.0.extract_if(.., |thunder| thunder.wait_sec <= 0.0) {
            let is_near = thunder.distance_m < NEAR_THUNDER_M;
            let sound = if is_near { NEAR_THUNDER } else { FAR_THUNDER };
            if let Some(stream) = shelter.open(sound, false, audio) {
                self.thunders.push(HeardThunder { thunder, stream });
            }
        }
    }

    fn update_thunders(&mut self, audio: &mut Audio) {
        let shelter = self.shelter();
        for &HeardThunder { thunder, stream } in &self.thunders {
            // The air swallows the high notes of a far thunder.
            let air_low_pass_hz = OPEN_LOW_PASS_HZ * (-thunder.distance_m / 1200.0).exp();
            let low_pass_hz = air_low_pass_hz.min(shelter.low_pass_hz);
            audio.engine.set_stream_low_pass(stream, low_pass_hz);
            let toward = Quat::from_axis_angle(Vec3::Y, thunder.bearing_rad) * Vec3::NEG_Z;
            let mix = SpatialMix {
                gain: (LOUDEST_THUNDER_M / thunder.distance_m).min(1.0) * shelter.gain,
                direction: self.listener_rotation.inverse() * toward,
            };
            audio.engine.set_stream_mix(stream, mix);
        }
        let has_ended = |heard: &mut HeardThunder| audio.engine.is_at_end(heard.stream);
        let ended: Vec<_> = self.thunders.extract_if(.., has_ended).collect();
        audio.close(ended.into_iter().map(|heard| heard.stream));
    }
}

/// How the weather is heard where the listener stands.
struct Shelter {
    gain: f32,
    low_pass_hz: f32,
    is_paused: bool,
}

impl Shelter {
    fn open(&self, sound: &str, looping: bool, audio: &mut Audio) -> Option<StreamHandle> {
        let stream = audio.open(&SoundPath::from_text(sound), SoundCategory::Ambience)?;
        audio.engine.set_stream_looping(stream, looping);
        if !self.is_paused {
            audio.engine.play(stream, 0);
        }
        Some(stream)
    }

    fn update(&self, sound: &mut Loop, path: &str, gain: f32, audio: &mut Audio) {
        sound.gain = gain;
        if gain < SILENT_GAIN {
            audio.close(sound.stream.take());
            return;
        }
        sound.stream = sound.stream.or_else(|| self.open(path, true, audio));
        if let Some(stream) = sound.stream {
            audio.engine.set_stream_low_pass(stream, self.low_pass_hz);
            let mix = SpatialMix::of_gain(gain * self.gain);
            audio.engine.set_stream_mix(stream, mix);
        }
    }
}

pub fn play_weather_sounds(
    mut sounds: SrvMut<WeatherSounds>,
    mut coming: ResMut<ComingThunders>,
    mut audio: SrvMut<Audio>,
    weathers: Query<&WeatherRuntime>,
    scene: Surroundings,
    time: Res<FixedTime>,
) {
    let Some(weather) = weathers.first() else {
        audio.close(sounds.release());
        coming.0.clear();
        return;
    };
    sounds.set_paused(time.is_paused_by_game(), &mut audio.engine);
    let rain_mm_per_hour = weather.now.rain_per_hour_mm * weather.spell_scale;
    let wind_mps = weather.now.wind_speed_mps * weather.gust_scale;
    let is_heard = rain_mm_per_hour > 0.0
        || wind_mps > 0.0
        || !coming.0.is_empty()
        || !sounds.thunders.is_empty();
    sounds.hear_from(&scene, is_heard, time.delta_sec);

    let pouring = rain_mm_per_hour.smoothstep(FULL_RAIN_MM_PER_HOUR, FULL_DOWNPOUR_MM_PER_HOUR);
    let raining = (rain_mm_per_hour / FULL_RAIN_MM_PER_HOUR).min(1.0).sqrt();
    let blowing = (wind_mps / FULL_WIND_MPS).min(1.2);
    let shelter = sounds.shelter();
    let rain_gain = raining * (1.0 - 0.5 * pouring);
    shelter.update(&mut sounds.rain, RAIN, rain_gain, &mut audio);
    shelter.update(&mut sounds.downpour, DOWNPOUR, pouring.sqrt(), &mut audio);
    shelter.update(&mut sounds.wind, WIND, blowing, &mut audio);

    if time.delta_sec > 0.0 && weather.lightning_age_sec == 0.0 {
        coming.0.push(Thunder {
            wait_sec: weather.lightning_distance_m / SPEED_OF_SOUND_MPS,
            distance_m: weather.lightning_distance_m,
            bearing_rad: weather.lightning_bearing_rad,
        });
    }
    sounds.start_thunders(&mut coming, time.delta_sec, &mut audio);
    sounds.update_thunders(&mut audio);
}
