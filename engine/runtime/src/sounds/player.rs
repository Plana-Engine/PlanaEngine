//! Which sounds play, and how each is heard where the active camera stands.

use std::cmp::Ordering;
use std::sync::Arc;

use log::warn;
use plana_anim::components::AnimationNotifyMessage;
use plana_audio::{
    AudioEngine, SoundCue, SoundCueLibrary, SoundPriority, SpatialAttenuation, SpatialMix,
    StreamHandle, decibels_to_gain,
};
use plana_core::asset_path::SoundCuePath;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{FloatExt, Vec3, WorldPosition};
use plana_core::random::RandomStream;
use plana_physics::ground_marks::{GroundUnder, Grounds};
use plana_physics::queries::{Physics, PhysicsQueryFilter, Raycast};
use plana_platform::file_system::FileSystem;
use plana_world::components::{
    AmbientSound, AmbientSoundRuntime, ChildOf, FootstepSound, GlobalTransform, ReverbZone,
    RuntimeKey, SoundPlayRequest,
};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::query::Query;
use plana_world::time::FixedTime;
use plana_world::world::params::{Messages, Res, ResMut, Sender, SrvMut, Taker, TickRandom};
use plana_world::world::{Entities, MAX_PARENT_DEPTH};
use plana_world::world_systems::ActiveCamera;
use plana_world::{Resource, SystemParam};

use super::{Audio, Release, seen_from};

/// All cues together; each cue has its own `max_voices` below this.
const MAX_VOICES: usize = 64;
/// A playing sound gives way only to a clearly louder one, so that sounds of equal loudness do not cut each other off.
const LOUDER_TO_REPLACE: f32 = 1.25;
const OCCLUSION_CHANGE_SEC: f32 = 0.15;
const OCCLUSION_EMITTER_CLEARANCE_M: f64 = 0.5;
const OPEN_LOW_PASS_HZ: f32 = 20_000.0;
const REVERB_CHANGE_SEC: f32 = 0.3;
const DRY_REVERB_DECAY_SEC: f32 = 1.0;
const AMBIENT_WAIT_SALT: u64 = 1;

/// Numbers the random draws of a play: which sound of a cue, and its volume.
#[derive(Clone, Copy, Debug, Default, Resource)]
#[resource(key = RuntimeKey)]
pub struct SoundRandomState {
    pub draw_count: u32,
}

impl SoundRandomState {
    fn next(&mut self) -> u32 {
        self.draw_count = self.draw_count.wrapping_add(1);
        let mut value = self.draw_count;
        value ^= value >> 16;
        value = value.wrapping_mul(0x7FEB_352D);
        value ^= value >> 15;
        value = value.wrapping_mul(0x846C_A68B);
        value ^ (value >> 16)
    }
}

/// How often sounds start depends on what is heard, so it must not change these times.
fn choose_wait_sec(ambient: &AmbientSound, random: &mut RandomStream) -> f32 {
    let low = ambient.min_interval_sec.min(ambient.max_interval_sec);
    let high = ambient.min_interval_sec.max(ambient.max_interval_sec);
    random.next_f32_in(low, high)
}

/// How much a sound matters when more want to play than the limits allow.
#[derive(Clone, Copy)]
struct Rank {
    priority: SoundPriority,
    loudness: f32,
}

impl Rank {
    fn order(self, other: Self) -> Ordering {
        let by_priority = self.priority.cmp(&other.priority);
        by_priority.then(self.loudness.total_cmp(&other.loudness))
    }
    fn gives_way_to(self, starting: Self) -> bool {
        match self.priority.cmp(&starting.priority) {
            Ordering::Equal => self.loudness * LOUDER_TO_REPLACE < starting.loudness,
            by_priority => by_priority.is_lt(),
        }
    }
}

/// A sound that is to play.
#[derive(Clone)]
struct Start {
    path: SoundCuePath,
    cue: Arc<SoundCue>,
    /// `None` for a 2D sound.
    emitter: Option<EntityRef>,
    looping: bool,
    /// On top of the cue's.
    volume_db: f32,
    position: WorldPosition,
    rank: Rank,
}

/// A sound that plays.
struct Voice {
    stream: StreamHandle,
    start: Start,
    gain: f32,
    /// How far it is behind a wall. `None` until the first check: a new sound starts as muffled as its place is, and
    /// only changes are gradual.
    occlusion: Option<f32>,
}

/// What a sound request asks for, or an ambient sound.
struct Wanted<'a> {
    cue: &'a SoundCuePath,
    emitter: Option<EntityRef>,
    volume_db: f32,
    looping: bool,
}

/// The places of the scene that sounds depend on.
#[derive(SystemParam)]
#[system_param(key = RuntimeKey)]
pub struct Surroundings<'w> {
    entities: &'w Entities,
    camera: Res<'w, ActiveCamera>,
    places: Query<'w, &'static GlobalTransform>,
    parents: Query<'w, &'static ChildOf>,
    reverb_zones: Query<'w, (&'static ReverbZone, &'static GlobalTransform)>,
    physics: Physics<'w>,
}

impl Surroundings<'_> {
    pub fn listener(&self) -> Option<&GlobalTransform> {
        self.places.find(self.camera.entity?)
    }
    fn place_of(&self, emitter: &EntityRef) -> Option<&GlobalTransform> {
        self.places.find(self.entities.resolve(emitter)?)
    }
    pub fn physics(&self) -> &Physics<'_> {
        &self.physics
    }

    fn mix_at(&self, position: WorldPosition, attenuation: SpatialAttenuation) -> SpatialMix {
        self.listener()
            .map_or_else(SpatialMix::default, |listener| {
                SpatialMix::at(seen_from(listener, position), &attenuation)
            })
    }

    fn is_part_of(&self, part: EntityId, whole: EntityId) -> bool {
        let parent_of = |entity: &EntityId| {
            let link = self.parents.get(*entity)?.parent.as_ref()?;
            self.entities.resolve(link)
        };
        std::iter::successors(Some(part), parent_of)
            .take(MAX_PARENT_DEPTH as usize + 1)
            .any(|above| above == whole)
    }

    /// The bodies of the thing that sounds are no wall: those above its emitter and those under it.
    fn is_behind_wall(&self, listener: WorldPosition, voice: &Start) -> bool {
        let emitter = voice.emitter.as_ref();
        let emitter = emitter.and_then(|emitter| self.entities.resolve(emitter));
        let mut own_bodies = Vec::from_iter(emitter);
        loop {
            let ray = Raycast::between(
                listener,
                voice.position,
                OCCLUSION_EMITTER_CLEARANCE_M,
                PhysicsQueryFilter {
                    layers: self.physics.world().wall_layers(),
                    ignore: &own_bodies,
                    ..PhysicsQueryFilter::default()
                },
            );
            let Some(hit) = self.physics.raycast_closest(&ray) else {
                return false;
            };
            let is_own = emitter.is_some_and(|emitter| {
                self.is_part_of(emitter, hit.entity) || self.is_part_of(hit.entity, emitter)
            });
            if !is_own || own_bodies.contains(&hit.entity) {
                return true;
            }
            own_bodies.push(hit.entity);
        }
    }

    /// The smallest zone around the listener.
    fn reverb_zone(&self) -> Option<&ReverbZone> {
        let listener = self.listener()?.position;
        let volume = |(zone, place): &(&ReverbZone, &GlobalTransform)| {
            (zone.half_extents_m * place.scale)
                .to_array()
                .iter()
                .product::<f32>()
        };
        let around = self.reverb_zones.iter().filter(|(zone, place)| {
            let offset = seen_from(place, listener).to_array();
            let half_extents = (zone.half_extents_m * place.scale).to_array();
            let mut axes = offset.iter().zip(half_extents);
            axes.all(|(offset, half_extent)| offset.abs() <= half_extent.abs())
        });
        let smallest = around.min_by(|one, other| volume(one).total_cmp(&volume(other)));
        smallest.map(|(zone, _)| zone)
    }
}

type AmbientSounds<'w> = Query<
    'w,
    (
        EntityId,
        &'static AmbientSound,
        &'static mut AmbientSoundRuntime,
    ),
>;

/// The sounds that play.
pub struct SoundPlayer {
    pub cues: SoundCueLibrary,
    files: Arc<FileSystem>,
    voices: Vec<Voice>,
    world_sounds_paused: bool,
    reverb_decay_sec: f32,
    reverb_wet_gain: f32,
    /// Sounds that did not play because louder ones did.
    limited_count: u64,
}

impl SoundPlayer {
    pub(super) fn new(files: Arc<FileSystem>) -> Self {
        Self {
            cues: SoundCueLibrary::default(),
            files,
            voices: Vec::new(),
            world_sounds_paused: false,
            reverb_decay_sec: DRY_REVERB_DECAY_SEC,
            reverb_wet_gain: 0.0,
            limited_count: 0,
        }
    }

    pub(super) fn release(&mut self, release: Release) -> Vec<StreamHandle> {
        self.reverb_decay_sec = DRY_REVERB_DECAY_SEC;
        self.reverb_wet_gain = 0.0;
        let ends =
            |voice: &mut Voice| release == Release::AllSounds || voice.start.emitter.is_some();
        let ended = self.voices.extract_if(.., ends);
        ended.map(|voice| voice.stream).collect()
    }

    pub fn inspect(&self) -> Json {
        json_object! {
            "playing": self.voices.len(),
            "max": MAX_VOICES,
            "requests_over_limit": self.limited_count,
        }
    }

    /// Sounds in the world stop with it while the game is paused; 2D ones, such as music and those of the UI, play on.
    fn set_world_sounds_paused(&mut self, paused: bool, engine: &mut AudioEngine) {
        if std::mem::replace(&mut self.world_sounds_paused, paused) == paused {
            return;
        }
        for voice in &self.voices {
            match voice.start.emitter {
                None => {}
                Some(_) if paused => engine.pause(voice.stream),
                Some(_) => engine.play(voice.stream, 0),
            }
        }
    }

    fn end_voices(
        &mut self,
        engine: &mut AudioEngine,
        ends: impl Fn(&AudioEngine, &Voice) -> bool,
    ) {
        self.voices.retain(|voice| {
            let ends = ends(engine, voice);
            if ends {
                engine.close_stream(voice.stream);
            }
            !ends
        });
    }

    /// `None` for a sound that cannot be heard from here.
    fn prepare(&mut self, wanted: &Wanted, scene: &Surroundings) -> Option<Start> {
        let place = wanted
            .emitter
            .as_ref()
            .map(|emitter| scene.place_of(emitter));
        if place.is_some_and(|place| place.is_none()) {
            warn!("Sound cue '{}' dropped: its emitter is gone", wanted.cue);
            return None;
        }
        let cue = self.cues.get_or_load(wanted.cue.as_str(), &*self.files)?;
        let position = place.flatten().map(|place| place.position);
        let distance_gain =
            position.map_or(1.0, |position| scene.mix_at(position, cue.attenuation).gain);
        let rank = Rank {
            priority: cue.priority,
            loudness: distance_gain * decibels_to_gain(cue.volume_db + wanted.volume_db),
        };
        (distance_gain > 0.0).then(|| Start {
            path: wanted.cue.clone(),
            cue,
            emitter: wanted.emitter,
            looping: wanted.looping,
            volume_db: wanted.volume_db,
            position: position.unwrap_or_default(),
            rank,
        })
    }

    /// Ends a sound that matters less if the limits are reached. Returns whether the new one may play.
    fn make_room_for(&mut self, start: &Start, engine: &mut AudioEngine) -> bool {
        let is_same_cue = |voice: &Voice| voice.start.path == start.path;
        let same_cue_count = self
            .voices
            .iter()
            .filter(|voice| is_same_cue(voice))
            .count();
        let cue_is_full = same_cue_count >= start.cue.max_voices as usize;
        if !cue_is_full && self.voices.len() < MAX_VOICES {
            return true;
        }
        let rivals = self.voices.iter().enumerate();
        let rivals = rivals.filter(|(_, voice)| !cue_is_full || is_same_cue(voice));
        let weakest = rivals.min_by(|(_, one), (_, other)| one.start.rank.order(other.start.rank));
        match weakest {
            Some((index, weakest)) if weakest.start.rank.gives_way_to(start.rank) => {
                engine.close_stream(self.voices.remove(index).stream);
                true
            }
            _ => false,
        }
    }

    fn start_loudest_first(
        &mut self,
        mut starts: Vec<Start>,
        audio: &mut Audio,
        random: &mut SoundRandomState,
    ) {
        starts.sort_by(|one, other| other.rank.order(one.rank));
        for start in starts {
            if self.make_room_for(&start, &mut audio.engine) {
                self.start(start, audio, random);
            } else if !start.looping {
                self.limited_count += 1;
            }
        }
    }

    fn start(&mut self, start: Start, audio: &mut Audio, random: &mut SoundRandomState) {
        let (sound, volume_db) = start.cue.choose_play(random.next());
        let Some(stream) = audio.open(sound, start.cue.category) else {
            return;
        };
        let is_in_world = start.emitter.is_some();
        if is_in_world {
            audio.engine.set_stream_through_effects(stream);
        }
        audio.engine.set_stream_looping(stream, start.looping);
        if !(self.world_sounds_paused && is_in_world) {
            audio.engine.play(stream, 0);
        }
        self.voices.push(Voice {
            stream,
            gain: decibels_to_gain(volume_db + start.volume_db),
            start,
            occlusion: None,
        });
    }

    fn stop_unheard_loops(
        &mut self,
        engine: &mut AudioEngine,
        ambients: &AmbientSounds,
        scene: &Surroundings,
    ) {
        self.end_voices(engine, |_, voice| {
            let start = &voice.start;
            let is_heard = || {
                let emitter = scene.entities.resolve(start.emitter.as_ref()?)?;
                let (_, ambient, _) = ambients.get(emitter)?;
                let place = scene.places.find(emitter)?;
                let mix = scene.mix_at(place.position, start.cue.attenuation);
                Some(ambient.looping && ambient.cue.as_ref() == Some(&start.path) && mix.gain > 0.0)
            };
            start.looping && !is_heard().unwrap_or(false)
        });
    }

    fn start_ambient_sounds(
        &mut self,
        ambients: &mut AmbientSounds,
        scene: &Surroundings,
        delta_sec: f32,
        random: &TickRandom,
        starts: &mut Vec<Start>,
    ) {
        for (entity, ambient, run) in ambients {
            if ambient.looping {
                run.wait_sec = None;
            }
            let Some(cue) = &ambient.cue else {
                continue;
            };
            let emitter = scene.entities.make_ref(entity);
            let wanted = Wanted {
                cue,
                emitter: Some(emitter),
                volume_db: 0.0,
                looping: ambient.looping,
            };
            let is_due = if ambient.looping {
                !self.voices.iter().any(|voice| {
                    let start = &voice.start;
                    start.looping
                        && start
                            .emitter
                            .is_some_and(|playing| playing.id == emitter.id)
                })
            } else {
                let mut random = random.stream(emitter.id, AMBIENT_WAIT_SALT);
                let wait_sec = run
                    .wait_sec
                    .unwrap_or_else(|| choose_wait_sec(ambient, &mut random));
                let left_sec = wait_sec - delta_sec;
                let is_due = left_sec <= 0.0;
                let next_sec = if is_due {
                    choose_wait_sec(ambient, &mut random)
                } else {
                    0.0
                };
                run.wait_sec = Some(left_sec + next_sec);
                is_due
            };
            if is_due {
                starts.extend(self.prepare(&wanted, scene));
            }
        }
    }

    fn update_reverb(
        &mut self,
        zone: Option<&ReverbZone>,
        delta_sec: f32,
        engine: &mut AudioEngine,
    ) {
        if let Some(zone) = zone {
            self.reverb_decay_sec = zone.decay_sec;
        }
        let wet_gain = zone.map_or(0.0, |zone| decibels_to_gain(zone.wet_db));
        let step = delta_sec / REVERB_CHANGE_SEC;
        self.reverb_wet_gain = self.reverb_wet_gain.move_towards(wet_gain, step);
        engine.set_effects_reverb(self.reverb_decay_sec, self.reverb_wet_gain);
    }

    fn update_voices(&mut self, scene: &Surroundings, delta_sec: f32, engine: &mut AudioEngine) {
        for voice in &mut self.voices {
            let Some(emitter) = &voice.start.emitter else {
                engine.set_stream_mix(voice.stream, SpatialMix::of_gain(voice.gain));
                continue;
            };
            if let Some(place) = scene.place_of(emitter) {
                voice.start.position = place.position;
            }
            let start = &mut voice.start;
            let cue = &start.cue;
            let mix = scene.mix_at(start.position, cue.attenuation);
            start.rank.loudness = mix.gain * decibels_to_gain(cue.volume_db + start.volume_db);
            if let Some(listener) = scene.listener()
                && mix.gain > 0.0
            {
                let target = f32::from(u8::from(scene.is_behind_wall(listener.position, start)));
                let before = voice.occlusion.unwrap_or(target);
                let now = before.move_towards(target, delta_sec / OCCLUSION_CHANGE_SEC);
                voice.occlusion = Some(now);
                if now > 0.0 || before > 0.0 {
                    let closed = start.cue.occluded_low_pass_hz / OPEN_LOW_PASS_HZ;
                    engine.set_stream_low_pass(voice.stream, OPEN_LOW_PASS_HZ * closed.powf(now));
                }
            }
            let occluded_gain = decibels_to_gain(start.cue.occluded_volume_db);
            let occlusion_gain = 1.0 + voice.occlusion.unwrap_or(0.0) * (occluded_gain - 1.0);
            engine.set_stream_mix(
                voice.stream,
                SpatialMix {
                    gain: mix.gain * voice.gain * occlusion_gain,
                    ..mix
                },
            );
        }
    }
}

/// None where the walker's own sound fits.
fn soft_ground_cue(ground: &GroundUnder) -> Option<&'static str> {
    const LEAST_SNOW_M: f32 = 0.015;
    const LEAST_MUD_M: f32 = 0.02;
    if ground.snow_depth_m > LEAST_SNOW_M {
        Some("engine://audio/ground/snow_step.soundcue.json")
    } else if ground.mud_depth_m > LEAST_MUD_M {
        Some("engine://audio/ground/mud_step.soundcue.json")
    } else {
        None
    }
}

pub fn play_footsteps(
    notifies: Messages<AnimationNotifyMessage>,
    walkers: Query<(&FootstepSound, &GlobalTransform)>,
    grounds: Grounds,
    entities: &Entities,
    mut requests: Sender<SoundPlayRequest>,
) {
    for notify in notifies.iter() {
        let walker = entities.resolve(&notify.source);
        if let Some(walker) = walker
            && let Some((sound, place)) = walkers.find(walker)
            && let Some(cue) = &sound.cue
            && notify.event_name.text().starts_with("Footstep")
        {
            const REACH_M: f32 = 1.5;
            let from = place.position.translated(0.5 * REACH_M * Vec3::Y);
            let ground = grounds.below(from, REACH_M, &[walker]);
            let soft = ground.as_ref().and_then(soft_ground_cue);
            requests.send(SoundPlayRequest {
                cue: soft.map_or_else(|| cue.clone(), SoundCuePath::from_text),
                emitter: Some(notify.source),
                ..SoundPlayRequest::default()
            });
        }
    }
}

pub fn play_sounds(
    mut player: SrvMut<SoundPlayer>,
    mut audio: SrvMut<Audio>,
    mut requests: Taker<SoundPlayRequest>,
    mut random: ResMut<SoundRandomState>,
    tick_random: TickRandom,
    mut ambients: AmbientSounds,
    scene: Surroundings,
    time: Res<FixedTime>,
) {
    let delta_sec = time.delta_sec;
    player.set_world_sounds_paused(time.is_paused_by_game(), &mut audio.engine);
    player.end_voices(&mut audio.engine, |engine, voice| {
        engine.is_at_end(voice.stream)
    });
    let mut starts = Vec::new();
    for request in requests.take() {
        let wanted = Wanted {
            cue: &request.cue,
            emitter: request.emitter,
            volume_db: request.volume_db,
            looping: false,
        };
        starts.extend(player.prepare(&wanted, &scene));
    }
    player.stop_unheard_loops(&mut audio.engine, &ambients, &scene);
    player.start_ambient_sounds(&mut ambients, &scene, delta_sec, &tick_random, &mut starts);
    player.start_loudest_first(starts, &mut audio, &mut random);
    player.update_reverb(scene.reverb_zone(), delta_sec, &mut audio.engine);
    player.update_voices(&scene, delta_sec, &mut audio.engine);
}
