//! Plays `.sequence.json` files on the entities of the scene.

pub mod format;

use std::collections::BTreeMap;
use std::sync::Arc;

use log::{error, warn};
use plana_anim::clip_channels::{ChannelKeys, count_cuts_crossed, find_channel};
use plana_anim::clips::FollowedAsset;
use plana_anim::components::AnimationExternalDriveRequest;
use plana_asset::animation::AnimationClip;
use plana_asset::asset_manager::AssetManager;
use plana_asset::format::TargetProperty;
use plana_audio::{AudioEngine, StreamHandle};
use plana_core::AUDIO_SAMPLE_RATE_HZ;
use plana_core::angle::Degrees;
use plana_core::asset_path::SequencePath;
use plana_core::json_library::JsonLibrary;
use plana_core::math::{Quat, Vec3, quat_from_pitch_yaw_roll_deg};
use plana_core::names::file_name;
use plana_core::string_id::StringId;
use plana_platform::file_system::FileSystem;
use plana_world::SystemParam;
use plana_world::components::{
    BoneSocketRuntime, CAMERA_MAX_FOV_Y, CAMERA_MIN_FOV_Y, Camera, CameraBeforeSequence,
    CameraRuntime, ChildOf, DirectionalLightRuntime, GlobalTransform, Projection, RUNTIME_WRITE,
    RuntimeKey, SequenceFinishedMessage, SequencePlayRequest, SequencePlayer,
    SequencePlayerRuntime, Transform,
};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::scheduler::Scheduler;
use plana_world::system::{SystemStage, WhilePaused};
use plana_world::time::FixedTime;
use plana_world::world::params::{MessageWriter, Res, Sender, SrvMut, Taker};
use plana_world::world::{Entities, Service, World};

use self::format::{
    CameraKey, CameraPose, SequenceDescription, SequenceTrack, TrackContent, TrackType,
    key_cut_times, sample_keys,
};
use crate::sounds::Audio;

/// What one entity plays, and the clips of its tracks.
#[derive(Default)]
struct OpenSequence {
    path: Option<SequencePath>,
    description: Option<Arc<SequenceDescription>>,
    tracks: Vec<OpenTrack>,
}

#[derive(Default)]
struct OpenTrack {
    clip: FollowedAsset<AnimationClip>,
    reported_failure: bool,
    sound: Option<OpenSound>,
}

struct OpenSound {
    stream: StreamHandle,
    length_sec: f64,
    plays: bool,
}

/// The sequence files that were read and the clips that the players hold.
pub struct SequenceService {
    pub sequences: JsonLibrary<SequenceDescription>,
    open: BTreeMap<EntityId, OpenSequence>,
    files: Arc<FileSystem>,
    assets: Arc<AssetManager>,
}

impl Service for SequenceService {
    const SERVICE_NAME: &'static str = "SequenceService";
    type Key = RuntimeKey;
}

/// The part of a track on the time line.
#[derive(Clone, Debug, PartialEq)]
pub struct TrackSpan {
    pub start_sec: f64,
    pub end_sec: f64,
    pub label: String,
}

#[derive(Clone, Debug, PartialEq)]
pub struct TrackInfo {
    pub name: Option<StringId>,
    pub track_type: TrackType,
    /// One per shot, from cut to cut, for the camera; otherwise the clip or the sound.
    pub spans: Vec<TrackSpan>,
}

#[derive(Clone, Debug, PartialEq)]
pub struct SequenceInfo {
    /// Grows until the clips and sounds are loaded.
    pub length_sec: f64,
    pub tracks: Vec<TrackInfo>,
}

impl SequenceService {
    pub fn new(files: Arc<FileSystem>, assets: Arc<AssetManager>) -> Self {
        Self {
            sequences: JsonLibrary::default(),
            open: BTreeMap::new(),
            files,
            assets,
        }
    }

    pub fn get_or_load(&mut self, path: &SequencePath) -> Option<Arc<SequenceDescription>> {
        self.sequences.get_or_load(path.as_str(), &*self.files)
    }

    /// Whether a cutscene that runs keeps the input from the players.
    pub fn locks_player_input(&self, world: &World) -> bool {
        let players = world.query::<(&SequencePlayer, &SequencePlayerRuntime)>();
        players.iter().any(|(player, run)| {
            let description =
                (player.sequence.as_ref()).and_then(|path| self.sequences.find(path.as_str()));
            run.is_running() && description.is_some_and(|sequence| sequence.lock_player_input)
        })
    }

    /// Forgets what the sequences have open. Returns the streams of their sounds, which are to be closed.
    pub(crate) fn release(&mut self) -> Vec<StreamHandle> {
        let open = std::mem::take(&mut self.open);
        open.values().flat_map(OpenSequence::streams).collect()
    }

    /// `None` when the entity plays no sequence that could be read.
    pub fn describe(&self, player: EntityId) -> Option<SequenceInfo> {
        let open = self.open.get(&player)?;
        let description = open.description.as_ref()?;
        let tracks = description.tracks.iter().zip(&open.tracks);
        let tracks: Vec<_> = tracks
            .map(|(track, open)| TrackInfo {
                name: track.name,
                track_type: track.track_type(),
                spans: spans_of(track, open),
            })
            .collect();
        let ends = tracks.iter().flat_map(|track| &track.spans);
        let length_sec = ends.map(|span| span.end_sec).fold(0.0, f64::max);
        Some(SequenceInfo { length_sec, tracks })
    }
}

fn spans_of(track: &SequenceTrack, open: &OpenTrack) -> Vec<TrackSpan> {
    let clip = open.clip.loaded();
    match (&track.content, clip) {
        (TrackContent::CameraKeys(keys), _) => shots(key_cut_times(keys), last_time_sec(keys)),
        (TrackContent::CameraClip(_), Some(clip)) => {
            shots(clip.cut_times.iter().copied(), clip.duration_sec)
        }
        (TrackContent::Animation { clip: path, .. } | TrackContent::Light(path), Some(clip)) => {
            vec![TrackSpan {
                start_sec: 0.0,
                end_sec: f64::from(clip.duration_sec),
                label: file_name(path.as_str()).to_owned(),
            }]
        }
        (
            TrackContent::Audio {
                sound, offset_sec, ..
            },
            _,
        ) => {
            let start_sec = -f64::from(*offset_sec);
            let span = open.sound.as_ref().map(|open| TrackSpan {
                start_sec: start_sec.max(0.0),
                end_sec: (start_sec + open.length_sec).max(0.0),
                label: file_name(sound.as_str()).to_owned(),
            });
            span.into_iter().collect()
        }
        _ => Vec::new(),
    }
}

fn shots(cuts: impl Iterator<Item = f32>, end_sec: f32) -> Vec<TrackSpan> {
    let mut shots = Vec::new();
    let mut start_sec = 0.0;
    for shot_end_sec in cuts.map(|cut| cut.min(end_sec)).chain([end_sec]) {
        if shot_end_sec > start_sec {
            shots.push(TrackSpan {
                start_sec: f64::from(start_sec),
                end_sec: f64::from(shot_end_sec),
                label: (shots.len() + 1).to_string(),
            });
            start_sec = shot_end_sec;
        }
    }
    shots
}

fn last_time_sec(keys: &[CameraKey]) -> f32 {
    keys.last().map_or(0.0, |key| key.time_sec)
}

type Cameras<'w> = Query<
    'w,
    (
        EntityId,
        &'static mut Camera,
        &'static mut CameraRuntime,
        &'static mut Transform,
        Option<&'static mut Projection>,
        Option<&'static ChildOf>,
        Option<&'static BoneSocketRuntime>,
    ),
>;
type SequencePlayers<'w> = Query<
    'w,
    (
        EntityId,
        &'static SequencePlayer,
        &'static mut SequencePlayerRuntime,
        &'static GlobalTransform,
    ),
>;

/// The entities that tracks move.
#[derive(SystemParam)]
#[system_param(key = RuntimeKey)]
struct Stage<'w> {
    entities: &'w Entities,
    cameras: Cameras<'w>,
    places: Query<'w, &'static GlobalTransform>,
    lights: Query<'w, &'static mut DirectionalLightRuntime>,
    drives: Sender<'w, AnimationExternalDriveRequest>,
    audio: SrvMut<'w, Audio>,
}

/// Where a sequence stands in this tick.
#[derive(Clone, Copy)]
struct Moment {
    time_sec: f32,
    /// How far it has played since the last tick; empty after a jump.
    played: Option<(f32, f32)>,
    jumped: bool,
}

pub fn add_sequences(
    world: &mut World,
    systems: &mut Scheduler,
    files: Arc<FileSystem>,
    assets: Arc<AssetManager>,
) {
    world.register_message::<SequenceFinishedMessage>();
    world.set_service(SequenceService::new(files, assets));
    systems
        .add_with(&RUNTIME_WRITE, SystemStage::Input, play_sequences)
        .after(crate::sounds::mix_sounds)
        .after(plana_gameplay::player_spawn::end_player_joins)
        .after(crate::interpolation::record_tick_start_places)
        .in_pause(WhilePaused::RunsInAnyPause);
}

fn play_sequences(
    mut service: SrvMut<SequenceService>,
    mut players: SequencePlayers,
    mut stage: Stage,
    mut requests: Taker<SequencePlayRequest>,
    time: Res<FixedTime>,
    mut finished: MessageWriter<SequenceFinishedMessage>,
) {
    let mut plays = BTreeMap::new();
    for play in requests.take() {
        let target = stage.entities.resolve(&play.target);
        let Some(target) = target.filter(|&target| players.contains(target)) else {
            let target = play.target.id;
            warn!("SequencePlayRequest dropped: entity {target} has no SequencePlayer");
            continue;
        };
        if let Some(time_sec) = play.seek_sec()
            && !(time_sec.is_finite() && time_sec >= 0.0)
        {
            warn!("SequencePlayRequest dropped: time_sec {time_sec} is not a time from 0");
            continue;
        }
        plays.insert(target, play);
    }

    for light in &mut stage.lights {
        light.color_keyed = false;
        light.rotation_keyed = false;
    }
    let given_back = stage.give_back_cameras();
    service.open.retain(|&player, open| {
        let is_there = players.contains(player);
        if !is_there {
            stage.audio.close(open.streams());
        }
        is_there
    });
    for (entity, player, run, anchor) in &mut players {
        let play = plays.get(&entity);
        let was_at_end = run.at_end;
        service.step(entity, player, run, anchor, play, &time, &mut stage);
        if run.at_end
            && (!was_at_end || play.is_some_and(|play| play.seek_sec().is_some()))
            && let Some(sequence) = &player.sequence
        {
            finished.write(SequenceFinishedMessage {
                player: stage.entities.make_ref(entity),
                sequence: sequence.clone(),
            });
        }
    }
    stage.cut_cameras_no_longer_shown(&given_back);
}

impl SequenceService {
    #[allow(clippy::too_many_arguments)]
    fn step(
        &mut self,
        entity: EntityId,
        player: &SequencePlayer,
        run: &mut SequencePlayerRuntime,
        anchor: &GlobalTransform,
        play: Option<&SequencePlayRequest>,
        time: &FixedTime,
        stage: &mut Stage,
    ) {
        let path = player.sequence.as_ref();
        let description = path.and_then(|path| self.get_or_load(path));
        let open = self.open.entry(entity).or_default();
        open.follow(path, description, &mut stage.audio);
        let Some(description) = open.description.clone() else {
            run.clips_ready = false;
            run.clips_loading = false;
            return;
        };
        follow_authored_start(player, time, run);
        let was_started = run.started;
        let starts_by_itself = play.is_none() && player.play_on_start && !run.started;
        if starts_by_itself {
            run.started = true;
            run.playing = true;
        }
        if starts_by_itself || play.is_some_and(|play| play.seek_sec().is_some() || !run.started) {
            warn_about_unbound_tracks(player, &description, stage.entities);
        }
        let clips_sec = open.load_clips(&description, &self.assets, time.deterministic, run);
        let sounds_sec = open.load_sounds(&description, &mut stage.audio, run);
        run.duration_sec = clips_sec.max(sounds_sec);
        let moment = advance(run, play, time, !was_started);
        let sounds_play = run.playing && !time.is_paused_by_game();
        for (track, open) in description.tracks.iter().zip(&mut open.tracks) {
            if let (TrackContent::Audio { offset_sec, .. }, Some(sound)) =
                (&track.content, &mut open.sound)
            {
                sound.follow(moment, *offset_sec, sounds_play, &mut stage.audio.engine);
            }
        }
        if run.started && (!run.at_end || description.hold_at_end) {
            for (track, open) in description.tracks.iter().zip(&open.tracks) {
                stage.drive(track, open, player, anchor, moment, run);
            }
        }
    }
}

impl OpenSound {
    /// The sound and the sequence move by the same time each tick, so the sound is placed only when it starts.
    fn follow(&mut self, moment: Moment, offset_sec: f32, plays: bool, engine: &mut AudioEngine) {
        if self.plays && (moment.jumped || !plays) {
            engine.pause(self.stream);
            self.plays = false;
        }
        if plays && !self.plays {
            let sound_sec = f64::from(moment.time_sec) + f64::from(offset_sec);
            let frames = |sec: f64| (sec.max(0.0) * f64::from(AUDIO_SAMPLE_RATE_HZ)).round() as u64;
            engine.seek_to_frame(self.stream, frames(sound_sec));
            engine.play(self.stream, frames(-sound_sec));
            self.plays = true;
        }
    }
}

impl OpenSequence {
    fn streams(&self) -> impl Iterator<Item = StreamHandle> {
        let sounds = self.tracks.iter().filter_map(|track| track.sound.as_ref());
        sounds.map(|sound| sound.stream)
    }

    fn follow(
        &mut self,
        path: Option<&SequencePath>,
        description: Option<Arc<SequenceDescription>>,
        audio: &mut Audio,
    ) {
        let is_same = match (&self.description, &description) {
            (Some(open), Some(new)) => Arc::ptr_eq(open, new),
            (None, None) => true,
            _ => false,
        };
        if is_same && self.path.as_ref() == path {
            return;
        }
        let track_count = description.as_ref().map_or(0, |new| new.tracks.len());
        self.path = path.cloned();
        self.description = description;
        audio.close(self.streams());
        self.tracks.clear();
        self.tracks.resize_with(track_count, OpenTrack::default);
    }

    /// Returns how long the sequence is, as far as its clips are loaded.
    fn load_clips(
        &mut self,
        description: &SequenceDescription,
        assets: &AssetManager,
        wait: bool,
        run: &mut SequencePlayerRuntime,
    ) -> f32 {
        run.clips_ready = true;
        run.clips_loading = false;
        let mut duration_sec = 0.0_f32;
        for (track, open) in description.tracks.iter().zip(&mut self.tracks) {
            if let TrackContent::CameraKeys(keys) = &track.content {
                duration_sec = duration_sec.max(last_time_sec(keys));
            }
            let Some(path) = track.clip() else {
                continue;
            };
            if let Some(clip) = open.clip.follow(assets, path.as_str(), wait) {
                duration_sec = duration_sec.max(clip.duration_sec);
                open.reported_failure = false;
                continue;
            }
            run.clips_ready = false;
            if !open.clip.has_failed() {
                run.clips_loading = true;
            } else if !std::mem::replace(&mut open.reported_failure, true) {
                let sequence = self.path.as_deref().unwrap_or_default();
                let name = track.name.map_or("", StringId::text);
                error!(
                    "Sequence '{sequence}' plays without its track '{name}': the clip '{path}' did not load"
                );
            }
        }
        duration_sec
    }

    /// Returns when the last sound ends.
    fn load_sounds(
        &mut self,
        description: &SequenceDescription,
        audio: &mut Audio,
        run: &mut SequencePlayerRuntime,
    ) -> f32 {
        run.audio_ready = true;
        let mut end_sec = 0.0_f64;
        for (track, open) in description.tracks.iter().zip(&mut self.tracks) {
            let TrackContent::Audio {
                sound,
                category,
                offset_sec,
            } = &track.content
            else {
                continue;
            };
            if open.sound.is_none() {
                open.sound = audio.open(sound, *category).map(|stream| {
                    let frames = audio.engine.stream_length_frames(stream);
                    OpenSound {
                        stream,
                        length_sec: frames as f64 / f64::from(AUDIO_SAMPLE_RATE_HZ),
                        plays: false,
                    }
                });
            }
            match &open.sound {
                Some(sound) => end_sec = end_sec.max(sound.length_sec - f64::from(*offset_sec)),
                None => run.audio_ready = false,
            }
        }
        end_sec as f32
    }
}

/// Another sequence plays from its own start, and until time first moves play_on_start still counts as it is now.
fn follow_authored_start(
    player: &SequencePlayer,
    time: &FixedTime,
    run: &mut SequencePlayerRuntime,
) {
    if run.sequence != player.sequence {
        let is_change = run.sequence.is_some();
        let goes_on = is_change && run.playing;
        *run = SequencePlayerRuntime {
            sequence: player.sequence.clone(),
            playing: goes_on,
            started: goes_on,
            cut_count: run.cut_count + u32::from(is_change),
            ..SequencePlayerRuntime::default()
        };
    }
    let is_at_start = run.seek_count == 0 && run.exact_time_sec == 0.0;
    if !time.has_time_moved() && !player.play_on_start && is_at_start {
        run.playing = false;
        run.started = false;
    }
}

fn advance(
    run: &mut SequencePlayerRuntime,
    play: Option<&SequencePlayRequest>,
    time: &FixedTime,
    starts_this_tick: bool,
) -> Moment {
    let previous_sec = run.time_sec;
    let seek_sec = play.and_then(SequencePlayRequest::seek_sec);
    if let Some(play) = play {
        run.started = true;
        run.at_end = run.at_end && seek_sec.is_none();
        run.playing = play.plays() && !run.at_end;
    }
    if let Some(seek_sec) = seek_sec {
        run.exact_time_sec = f64::from(seek_sec);
        run.seek_count += 1;
    } else if run.playing && !starts_this_tick && !time.is_paused_by_game() {
        run.exact_time_sec += time.step_sec * time.speed;
    }
    run.time_sec = run.exact_time_sec as f32;
    if run.playing && !run.clips_loading && run.time_sec > run.duration_sec {
        run.playing = false;
        run.at_end = true;
        run.time_sec = run.duration_sec;
        run.exact_time_sec = f64::from(run.duration_sec);
    }
    let has_played = run.playing && seek_sec.is_none() && run.time_sec > previous_sec;
    Moment {
        time_sec: run.time_sec,
        played: has_played.then_some((previous_sec, run.time_sec)),
        jumped: seek_sec.is_some(),
    }
}

fn warn_about_unbound_tracks(
    player: &SequencePlayer,
    description: &SequenceDescription,
    entities: &Entities,
) {
    for track in &description.tracks {
        let bound = track.name.and_then(|name| player.bindings.get(&name));
        let is_bound = bound.is_some_and(|bound| entities.resolve(bound).is_some());
        if track.track_type() != TrackType::Audio && !is_bound {
            warn!(
                "Sequence '{}' track '{}' moves nothing: the player's Bindings link no entity to it",
                player.sequence.as_deref().unwrap_or_default(),
                track.name.map_or("", StringId::text)
            );
        }
    }
}

impl Stage<'_> {
    /// Every tick gives the cameras back first and takes the ones it shows again, so no way a sequence can end keeps
    /// one. Returns those that were given back.
    fn give_back_cameras(&mut self) -> Vec<EntityId> {
        let mut given_back = Vec::new();
        for (entity, camera, run, mut place, projection, ..) in &mut self.cameras {
            let Some(before) = run.before_sequence.take() else {
                continue;
            };
            camera.is_active = before.is_active;
            place.set(before.place);
            if let Some((projection, before)) = projection.zip(before.projection) {
                *projection = before;
            }
            given_back.push(entity);
        }
        given_back
    }

    /// The view jumps from the sequence back to the game.
    fn cut_cameras_no_longer_shown(&mut self, given_back: &[EntityId]) {
        for &entity in given_back {
            if let Some((_, camera, run, ..)) = self.cameras.get_mut(entity)
                && run.before_sequence.is_none()
            {
                camera.mark_cut();
            }
        }
    }

    fn drive(
        &mut self,
        track: &SequenceTrack,
        open: &OpenTrack,
        player: &SequencePlayer,
        anchor: &GlobalTransform,
        moment: Moment,
        run: &mut SequencePlayerRuntime,
    ) {
        let Some(bound) = track.name.and_then(|name| player.bindings.get(&name)) else {
            return;
        };
        let Some(entity) = self.entities.resolve(bound) else {
            return;
        };
        let clip = open.clip.loaded().map(|clip| &**clip);
        match &track.content {
            TrackContent::CameraKeys(keys) => {
                let count_cuts = |(from_sec, to_sec)| {
                    key_cut_times(keys)
                        .filter(|&cut_sec| cut_sec > from_sec && cut_sec <= to_sec)
                        .count()
                };
                let pose = sample_keys(keys, moment.time_sec);
                let cuts = moment.played.map_or(0, count_cuts);
                self.show_camera(entity, pose, cuts, anchor, moment, run);
            }
            TrackContent::CameraClip(_) => {
                let pose = clip.and_then(|clip| orbit_pose(clip, moment.time_sec));
                let cuts = clip
                    .zip(moment.played)
                    .map_or(0, |(clip, (from_sec, to_sec))| {
                        count_cuts_crossed(clip, from_sec, to_sec)
                    });
                self.show_camera(entity, pose, cuts, anchor, moment, run);
            }
            TrackContent::Animation { clip, .. } => {
                self.drives.send(AnimationExternalDriveRequest {
                    target: *bound,
                    clip_path: clip.clone(),
                    time_sec: moment.time_sec,
                    cut: moment.jumped,
                });
            }
            TrackContent::Light(_) => {
                if let Some((light, clip)) = self.lights.get_mut(entity).zip(clip) {
                    key_light(light, clip, moment.time_sec);
                }
            }
            TrackContent::Audio { .. } => {}
        }
    }

    fn show_camera(
        &mut self,
        entity: EntityId,
        pose: Option<CameraPose>,
        cuts: usize,
        anchor: &GlobalTransform,
        moment: Moment,
        run: &mut SequencePlayerRuntime,
    ) {
        let Some((_, camera, camera_run, mut place, projection, child_of, socket)) =
            self.cameras.get_mut(entity)
        else {
            return;
        };
        if camera_run.before_sequence.is_none() {
            camera_run.before_sequence = Some(CameraBeforeSequence {
                is_active: camera.is_active,
                place: place.clone(),
                projection: projection.as_deref().cloned(),
            });
            camera.is_active = true;
        }
        let Some(pose) = pose else {
            return;
        };
        let shown = GlobalTransform {
            position: anchor.position.translated(anchor.rotation * pose.position),
            rotation: (anchor.rotation * pose.rotation).normalize(),
            ..GlobalTransform::default()
        };
        let parent = child_of.and_then(|link| self.entities.resolve(&link.parent));
        let local = match parent.and_then(|parent| self.places.get(parent)) {
            Some(parent) => shown.relative_to(parent, socket),
            None => Some(Transform {
                position: shown.position,
                rotation: shown.rotation,
                ..Transform::default()
            }),
        };
        if let Some(local) = local {
            place.edit(|place| {
                place.position = local.position;
                place.rotation = local.rotation;
            });
        }
        if let Some((projection, fov_y)) = projection.zip(pose.fov_y) {
            projection.fov_y_deg = Degrees(fov_y.0.clamp(CAMERA_MIN_FOV_Y.0, CAMERA_MAX_FOV_Y.0));
        }
        if moment.jumped || cuts > 0 {
            camera.mark_cut();
            run.cut_count += (cuts as u32).max(1);
        }
    }
}

/// Around a target: its position, the angles of the camera, how far it is away, and its field of view.
fn orbit_pose(clip: &AnimationClip, time_sec: f32) -> Option<CameraPose> {
    let orbit = find_channel(clip, TargetProperty::CameraOrbit, None)?;
    let [x, y, z, pitch, yaw, roll, distance_m, fov_y] =
        ChannelKeys::new(clip, orbit)?.sample_array(time_sec)?;
    let angles = Vec3::new(pitch.to_degrees(), yaw.to_degrees(), roll.to_degrees());
    let toward_camera = quat_from_pitch_yaw_roll_deg(angles);
    let half_turn = Quat::from_axis_angle(Vec3::Y, std::f32::consts::PI);
    Some(CameraPose {
        position: Vec3::new(x, y, z) + toward_camera * (Vec3::NEG_Z * distance_m),
        rotation: (toward_camera * half_turn).normalize(),
        fov_y: (fov_y.is_finite() && fov_y > 0.0).then_some(Degrees(fov_y)),
    })
}

fn key_light(light: &mut DirectionalLightRuntime, clip: &AnimationClip, time_sec: f32) {
    let keys_of = |name| {
        let channel = find_channel(clip, TargetProperty::EntityField, Some(name))?;
        ChannelKeys::new(clip, channel)
    };
    let color = keys_of("DirectionalLight.color").and_then(|keys| keys.sample_array(time_sec));
    if let Some([r, g, b]) = color {
        light.color = Vec3::new(r, g, b);
        light.color_keyed = true;
    }
    let rotation = keys_of("Transform.rotation").and_then(|keys| keys.sample_array(time_sec));
    if let Some([w, x, y, z]) = rotation {
        let rotation = Quat::from_xyzw(x, y, z, w);
        if rotation.dot(rotation) > 1e-8 {
            light.rotation = rotation.normalize();
            light.rotation_keyed = true;
        }
    }
}
