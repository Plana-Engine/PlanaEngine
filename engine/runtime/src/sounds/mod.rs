//! Plays the sounds that the game asks for, those of places, and those of the weather.

mod player;
mod weather;

use std::collections::BTreeMap;
use std::sync::Arc;

use log::warn;
use plana_asset::asset_manager::AssetManager;
use plana_audio::{
    AudioEngine, DEFAULT_HEADPHONE_FILTERS, HeadphoneFilters, Sound, SoundCategory, StreamHandle,
    target_buffered_frames,
};
use plana_core::asset_path::SoundPath;
use plana_core::error::Result;
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Vec3, WorldPosition};
use plana_platform::file_system::FileSystem;
use plana_world::audio_clock::AudioClock;
use plana_world::components::{GlobalTransform, RUNTIME_WRITE, RuntimeKey};
use plana_world::player_settings::{HeadphoneSound, SoundSettings};
use plana_world::scheduler::Scheduler;
use plana_world::system::{SystemStage, WhilePaused};
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, ResMut, SrvMut};
use plana_world::world::{Service, World};

pub use self::player::SoundPlayer;
use self::player::{SoundRandomState, play_footsteps, play_sounds};
pub use self::weather::WeatherSounds;
use self::weather::play_weather_sounds;
use crate::sequences::SequenceService;

/// The mixer, and the sound files that were read for it.
pub struct Audio {
    pub engine: AudioEngine,
    /// By the path of the cooked file, so one that is cooked again is read again. `None` did not load.
    sounds: BTreeMap<String, Option<Arc<Sound>>>,
    files: Arc<FileSystem>,
    assets: Arc<AssetManager>,
}

macro_rules! outside_simulation {
    ($type:ty, $name:literal) => {
        impl Service for $type {
            const SERVICE_NAME: &'static str = $name;
            type Key = RuntimeKey;
            type Saved = ();
            fn capture(&self) -> Result<()> {
                Ok(())
            }
            fn restore(&mut self, (): &()) -> Result<()> {
                Ok(())
            }
        }
    };
}
outside_simulation!(Audio, "Audio");
outside_simulation!(SoundPlayer, "SoundPlayer");
outside_simulation!(WeatherSounds, "WeatherSounds");

impl Audio {
    fn new(files: Arc<FileSystem>, assets: Arc<AssetManager>) -> Self {
        let filters = files
            .read(DEFAULT_HEADPHONE_FILTERS)
            .and_then(|bytes| HeadphoneFilters::parse(&bytes))
            .inspect_err(|error| warn!("Headphone sound is not available: {}", error.message));
        Self {
            engine: AudioEngine::new(filters.ok()),
            sounds: BTreeMap::new(),
            files,
            assets,
        }
    }

    /// A new stream that does not play yet. `None` when the sound does not load, which is logged once.
    pub fn open(&mut self, path: &SoundPath, category: SoundCategory) -> Option<StreamHandle> {
        let cooked = self.assets.cooked_path(path.as_str());
        let key = cooked.clone().unwrap_or_else(|| path.as_str().to_owned());
        if !self.sounds.contains_key(&key) {
            let sound = self
                .read(path, cooked)
                .inspect_err(|error| warn!("Sound '{path}' did not load: {}", error.message));
            self.sounds.insert(key.clone(), sound.ok().map(Arc::new));
        }
        let sound = self.sounds.get_mut(&key)?;
        self.engine
            .open_stream(sound.as_ref()?, category, path.as_str())
            .inspect_err(|error| {
                warn!("Sound '{path}' does not play: {}", error.message);
                *sound = None;
            })
            .ok()
    }

    fn read(&self, path: &SoundPath, cooked: Option<String>) -> Result<Sound> {
        let file = cooked.as_deref().unwrap_or(path.as_str());
        Sound::parse(self.files.read(file)?)
    }

    pub(crate) fn close(&mut self, streams: impl IntoIterator<Item = StreamHandle>) {
        for stream in streams {
            self.engine.close_stream(stream);
        }
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub(crate) enum Release {
    /// Sounds without a place, such as music, play on in the next scene.
    SoundsOfScene,
    AllSounds,
}

/// Ends what plays, and forgets the files.
pub(crate) fn release_sounds(world: &mut World, release: Release) {
    let voices = world
        .service_mut::<SoundPlayer>()
        .map(|player| player.release(release));
    let weather = world
        .service_mut::<WeatherSounds>()
        .map(WeatherSounds::release);
    let sequences = world
        .service_mut::<SequenceService>()
        .map(SequenceService::release);
    if let Some(audio) = world.service_mut::<Audio>() {
        let streams = voices.into_iter().chain(weather).chain(sequences);
        audio.close(streams.flatten());
        audio.sounds.clear();
    }
}

pub fn inspect_sounds(world: &World) -> Json {
    let audio = world.service::<Audio>();
    let mut state = audio.map_or_else(Json::object, |audio| audio.engine.inspect());
    if let Some(player) = world.service::<SoundPlayer>() {
        state.set("SoundVoices", player.inspect());
    }
    if let Some(weather) = world.service::<WeatherSounds>() {
        state.set("Weather", weather.inspect());
    }
    if let Some(clock) = world.resource::<AudioClock>() {
        let clock = json_object! {
            "Frames": clock.frames,
            "SampleRate": clock.sample_rate_hz,
            "Seconds": clock.time_sec(),
        };
        state.set("Clock", clock);
    }
    state
}

/// From the listener's eyes: X is right, -Z ahead.
fn seen_from(listener: &GlobalTransform, position: WorldPosition) -> Vec3 {
    listener.rotation.inverse() * position.offset_from(listener.position).as_vec3()
}

/// Loudness is heard closer to the square of a slider's position, so half way sounds about half as loud.
fn volume_to_gain(volume: f32) -> f32 {
    volume * volume
}

fn apply_settings(settings: &SoundSettings, engine: &mut AudioEngine) {
    engine.set_master_gain(volume_to_gain(settings.master_volume));
    for (category, volume) in [
        (SoundCategory::Effects, settings.effects_volume),
        (SoundCategory::Music, settings.music_volume),
        (SoundCategory::Ambience, settings.ambience_volume),
        (SoundCategory::Ui, settings.ui_volume),
    ] {
        engine.set_category_gain(category, volume_to_gain(volume));
    }
    engine.set_headphones(match settings.headphones {
        HeadphoneSound::Automatic => engine.plays_on_headphones(),
        HeadphoneSound::On => true,
        HeadphoneSound::Off => false,
    });
}

/// Mixes the sound of this tick.
pub(crate) fn mix_sounds(
    mut audio: SrvMut<Audio>,
    mut clock: ResMut<AudioClock>,
    settings: Res<SoundSettings>,
    time: Res<FixedTime>,
) {
    const MOST_AT_ONCE: u64 = 1 << 16;
    let engine = &mut audio.engine;
    apply_settings(&settings, engine);
    if time.real_time {
        engine.resume_output(target_buffered_frames(time.step_sec));
    } else {
        engine.suspend_output();
    }
    let mut frames = clock.take_tick_frames(time.step_sec * time.speed);
    if !time.is_paused_by_game() {
        clock.frames += frames;
    }
    while frames > 0 {
        let mixed = frames.min(MOST_AT_ONCE);
        engine.mix(mixed as u32);
        frames -= mixed;
    }
}

pub(crate) fn add_sounds(
    world: &mut World,
    systems: &mut Scheduler,
    files: Arc<FileSystem>,
    assets: Arc<AssetManager>,
) {
    world.set_resource(SoundRandomState::default());
    world.set_service(SoundPlayer::new(files.clone()));
    world.set_service(WeatherSounds::default());
    world.set_service(Audio::new(files, assets));
    systems
        .add_with(&RUNTIME_WRITE, SystemStage::Input, mix_sounds)
        .in_pause(WhilePaused::RunsInAnyPause);
    systems.add_with(&RUNTIME_WRITE, SystemStage::Animation, play_footsteps);
    systems
        .add_with(&RUNTIME_WRITE, SystemStage::Animation, play_sounds)
        .in_pause(WhilePaused::RunsInAnyPause);
    systems
        .add_with(&RUNTIME_WRITE, SystemStage::Animation, play_weather_sounds)
        .after(play_sounds)
        .in_pause(WhilePaused::RunsInAnyPause);
}

/// The random numbers of the sounds start over with each scene.
pub(crate) fn restart_sound_randomness(world: &mut World) {
    world.set_resource(SoundRandomState::default());
}
