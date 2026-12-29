use std::ops::{Deref, DerefMut};

use plana_anim::components::{AnimationClipPlayer, Animator, SkinnedMesh};
use plana_anim::runtime::AnimatorRuntime;
use plana_anim::shown_pose::ShownPoses;
use plana_asset::animation::AnimationClip;
use plana_asset::format::{AnimationChannelRecord, TargetProperty, channel_flag};
use plana_asset::lease::Lease;
use plana_asset::skeleton::{Joint, Skeleton};
use plana_core::angle::Degrees;
use plana_core::asset_path::{SequencePath, SkeletonPath};
use plana_core::files::Files;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{
    Quat, Vec2, Vec3, WorldPosition, quat_from_pitch_yaw_roll_deg, rotation_facing,
};
use plana_core::string_id::StringId;
use plana_gameplay::camera_rig::FixedAngleCamera;
use plana_gameplay::game_state::{GamePauseRequest, GameStateChangeRequest};
use plana_runtime::sequences::{SequenceService, TrackSpan};
use plana_world::components::{
    Camera, ChildOf, DirectionalLight, DirectionalLightRuntime, GlobalTransform, Mesh, Projection,
    SequenceAction, SequenceFinishedMessage, SequencePlayRequest, SequencePlayer,
    SequencePlayerRuntime, Transform,
};
use plana_world::entity::EntityId;
use plana_world::input::actions::ResolvedInputActions;
use plana_world::world_systems::choose_active_camera;

use crate::arena::{ARENA, ArenaGame, Pause, Play, Round, TICK_SEC, write_text};
use crate::sounds::{is_on, number, only_stream, streams, write_tone};

const STAGE: &str = "game://sequences/stage.sequence.json";
const CLIP: &str = "engine://test_sequence/stage_clip";
const CUT_SEC: f32 = 2.0;

fn add_channel(
    clip: &mut AnimationClip,
    property: TargetProperty,
    name: &str,
    keys: &[(f32, &[f32])],
) {
    clip.channels.push(AnimationChannelRecord {
        target_property: property,
        channel_flags: channel_flag::HAS_TARGET_NAME,
        sample_count: keys.len() as u32,
        first_time_index: clip.keyframe_times.len() as u32,
        first_value_index: clip.keyframe_values.len() as u32,
        value_arity: keys[0].1.len() as u16,
        target_name_index: clip.channel_target_names.len() as u16,
        ..AnimationChannelRecord::default()
    });
    clip.channel_target_names.push(name.to_owned());
    for (time_sec, values) in keys {
        clip.keyframe_times.push(*time_sec);
        clip.keyframe_values.extend(*values);
    }
}

/// A camera on an orbit with a cut, and a sun that goes from red to blue.
fn stage_clip(duration_sec: f32) -> AnimationClip {
    let mut clip = AnimationClip {
        logical_path: CLIP.to_owned(),
        clip_name: "stage_clip".to_owned(),
        duration_sec,
        cut_times: vec![CUT_SEC],
        ..AnimationClip::default()
    };
    let orbit = |yaw, fov| [0.0, 1.0, 0.0, 0.0, yaw, 0.0, 3.0, fov];
    let after_cut = orbit(1.5, 40.0);
    let keys: [(f32, &[f32]); 4] = [
        (0.0, &orbit(0.0, 30.0)),
        (CUT_SEC, &orbit(0.5, 40.0)),
        (CUT_SEC, &after_cut),
        (4.0, &after_cut),
    ];
    add_channel(&mut clip, TargetProperty::CameraOrbit, "Camera", &keys);
    let field = TargetProperty::EntityField;
    let color: [(f32, &[f32]); 2] = [(0.0, &[1.0, 0.0, 0.0]), (4.0, &[0.0, 0.0, 1.0])];
    add_channel(&mut clip, field, "DirectionalLight.color", &color);
    let down = rotation_facing(Vec3::NEG_Y);
    let down = [down.w, down.x, down.y, down.z];
    let rotation: [(f32, &[f32]); 2] = [(0.0, &down), (4.0, &down)];
    add_channel(&mut clip, field, "Transform.rotation", &rotation);
    clip
}

/// The camera and the sun of the clip, plus `extra` tracks with a comma in front.
fn stage_sequence(extra: &str) -> String {
    format!(
        r#"{{"schema_version": 1, "tracks": [
            {{"name": "Camera", "type": "Camera", "clip": "{CLIP}"}},
            {{"name": "Sun", "type": "Light", "clip": "{CLIP}"}}{extra}]}}"#
    )
}

struct Stage {
    play: Play,
    player: EntityId,
    camera: EntityId,
    sun: EntityId,
    _clip: Lease<AnimationClip>,
}
impl Deref for Stage {
    type Target = Play;
    fn deref(&self) -> &Play {
        &self.play
    }
}
impl DerefMut for Stage {
    fn deref_mut(&mut self) -> &mut Play {
        &mut self.play
    }
}

impl Stage {
    fn new() -> Self {
        Self::with(&stage_sequence(""), true, 4.0)
    }
    fn with(sequence: &str, play_on_start: bool, clip_sec: f32) -> Self {
        let mut play = Play::new();
        write_text(&play, STAGE, sequence);
        let clip = play.assets().add_made(CLIP, stage_clip(clip_sec));
        let world = &mut play.world;
        let camera = world.spawn("TimelineCamera");
        world.insert(camera, Transform::default());
        world.insert(camera, Camera::default());
        world.insert(camera, Projection::default());
        let sun = world.spawn("TimelineSun");
        world.insert(sun, Transform::default());
        world.insert(sun, DirectionalLight::default());
        let player = world.spawn("Sequence");
        world.insert(player, Transform::default());
        let bindings = [("Camera", camera), ("Sun", sun)]
            .map(|(track, entity)| (StringId::new(track), world.entities().make_ref(entity)));
        let sequence = SequencePlayer {
            sequence: Some(SequencePath::new(STAGE)),
            bindings: bindings.into(),
            play_on_start,
        };
        world.insert(player, sequence);
        Self {
            play,
            player,
            camera,
            sun,
            _clip: clip,
        }
    }

    fn bind(&mut self, track: &str, entity: EntityId) {
        let bound = self.world.entities().make_ref(entity);
        let player = self.player;
        let component = self.world.get_mut::<SequencePlayer>(player).unwrap();
        component.bindings.insert(StringId::new(track), bound);
    }
    fn run(&self) -> &SequencePlayerRuntime {
        self.world.expect(self.player)
    }
    fn keyed_sun(&self) -> &DirectionalLightRuntime {
        self.world.expect(self.sun)
    }
    fn camera(&self) -> &Camera {
        self.world.expect(self.camera)
    }
    fn send(&mut self, time_sec: Option<f32>, paused: bool) {
        let target = self.world.entities().make_ref(self.player);
        self.world.send_request(SequencePlayRequest {
            target,
            action: match (time_sec, paused) {
                (Some(_), false) => SequenceAction::PlayFrom,
                (Some(_), true) => SequenceAction::HoldAt,
                (None, false) => SequenceAction::Resume,
                (None, true) => SequenceAction::Pause,
            },
            time_sec: time_sec.unwrap_or_default(),
        });
    }
    fn place_of_camera(&self) -> Vec3 {
        let place = self.world.expect::<Transform>(self.camera).position;
        Vec3::new(place.x as f32, place.y as f32, place.z as f32)
    }
    fn finished(&self) -> &[SequenceFinishedMessage] {
        self.world.messages()
    }
    /// What player 1 moves with after asking for a step to the right.
    fn move_of_player_1(&mut self) -> f32 {
        let actions = ResolvedInputActions {
            axes_2d: [(StringId::new("move"), Vec2::new(1.0, 0.0))].into(),
            ..ResolvedInputActions::default()
        };
        assert!(self.submit_player_input(1, actions));
        self.frames(1);
        self.moved_by(1).x
    }
}

fn is_near(a: f32, b: f32, margin: f32) -> bool {
    (a - b).abs() <= margin
}
fn on_orbit(yaw: f32) -> Vec3 {
    Vec3::new(0.0, 1.0, 0.0) + Quat::from_axis_angle(Vec3::Y, yaw) * (Vec3::NEG_Z * 3.0)
}

#[test]
fn camera_and_sun_follow_the_time_of_the_sequence() {
    let mut stage = Stage::new();
    stage.frames(61);
    let run = stage.run();
    assert!(run.clips_ready);
    assert_eq!((run.duration_sec, run.time_sec), (4.0, 1.0));
    let place = stage.place_of_camera();
    assert!((place - on_orbit(0.25)).length() < 1e-5, "{place:?}");
    let camera = stage.world.expect::<Transform>(stage.camera).rotation;
    let to_target = (Vec3::new(0.0, 1.0, 0.0) - place).normalize();
    assert!(is_near((camera * Vec3::NEG_Z).dot(to_target), 1.0, 1e-5));
    assert!(is_near((camera * Vec3::Y).y, 1.0, 1e-5));
    let projection = stage.world.expect::<Projection>(stage.camera);
    assert!(is_near(projection.fov_y_deg.0, 35.0, 1e-4));

    let sun = stage.keyed_sun();
    assert!(sun.color_keyed && sun.rotation_keyed);
    assert!((sun.color - Vec3::new(0.75, 0.0, 0.25)).length() < 1e-5);
    assert!(is_near((sun.rotation * Vec3::NEG_Z).y, -1.0, 1e-5));
    let authored = stage.world.expect::<DirectionalLight>(stage.sun);
    assert_eq!(authored.color, DirectionalLight::default().color);

    let cuts_before = stage.camera().cut_serial;
    stage.frames(59);
    assert_eq!(stage.camera().cut_serial, cuts_before);
    stage.frames(1);
    assert_eq!((stage.run().time_sec, stage.run().cut_count), (2.0, 1));
    assert_eq!(stage.camera().cut_serial, cuts_before + 1);
    assert!((stage.place_of_camera() - on_orbit(1.5)).length() < 1e-5);
    stage.frames(10);
    assert_eq!(stage.run().cut_count, 1);

    stage.send(None, true);
    stage.frames(1);
    assert!(!stage.run().playing);
    let held_sec = stage.run().time_sec;
    stage.frames(30);
    assert_eq!(stage.run().time_sec, held_sec);
    stage.send(None, false);
    stage.frames(6);
    assert!(is_near(stage.run().time_sec, held_sec + 0.1, 1e-5));
}

#[test]
fn a_camera_with_a_parent_shows_the_sequence_from_the_same_place() {
    let mut stage = Stage::new();
    let dolly = stage.world.spawn("Dolly");
    let place = Transform {
        position: WorldPosition::new(10.0, 2.0, 0.0),
        rotation: Quat::from_axis_angle(Vec3::Y, 1.0),
        ..Transform::default()
    };
    stage.world.insert(dolly, place);
    let parent = Some(stage.world.entities().make_ref(dolly));
    let camera = stage.camera;
    stage.world.insert(camera, ChildOf { parent });
    stage.frames(61);
    let shown = stage.world.expect::<GlobalTransform>(camera).position;
    let shown = Vec3::new(shown.x as f32, shown.y as f32, shown.z as f32);
    assert!((shown - on_orbit(0.25)).length() < 1e-4, "{shown:?}");
}

#[test]
fn four_minutes_pass_without_drift() {
    let mut stage = Stage::with(&stage_sequence(""), true, 240.0);
    stage.frames(1);
    for second in (10..=240).step_by(10) {
        stage.frames(600);
        assert!(is_near(stage.run().time_sec, second as f32, 1e-4));
    }
    assert_eq!(stage.run().time_sec, 240.0);
    assert_eq!(stage.run().seek_count, 0);
}

#[test]
fn a_jump_lands_on_the_same_state_from_anywhere() {
    let jump_after = |frames| {
        let mut stage = Stage::new();
        stage.frames(frames);
        let cuts_before = stage.camera().cut_serial;
        stage.send(Some(1.5), false);
        stage.frames(1);
        assert_eq!(stage.run().time_sec, 1.5);
        stage.frames(12);
        assert_eq!(stage.run().seek_count, 1);
        assert_eq!(stage.camera().cut_serial, cuts_before + 1);
        let rotation = stage.world.expect::<Transform>(stage.camera).rotation;
        let time_sec = stage.run().time_sec;
        assert!(is_near(time_sec, 1.7, 1e-5));
        (
            time_sec,
            stage.place_of_camera(),
            rotation,
            stage.keyed_sun().color,
        )
    };
    assert_eq!(jump_after(181), jump_after(2));
}

#[test]
fn a_sequence_stops_at_its_end_and_says_so_once() {
    let mut stage = Stage::new();
    stage.frames(241);
    assert_eq!(stage.run().time_sec, 4.0);
    assert!(!stage.run().at_end && stage.finished().is_empty());
    stage.frames(1);
    assert!(stage.run().at_end && !stage.run().playing);
    assert_eq!(stage.run().time_sec, 4.0);
    let [finished] = stage.finished() else {
        panic!("{:?}", stage.finished());
    };
    assert_eq!(
        stage.world.entities().resolve(&finished.player),
        Some(stage.player)
    );
    assert_eq!(finished.sequence.as_str(), STAGE);
    stage.frames(30);
    assert_eq!(stage.run().time_sec, 4.0);
    assert!(stage.finished().is_empty());

    stage.send(Some(1.0), false);
    stage.frames(31);
    assert!(!stage.run().at_end);
    assert!(is_near(stage.run().time_sec, 1.5, 1e-5));
}

#[test]
fn a_paused_game_holds_its_sequence() {
    let mut stage = Stage::new();
    stage
        .world
        .send_request(GameStateChangeRequest::to(Round::First));
    stage.frames(10);
    stage.world.send_request(GamePauseRequest::to(Pause::Menu));
    stage.frames(2);
    let held_sec = stage.run().time_sec;
    stage.frames(10);
    assert_eq!(stage.run().time_sec, held_sec);
    stage.world.send_request(GamePauseRequest::resume());
    stage.frames(4);
    assert!(stage.run().time_sec > held_sec);
}

const MUSIC_SEC: f32 = 6.0;

/// The stage with music that is longer than its clip.
fn stage_with_music(offset_sec: f32) -> Stage {
    let music = format!(
        r#", {{"type": "Audio", "sound": "game://sounds/music.wav", "offset_sec": {offset_sec}}}"#
    );
    let stage = Stage::with(&stage_sequence(&music), true, 4.0);
    write_tone(&stage, "game/sounds/music.wav", MUSIC_SEC);
    stage
}
fn cursor(stage: &Stage) -> f32 {
    number(&only_stream(stage), "cursor_frames")
}
fn hears_music(stage: &Stage) -> bool {
    is_on(&only_stream(stage), "playing")
}

#[test]
fn a_seek_that_pauses_also_pauses_the_music() {
    let mut stage = stage_with_music(0.0);
    stage.frames(30);
    assert!(stage.run().audio_ready && hears_music(&stage));
    stage.send(Some(0.0), true);
    stage.frames(1);
    assert!(!hears_music(&stage));
    let held = cursor(&stage);
    stage.frames(30);
    assert!(!hears_music(&stage));
    assert_eq!((cursor(&stage), stage.run().time_sec), (held, 0.0));
    stage.send(Some(0.0), false);
    stage.frames(1);
    assert!(hears_music(&stage));
}

#[test]
fn a_paused_game_holds_the_music_and_plays_it_on_in_time() {
    let mut stage = stage_with_music(0.0);
    stage
        .world
        .send_request(GameStateChangeRequest::to(Round::First));
    stage.frames(10);
    stage.world.send_request(GamePauseRequest::to(Pause::Menu));
    stage.frames(2);
    assert!(!hears_music(&stage));
    let held = cursor(&stage);
    stage.frames(10);
    assert_eq!(cursor(&stage), held);
    stage.world.send_request(GamePauseRequest::resume());
    stage.frames(4);
    assert!(hears_music(&stage));
    let music_sec = cursor(&stage) / 48_000.0;
    assert!(is_near(music_sec, stage.run().time_sec, 1.0e-3));
}

#[test]
fn music_with_an_offset_below_0_starts_that_much_later() {
    let mut stage = stage_with_music(-0.5);
    stage.frames(1);
    assert!(stage.run().audio_ready);
    assert_eq!(stage.run().duration_sec, MUSIC_SEC + 0.5);
    stage.frames(30);
    assert_eq!((stage.run().time_sec, cursor(&stage)), (0.5, 0.0));
    stage.frames(1);
    assert_eq!(cursor(&stage), 800.0);
    stage.send(Some(0.25), false);
    stage.frames(16);
    assert_eq!(cursor(&stage), 0.0);
    stage.frames(1);
    assert_eq!(cursor(&stage), 800.0);

    let sequences = stage.world.service::<SequenceService>().unwrap();
    let music = &sequences.describe(stage.player).unwrap().tracks[2];
    let span = TrackSpan {
        start_sec: 0.5,
        end_sec: f64::from(MUSIC_SEC) + 0.5,
        label: "music.wav".to_owned(),
    };
    assert_eq!(music.spans, [span]);
}

#[test]
fn music_ends_with_the_player_and_one_that_does_not_load_is_not_ready() {
    let mut stage = stage_with_music(0.0);
    stage.frames(5);
    let player = stage.player;
    stage.world.despawn(player);
    stage.frames(1);
    assert_eq!(streams(&stage), []);

    let missing = r#", {"type": "Audio", "sound": "game://sounds/missing.wav"}"#;
    let mut stage = Stage::with(&stage_sequence(missing), true, 4.0);
    stage.frames(5);
    assert!(stage.run().playing && !stage.run().audio_ready);
    assert_eq!(stage.run().duration_sec, 4.0);
}

#[test]
fn a_sequence_whose_clip_does_not_load_still_ends_and_gives_the_input_back() {
    let sequence = r#"{"schema_version": 1, "lock_player_input": true, "tracks": [
        {"name": "Camera", "type": "Camera", "keys": [
            {"time_sec": 0.0, "position": [0, 2, 6]}, {"time_sec": 0.5, "position": [0, 2, 4]}]},
        {"name": "Actor", "type": "Animation", "clip": "engine://test_sequence/missing_clip"}]}"#;
    let mut stage = Stage::with(sequence, false, 4.0);
    stage.frames(1);
    stage.send(Some(0.0), false);
    let mut finished = 0;
    for _ in 0..120 {
        stage.frames(1);
        finished += stage.finished().len();
    }
    assert!(stage.run().started && stage.run().at_end);
    assert_eq!((stage.run().time_sec, finished), (0.5, 1));
    assert_eq!(stage.move_of_player_1(), 1.0);
}

#[test]
fn a_track_animates_an_actor_even_in_a_pause() {
    const FOLDER: &str = "engine://test_sequence/";
    let extra = format!(r#", {{"name": "Dancer", "type": "Animation", "clip": "{FOLDER}dance"}}"#);
    let mut stage = Stage::with(&stage_sequence(&extra), true, 4.0);
    let hips = Joint {
        name: "hips".to_owned(),
        parent: Some(0),
        bind_translation: Vec3::new(0.0, 1.0, 0.0),
        ..Joint::default()
    };
    let root = Joint {
        name: "root".to_owned(),
        ..Joint::default()
    };
    let skeleton = Skeleton {
        joints: vec![root, hips],
        ..Skeleton::default()
    };
    let _skeleton = stage
        .assets()
        .add_made(&format!("{FOLDER}skeleton"), skeleton);
    let dance = AnimationClip {
        clip_name: "dance".to_owned(),
        duration_sec: 4.0,
        keyframe_times: vec![0.0, 4.0],
        keyframe_values: vec![0.0, 1.0, 0.0, 4.0, 1.0, 0.0],
        channels: vec![AnimationChannelRecord {
            target_joint_index: 1,
            sample_count: 2,
            ..AnimationChannelRecord::default()
        }],
        ..AnimationClip::default()
    };
    let _dance = stage.assets().add_made(&format!("{FOLDER}dance"), dance);
    let world = &mut stage.world;
    let dancer = world.spawn("Dancer");
    world.insert(dancer, Transform::default());
    world.insert(dancer, Mesh::default());
    let mesh = SkinnedMesh {
        skeleton_asset_path: Some(SkeletonPath::from_text(format!("{FOLDER}skeleton"))),
        ..SkinnedMesh::default()
    };
    world.insert(dancer, mesh);
    world.insert(dancer, Animator::default());
    world.insert(dancer, AnimationClipPlayer::default());
    stage.bind("Dancer", dancer);

    let hips_x = |stage: &Stage| {
        ShownPoses::of(&stage.world).model_matrices(dancer)[1]
            .w_axis
            .x
    };
    let is_driven = |stage: &Stage| {
        let animator = stage.world.expect::<AnimatorRuntime>(dancer);
        animator.external_drive_applied
    };
    stage.frames(61);
    assert!(is_near(hips_x(&stage), 1.0, 0.02) && is_driven(&stage));

    stage.set_paused(true);
    stage.send(Some(3.0), true);
    stage.frames(1);
    assert!(is_near(hips_x(&stage), 3.0, 1e-4));
    stage.frames(1);
    assert!(is_near(hips_x(&stage), 3.0, 1e-4));
    stage.set_paused(false);

    let player = stage.player;
    stage.world.remove::<SequencePlayer>(player);
    stage.frames(1);
    assert!(is_near(hips_x(&stage), 0.0, 1e-4) && !is_driven(&stage));
}

#[test]
fn a_shot_is_placed_from_where_the_player_stands() {
    let sequence = r#"{"schema_version": 1, "tracks": [{"name": "Camera", "type": "Camera", "keys": [
        {"time_sec": 0.0, "position": [1, 2, 6], "rotation": [-10, 0, 0]},
        {"time_sec": 5.0, "position": [1, 2, 6], "rotation": [-10, 0, 0]}]}]}"#;
    let mut stage = Stage::with(sequence, false, 4.0);
    let player = stage.player;
    let mut anchor = stage.world.get_mut::<Transform>(player).unwrap();
    anchor.edit(|anchor| {
        anchor.position = WorldPosition::new(30000.25, 5.0, -20000.5);
        anchor.rotation = quat_from_pitch_yaw_roll_deg(Vec3::new(0.0, 90.0, 0.0));
    });
    stage.frames(1);
    stage.send(Some(0.0), false);
    stage.frames(2);
    // Turned 90 degrees to the left: behind the shot is +x, right of it -z.
    let shot = stage.world.expect::<Transform>(stage.camera);
    let expected = WorldPosition::new(30006.25, 7.0, -20001.5);
    let off = [
        shot.position.x - expected.x,
        shot.position.y - expected.y,
        shot.position.z - expected.z,
    ];
    assert!(off.iter().all(|off| off.abs() < 1e-5), "{off:?}");
    let expected = quat_from_pitch_yaw_roll_deg(Vec3::new(-10.0, 90.0, 0.0));
    assert!(is_near(shot.rotation.dot(expected).abs(), 1.0, 1e-5));
}

#[test]
fn a_cutscene_takes_view_and_input_and_gives_both_back() {
    let sequence = r#"{"schema_version": 1, "lock_player_input": true, "tracks": [
        {"name": "Shot", "type": "Camera", "keys": [
            {"time_sec": 0.0, "position": [0, 2, 6], "rotation": [-10, 0, 0], "fov_y_deg": 40},
            {"time_sec": 0.5, "position": [0, 2, 4], "rotation": [-10, 0, 0], "fov_y_deg": 50},
            {"time_sec": 0.5, "position": [4, 2, 0], "rotation": [0, 90, 0], "fov_y_deg": 50},
            {"time_sec": 1.0, "position": [4, 2, 0], "rotation": [0, 90, 0]}]}]}"#;
    let mut stage = Stage::with(sequence, false, 4.0);
    let shot = stage.world.spawn("CutsceneCamera");
    stage.world.insert(shot, Transform::default());
    let camera = Camera {
        is_active: false,
        order: 10,
        ..Camera::default()
    };
    stage.world.insert(shot, camera);
    stage.world.insert(shot, Projection::default());
    stage.bind("Shot", shot);
    let shown = |stage: &Stage| choose_active_camera(&stage.world).entity;
    let x_of_shot = |stage: &Stage| stage.world.expect::<Transform>(shot).position;
    let fov = |stage: &Stage| stage.world.expect::<Projection>(shot).fov_y_deg;

    stage.frames(29);
    assert_eq!(stage.move_of_player_1(), 1.0);
    assert!(!stage.run().started);
    assert_eq!(shown(&stage), Some(stage.camera));

    stage.send(Some(0.0), false);
    stage.frames(1);
    assert!(stage.run().is_running());
    assert_eq!(shown(&stage), Some(shot));
    assert_eq!(stage.move_of_player_1(), 0.0);

    stage.frames(14);
    assert!(is_near(stage.run().time_sec, 0.25, 1e-5));
    assert!((x_of_shot(&stage).z - 5.0).abs() < 1e-4);
    assert!(is_near(fov(&stage).0, 45.0, 1e-3));
    let cuts_before = stage.run().cut_count;
    stage.frames(15);
    assert_eq!(stage.run().cut_count, cuts_before + 1);
    assert!((x_of_shot(&stage).x - 4.0).abs() < 1e-4);
    assert_eq!(fov(&stage), Degrees(50.0));

    let mut finished = 0;
    while !stage.run().at_end {
        stage.frames(1);
        finished += stage.finished().len();
        assert!(stage.run().time_sec < 1.1);
    }
    assert_eq!(finished, 1);
    assert_eq!(shown(&stage), Some(stage.camera));
    assert_eq!(stage.move_of_player_1(), 1.0);
}

const SHOT: &str = r#"{"schema_version": 1, "tracks": [{"name": "Shot", "type": "Camera", "keys": [
    {"time_sec": 0.0, "position": [0, 2, 6]}, {"time_sec": 1.0, "position": [0, 2, 4]}]}]}"#;

fn named(play: &Play, name: &str) -> EntityId {
    play.world.find_by_name(name).unwrap()
}
fn cutscene(play: &Play) -> &SequencePlayerRuntime {
    play.world.expect(named(play, "Cutscene"))
}
fn is_shot_active(play: &Play) -> bool {
    play.world
        .expect::<Camera>(named(play, "ShotCamera"))
        .is_active
}

/// The arena with a cutscene that has a camera of its own.
fn play_with_cutscene(play_on_start: bool) -> Play {
    let play = Play::with(|config| config.scene = None);
    write_text(&play, "game://sequences/shot.sequence.json", SHOT);
    let mut scene = play.files().read_json(ARENA).unwrap();
    let entity = |name: &str, components: Json| {
        json_object! { "name": name, "components": components }
    };
    let camera = json_object! { "is_active": false, "order": 10 };
    let camera = json_object! {
        "Transform": Json::object(), "Camera": camera, "Projection": Json::object(),
    };
    let player = json_object! {
        "sequence": "game://sequences/shot.sequence.json",
        "bindings": json_object! { "Shot": "ShotCamera" },
        "play_on_start": play_on_start,
    };
    let player = json_object! { "Transform": Json::object(), "SequencePlayer": player };
    let mut entities = scene["entities"].elements().to_vec();
    entities.push(entity("ShotCamera", camera));
    entities.push(entity("Cutscene", player));
    scene.set("entities", Json::from(entities));
    write_text(
        &play,
        "game://scenes/cutscene.scene.json",
        &scene.to_canonical_text(),
    );
    let mut play = play;
    play.load_scene("game://scenes/cutscene.scene.json")
        .unwrap();
    play
}

#[test]
fn a_replay_of_a_playing_sequence_matches() {
    let mut play = play_with_cutscene(true);
    play.frames(31);
    assert_eq!(cutscene(&play).time_sec, 0.5);
    let recording = play.build_replay().unwrap();
    play.start_replay(&recording, None).unwrap();
    play.watch();
    assert_eq!(cutscene(&play).time_sec, 0.5);
    assert_eq!(play.matches_recording(), Some(true));
}

/// Until a cutscene of one second, started after two, is in its middle.
fn play_to_the_middle() -> Play {
    let mut play = play_with_cutscene(false);
    play.frames(120);
    let target = play.world.entities().make_ref(named(&play, "Cutscene"));
    play.world
        .send_request(SequencePlayRequest::play_from_start(target));
    play.frames(31);
    assert!(cutscene(&play).is_running() && is_shot_active(&play));
    play
}
fn check_it_goes_on(play: &mut Play) {
    play.frames(5);
    assert!(cutscene(play).time_sec > 0.5);
    play.frames(60);
    assert!(cutscene(play).at_end && !is_shot_active(play));
}

#[test]
fn a_cutscene_goes_on_after_a_game_swap() {
    let mut play = play_to_the_middle();
    play.swap_game(Some(Box::new(ArenaGame))).unwrap();
    check_it_goes_on(&mut play);
}

#[test]
fn a_cutscene_goes_on_after_a_fast_restart() {
    let play = play_to_the_middle();
    let file = play.disk.folder.path().join("fast_restart.json");
    let file = file.to_str().unwrap();
    play.write_fast_restart(file).unwrap();
    let Play { disk, .. } = play;
    let mut restarted = Play::on(disk, |_| {});
    restarted.load_fast_restart(file).unwrap();
    check_it_goes_on(&mut restarted);
}

#[test]
fn a_sequence_file_written_after_it_was_asked_for_plays() {
    const LATE: &str = "game://sequences/late.sequence.json";
    let mut play = Play::with(|config| config.hot_reload = true);
    let sequence = SequencePlayer {
        sequence: Some(SequencePath::new(LATE)),
        play_on_start: true,
        ..SequencePlayer::default()
    };
    let player = play.world.spawn("Cutscene");
    play.world.insert(player, Transform::default());
    play.world.insert(player, sequence);
    play.frames(3);
    let camera_only = r#"{"schema_version": 1, "tracks": [
        {"name": "Camera", "type": "Camera", "keys": [
            {"time_sec": 0, "position": [0, 1, 0]}, {"time_sec": 5, "position": [0, 2, 0]}]}]}"#;
    write_text(&play, LATE, camera_only);
    play.frames(30);
    assert!(cutscene(&play).started);
}

#[test]
fn a_rewind_into_a_cutscene_shows_what_it_showed_at_first() {
    let mut play = play_with_cutscene(false);
    let long_shot = SHOT.replace("\"time_sec\": 1.0", "\"time_sec\": 10.0");
    write_text(&play, "game://sequences/shot.sequence.json", &long_shot);
    play.load_scene("game://scenes/cutscene.scene.json")
        .unwrap();
    play.frames(120);
    let target = play.world.entities().make_ref(named(&play, "Cutscene"));
    play.world
        .send_request(SequencePlayRequest::play_from_start(target));
    play.frames(300);
    let shown = |play: &Play| {
        let camera = play.world.expect::<Transform>(named(play, "ShotCamera"));
        let run = cutscene(play);
        assert!(run.is_running() && is_shot_active(play));
        (camera.position, run.time_sec, play.simulation_state_hash())
    };
    let first = shown(&play);
    play.frames(120);
    let from_sec = play.rewind(420.0 * TICK_SEC).from_keyframe_sec.unwrap();
    assert!(from_sec > 120.0 * TICK_SEC, "{from_sec}");
    assert_eq!(shown(&play), first);
    play.set_paused(false);
    play.frames(330);
    assert!(cutscene(&play).at_end && !is_shot_active(&play));
}

#[test]
fn a_cutscene_asked_for_again_plays_again_and_one_that_is_over_does_not_resume() {
    let mut play = play_with_cutscene(false);
    let target = {
        let player = named(&play, "Cutscene");
        play.world.entities().make_ref(player)
    };
    let ask = |play: &mut Play, action| {
        play.world.send_request(SequencePlayRequest {
            target,
            action,
            ..SequencePlayRequest::default()
        });
        play.frames(1);
    };
    let says_finished = |play: &Play| !play.world.messages::<SequenceFinishedMessage>().is_empty();
    for _ in 0..2 {
        ask(&mut play, SequenceAction::PlayFromStart);
        assert!(cutscene(&play).is_running());
        play.frames(300);
        assert!(cutscene(&play).at_end);
    }
    ask(&mut play, SequenceAction::Resume);
    assert!(cutscene(&play).at_end && !says_finished(&play));
}

const STILL_SHOT: &str = "game://sequences/still.sequence.json";
const STILL_SHOT_TEXT: &str = r#"{"schema_version": 1, "tracks": [{"name": "Shot", "type": "Camera", "keys": [
    {"time_sec": 0.0, "position": [0, 2, 6]}, {"time_sec": 0.5, "position": [0, 2, 6]}]}]}"#;

/// A camera, and a sequence player 10 m to the right of the origin that shows a shot with it.
fn with_shot(play: &mut Play, play_on_start: bool) -> (EntityId, EntityId) {
    write_text(play, STILL_SHOT, STILL_SHOT_TEXT);
    let world = &mut play.world;
    let camera = world.spawn("ShotCamera");
    world.insert(camera, Transform::default());
    world.insert(camera, Camera::default());
    world.insert(camera, Projection::default());
    let player = world.spawn("Cutscene");
    let place = Transform {
        position: WorldPosition::new(10.0, 0.0, 0.0),
        ..Transform::default()
    };
    world.insert(player, place);
    let bound = world.entities().make_ref(camera);
    let sequence = SequencePlayer {
        sequence: Some(SequencePath::new(STILL_SHOT)),
        bindings: [(StringId::new("Shot"), bound)].into(),
        play_on_start,
    };
    world.insert(player, sequence);
    (camera, player)
}
#[track_caller]
fn assert_camera_at_shot(play: &Play, camera: EntityId) {
    let place = play.world.expect::<GlobalTransform>(camera).position;
    let off_m = place.distance_to(WorldPosition::new(10.0, 2.0, 6.0));
    assert!(off_m < 0.01, "the camera is {off_m} m off, at {place:?}");
}

const HOME: WorldPosition = WorldPosition::new(1.0, 1.0, 1.0);

/// Every tick puts such a camera in its place over what it follows.
fn give_rig(play: &mut Play, camera: EntityId) {
    let followed = play.world.spawn("Followed");
    play.world.insert(followed, Transform::default());
    let rig = FixedAngleCamera {
        target: Some(play.world.entities().make_ref(followed)),
        ..FixedAngleCamera::default()
    };
    play.world.insert(camera, rig);
}

#[test]
fn a_cutscene_shows_through_a_camera_with_a_rig_and_gives_it_back() {
    let mut play = Play::new();
    let (camera, _) = with_shot(&mut play, true);
    give_rig(&mut play, camera);
    let mut undisturbed = Play::new();
    let (free, _) = with_shot(&mut undisturbed, false);
    give_rig(&mut undisturbed, free);

    play.frames(5);
    assert_camera_at_shot(&play, camera);
    let cuts = play.world.expect::<Camera>(camera).cut_serial;
    play.frames(60);
    undisturbed.frames(65);
    let place = |play: &Play, camera| play.world.expect::<GlobalTransform>(camera).position;
    assert_eq!(place(&play, camera), place(&undisturbed, free));
    assert!(play.world.expect::<Camera>(camera).cut_serial > cuts);
}

#[test]
fn a_camera_without_a_rig_goes_back_to_where_it_was_before_the_cutscene() {
    let mut play = Play::new();
    let (camera, _) = with_shot(&mut play, true);
    play.world
        .insert(camera, Transform::at(HOME.x, HOME.y, HOME.z));
    play.frames(5);
    assert_camera_at_shot(&play, camera);
    play.frames(60);
    assert_eq!(play.world.expect::<GlobalTransform>(camera).position, HOME);
}
