use std::ops::{Deref, DerefMut};

use plana_anim::components::AnimationNotifyMessage;
use plana_audio::encode_wav_pcm16;
use plana_core::asset_path::SoundCuePath;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_gameplay::game_state::{GamePauseRequest, GameStateChangeRequest};
use plana_physics::components::Collider;
use plana_runtime::sounds::{Audio, SoundPlayer, inspect_sounds};
use plana_world::audio_clock::AudioClock;
use plana_world::components::{
    AmbientSound, AmbientSoundRuntime, Camera, ChildOf, FootstepSound, Projection, ReverbZone,
    SoundPlayRequest, Transform,
};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::player_settings::SoundSettingsRequest;
use plana_world::time::FixedTime;
use plana_world::weather::Weather;

use crate::arena::{Pause, Play, Round, write_text};

/// One second, loops well.
pub const HUM: &str = "game://sounds/hum.soundcue.json";
/// A tenth of a second.
pub const BLIP: &str = "game://sounds/blip.soundcue.json";
const BEHIND_WALL_GAIN: f32 = 0.251_189;

pub fn write_tone(play: &Play, path: &str, sec: f32) {
    let frames: Vec<_> = (0..(sec * 48_000.0) as u32)
        .map(|frame| [(frame as f32 * 0.05).sin() * 0.25; 2])
        .collect();
    let path = play.disk.folder.path().join(path);
    std::fs::create_dir_all(path.parent().unwrap()).unwrap();
    std::fs::write(&path, encode_wav_pcm16(&frames).unwrap()).unwrap();
}

pub fn streams(play: &Play) -> Vec<Json> {
    let audio = play.world.service::<Audio>().unwrap();
    audio.engine.inspect()["streams"].elements().to_vec()
}
#[track_caller]
pub fn only_stream(play: &Play) -> Json {
    let [stream] = &streams(play)[..] else {
        panic!("{} streams", streams(play).len());
    };
    stream.clone()
}
pub fn number(json: &Json, key: &str) -> f32 {
    json[key].as_f32().unwrap()
}
pub fn is_on(json: &Json, key: &str) -> bool {
    json[key].as_bool().unwrap()
}
#[track_caller]
fn assert_near(is: f32, expected: f32) {
    assert!(
        (is - expected).abs() <= 1.0e-4 * expected.abs().max(1.0),
        "{is} is not {expected}"
    );
}

/// A camera at the origin that hears the cues of the game.
pub struct Room {
    play: Play,
    pub camera: EntityId,
}
impl Deref for Room {
    type Target = Play;
    fn deref(&self) -> &Play {
        &self.play
    }
}
impl DerefMut for Room {
    fn deref_mut(&mut self) -> &mut Play {
        &mut self.play
    }
}

fn add_camera(play: &mut Play) -> EntityId {
    let world = &mut play.world;
    let camera = world.spawn("Camera");
    world.insert(camera, Transform::default());
    world.insert(camera, Camera::default());
    world.insert(camera, Projection::default());
    camera
}

impl Room {
    pub fn new() -> Self {
        Self::of(Play::new())
    }
    fn of(mut play: Play) -> Self {
        write_tone(&play, "game/sounds/hum.wav", 1.0);
        write_tone(&play, "game/sounds/blip.wav", 0.1);
        let camera = add_camera(&mut play);
        let room = Self { play, camera };
        room.write_cue("hum", "hum", "");
        room.write_cue("blip", "blip", "");
        let mut room = room;
        room.frames(1);
        room
    }
    pub fn write_cue(&self, name: &str, sound: &str, fields: &str) {
        let text =
            format!(r#"{{"schema_version": 1, "sounds": ["game://sounds/{sound}.wav"]{fields}}}"#);
        let path = format!("game://sounds/{name}.soundcue.json");
        write_text(&self.play, &path, &text);
    }

    pub fn spawn_at(&mut self, x: f64, y: f64, z: f64) -> EntityId {
        let entity = self.world.spawn("Place");
        let position = WorldPosition::new(x, y, z);
        let place = Transform {
            position,
            ..Transform::default()
        };
        self.world.insert(entity, place);
        entity
    }
    fn move_to(&mut self, entity: EntityId, x: f64, y: f64, z: f64) {
        let mut place = self.world.expect::<Transform>(entity).clone();
        place.position = WorldPosition::new(x, y, z);
        self.world.insert(entity, place);
    }
    fn reference(&self, entity: EntityId) -> EntityRef {
        self.world.entities().make_ref(entity)
    }

    pub fn play_at(&mut self, cue: &str, emitter: EntityId) {
        let emitter = self.reference(emitter);
        self.world.send_request(SoundPlayRequest {
            cue: SoundCuePath::from_text(cue),
            emitter: Some(emitter),
            ..SoundPlayRequest::default()
        });
    }
    pub fn play_everywhere(&mut self, cue: &str, volume_db: f32) {
        self.world.send_request(SoundPlayRequest {
            cue: SoundCuePath::from_text(cue),
            volume_db,
            ..SoundPlayRequest::default()
        });
    }
    pub fn add_ambient(&mut self, entity: EntityId, cue: &str) {
        let sound = AmbientSound {
            cue: Some(SoundCuePath::from_text(cue)),
            ..AmbientSound::default()
        };
        self.world.insert(entity, sound);
    }
    pub fn stream_count(&self) -> usize {
        streams(self).len()
    }
    fn reverb(&self) -> (f32, f32) {
        let audio = self.world.service::<Audio>().unwrap();
        let reverb = audio.engine.inspect()["effects_reverb"].clone();
        (number(&reverb, "decay_sec"), number(&reverb, "wet_gain"))
    }
}

#[test]
fn a_sound_plays_at_its_emitter_around_the_active_camera_until_it_ends() {
    let mut room = Room::new();
    let emitter = room.spawn_at(3.0, 0.0, 0.0);
    room.frames(1);
    room.play_at(BLIP, emitter);
    room.frames(1);
    let started = only_stream(&room);
    assert!(is_on(&started, "playing") && is_on(&started, "through_effects"));
    assert_eq!(number(&started, "pan"), 1.0);
    assert_near(number(&started, "gain"), (1.0 / 3.0) * (27.0 / 29.0));

    room.move_to(emitter, 0.0, 0.0, -2.0);
    room.frames(1);
    assert_eq!(number(&only_stream(&room), "pan"), 0.0);
    room.move_to(emitter, 0.0, 0.0, -40.0);
    room.frames(1);
    assert_eq!(number(&only_stream(&room), "gain"), 0.0);

    room.frames(10);
    assert_eq!(room.stream_count(), 0);
}

#[test]
fn a_sound_plays_on_where_its_emitter_was_and_one_without_emitter_or_cue_is_dropped() {
    let mut room = Room::new();
    let emitter = room.spawn_at(-2.0, 0.0, 0.0);
    room.frames(1);
    room.play_at(HUM, emitter);
    room.frames(1);
    room.world.despawn(emitter);
    room.frames(1);
    let kept = only_stream(&room);
    assert_eq!(number(&kept, "pan"), -1.0);
    assert_near(number(&kept, "gain"), 0.5 * (28.0 / 29.0));

    room.play_at(BLIP, emitter);
    let camera = room.camera;
    room.play_at("game://sounds/missing.soundcue.json", camera);
    room.write_cue("silent", "missing", "");
    room.play_at("game://sounds/silent.soundcue.json", camera);
    room.frames(1);
    assert_eq!(room.stream_count(), 1);
}

#[test]
fn a_2d_sound_plays_centered_and_on_through_a_scene_change() {
    let mut room = Room::new();
    let camera = room.camera;
    room.move_to(camera, 50.0, 0.0, 0.0);
    let emitter = room.spawn_at(52.0, 0.0, 0.0);
    room.frames(1);
    room.play_everywhere(HUM, 0.0);
    room.frames(1);
    let flat = only_stream(&room);
    assert!(is_on(&flat, "playing") && !is_on(&flat, "through_effects"));
    assert_eq!((number(&flat, "pan"), number(&flat, "gain")), (0.0, 1.0));

    room.play_at(HUM, emitter);
    room.frames(1);
    assert_eq!(room.stream_count(), 2);
    room.open_empty_scene("next").unwrap();
    room.frames(1);
    assert!(!is_on(&only_stream(&room), "through_effects"));
}

#[test]
fn an_entity_with_a_footstep_sound_is_heard_on_each_footstep_of_its_animation() {
    let mut room = Room::new();
    let walker = room.spawn_at(0.0, 0.0, 0.0);
    let sound = FootstepSound {
        cue: Some(SoundCuePath::from_text(BLIP)),
    };
    room.world.insert(walker, sound);
    let source = room.reference(walker);
    let write_steps =
        move |mut notifies: plana_world::world::params::MessageWriter<AnimationNotifyMessage>| {
            for name in ["FootstepLeft", "Land"] {
                notifies.write(AnimationNotifyMessage {
                    source,
                    event_name: StringId::new(name),
                    ..AnimationNotifyMessage::default()
                });
            }
        };
    room.systems()
        .add(plana_world::system::SystemStage::Animation, write_steps)
        .after("anim.evaluate")
        .named("test.write_steps");
    room.systems().build().unwrap();
    room.frames(1);
    assert_eq!(room.stream_count(), 1);
    room.frames(1);
    assert_eq!(room.stream_count(), 2);
    room.world.remove::<FootstepSound>(walker);
    room.frames(20);
    assert_eq!(room.stream_count(), 0);
}

#[test]
fn a_sound_behind_a_wall_is_quieter_and_muffled_and_clears_when_the_wall_is_gone() {
    let mut room = Room::new();
    let camera = room.camera;
    room.move_to(camera, 0.0, 1.0, 0.0);
    let emitter = room.spawn_at(0.0, 1.0, -4.0);
    let wall = room.spawn_at(0.0, 1.0, -2.0);
    let collider = Collider {
        half_extents_m: Vec3::new(3.0, 3.0, 0.1),
        ..Collider::default()
    };
    room.world.insert(wall, collider);
    room.frames(1);
    room.play_at(HUM, emitter);
    let open_gain = 0.25 * (26.0 / 29.0);
    for frames in [1, 10] {
        room.frames(frames);
        let behind = only_stream(&room);
        assert_near(number(&behind, "gain"), open_gain * BEHIND_WALL_GAIN);
        assert_near(number(&behind, "low_pass_hz"), 1000.0);
    }

    room.world.despawn(wall);
    room.frames(2);
    let opening = number(&only_stream(&room), "gain");
    assert!(opening < open_gain && opening > open_gain * BEHIND_WALL_GAIN);
    room.frames(10);
    let open = only_stream(&room);
    assert_near(number(&open, "gain"), open_gain);
    assert!(number(&open, "low_pass_hz") > 15_000.0);
}

#[test]
fn sounds_ring_with_the_reverb_of_the_smallest_zone_the_camera_is_in() {
    const HALL_GAIN: f32 = 0.501_187;
    let mut room = Room::new();
    let zone = |half_extents_m, decay_sec, wet_db| ReverbZone {
        half_extents_m,
        decay_sec,
        wet_db,
    };
    let hall = room.spawn_at(0.0, 0.0, 0.0);
    let is_hall = zone(Vec3::new(10.0, 3.0, 10.0), 2.5, -6.0);
    room.world.insert(hall, is_hall);
    let closet = room.spawn_at(5.0, 0.0, 0.0);
    let mut place = room.world.expect::<Transform>(closet).clone();
    place.scale = Vec3::splat(2.0);
    room.world.insert(closet, place);
    let is_closet = zone(Vec3::new(0.5, 1.5, 0.5), 0.4, -12.0);
    room.world.insert(closet, is_closet);

    room.frames(1);
    let (decay_sec, wet_gain) = room.reverb();
    assert!(decay_sec == 2.5 && wet_gain < HALL_GAIN);
    room.frames(30);
    assert_near(room.reverb().1, HALL_GAIN);

    let camera = room.camera;
    room.move_to(camera, 5.0, 0.0, 0.0);
    room.frames(30);
    assert_eq!(room.reverb().0, 0.4);
    assert_near(room.reverb().1, BEHIND_WALL_GAIN);
    room.move_to(camera, 6.2, 0.0, 0.0);
    room.frames(1);
    assert_eq!(room.reverb().0, 2.5);
    room.move_to(camera, 30.0, 0.0, 0.0);
    room.frames(30);
    assert_eq!(room.reverb().1, 0.0);
}

#[test]
fn an_ambient_sound_loops_while_it_is_heard_or_plays_once_every_interval() {
    let mut room = Room::new();
    let fridge = room.spawn_at(0.0, 0.0, 0.0);
    room.add_ambient(fridge, HUM);
    room.frames(91);
    let hum = only_stream(&room);
    assert!(is_on(&hum, "looping") && is_on(&hum, "playing"));
    let camera = room.camera;
    room.move_to(camera, 0.0, 0.0, 40.0);
    room.frames(1);
    assert_eq!(room.stream_count(), 0);
    room.move_to(camera, 0.0, 0.0, 10.0);
    room.frames(1);
    assert_eq!(room.stream_count(), 1);
    room.world.remove::<AmbientSound>(fridge);
    room.frames(1);
    assert_eq!(room.stream_count(), 0);

    let pipe = room.spawn_at(0.0, 0.0, 10.0);
    let drip = AmbientSound {
        cue: Some(SoundCuePath::from_text(BLIP)),
        looping: false,
        min_interval_sec: 0.5,
        max_interval_sec: 0.5,
    };
    room.world.insert(pipe, drip);
    for (frames, playing) in [(29, 0), (2, 1), (20, 0), (10, 1)] {
        room.frames(frames);
        assert_eq!(room.stream_count(), playing, "after {frames} more frames");
    }
    assert!(!is_on(&only_stream(&room), "looping"));
}

#[test]
fn another_cue_of_a_looping_ambient_sound_is_heard_at_once() {
    let mut room = Room::new();
    let fridge = room.spawn_at(0.0, 0.0, 0.0);
    room.add_ambient(fridge, HUM);
    room.frames(1);
    assert_eq!(number(&only_stream(&room), "length_frames"), 48_000.0);
    room.add_ambient(fridge, BLIP);
    room.frames(1);
    assert_eq!(number(&only_stream(&room), "length_frames"), 4800.0);
    room.add_ambient(fridge, "");
    room.frames(1);
    assert_eq!(room.stream_count(), 0);
}

#[test]
fn stop_and_a_rewind_end_the_sounds_that_play_everywhere_too() {
    let mut room = Room::new();
    room.play_everywhere(HUM, 0.0);
    room.frames(3);
    assert_eq!(room.stream_count(), 1);
    room.stop_play().unwrap().unwrap();
    assert_eq!(room.stream_count(), 0);

    room.set_paused(false);
    room.play_everywhere(HUM, 0.0);
    room.frames(3);
    assert_eq!(room.stream_count(), 1);
    room.set_paused(true);
    room.rewind_to(0.0).unwrap();
    assert_eq!(room.stream_count(), 0);
}

#[test]
fn a_scene_change_ends_the_sounds_and_the_reverb_of_the_scene_and_a_failed_load_keeps_them() {
    let mut room = Room::new();
    let hall = room.spawn_at(0.0, 0.0, 0.0);
    let zone = ReverbZone {
        half_extents_m: Vec3::splat(10.0),
        decay_sec: 2.5,
        ..ReverbZone::default()
    };
    room.world.insert(hall, zone);
    room.add_ambient(hall, HUM);
    room.frames(30);
    let camera = room.camera;
    room.play_at(HUM, camera);
    room.frames(1);
    assert_eq!(room.stream_count(), 2);
    let inside = room.reverb();
    assert!(room.load_scene("game://scenes/missing.scene.json").is_err());
    room.frames(1);
    assert_eq!((room.stream_count(), room.reverb()), (2, inside));
    room.open_empty_scene("next").unwrap();
    room.frames(1);
    assert_eq!((room.stream_count(), room.reverb()), (0, (1.0, 0.0)));
}

#[test]
fn a_paused_game_holds_the_sounds_of_its_world_and_plays_those_of_its_menu() {
    let mut room = Room::new();
    let to_first = GameStateChangeRequest::to(Round::First);
    room.world.send_request(to_first);
    room.frames(2);
    let camera = room.camera;
    room.play_at(HUM, camera);
    room.frames(5);
    room.world.send_request(GamePauseRequest::to(Pause::Menu));
    room.frames(2);
    assert!(room.is_paused_by_game());
    let held = only_stream(&room);
    assert!(!is_on(&held, "playing"));

    room.play_everywhere(BLIP, 0.0);
    room.frames(2);
    assert_eq!(room.stream_count(), 2);
    room.frames(20);
    assert_eq!(only_stream(&room), held);

    room.world.send_request(GamePauseRequest::resume());
    room.frames(3);
    let resumed = only_stream(&room);
    assert!(is_on(&resumed, "playing"));
    assert!(number(&resumed, "cursor_frames") > number(&held, "cursor_frames"));
}

#[test]
fn a_changed_volume_is_heard_at_once() {
    let mut room = Room::new();
    room.play_everywhere(HUM, 0.0);
    room.frames(1);
    room.world.send_request(SoundSettingsRequest {
        effects_volume: Some(0.5),
        ..SoundSettingsRequest::default()
    });
    room.frames(2);
    assert_near(number(&only_stream(&room), "gain"), 0.25);
}

#[test]
fn a_changed_cue_file_is_heard_from_the_next_play_on() {
    let mut room = Room::of(Play::with(|config| config.hot_reload = true));
    room.play_everywhere(HUM, 0.0);
    room.frames(2);
    room.write_cue("hum", "hum", r#", "volume_db": -20"#);
    room.reload_all_files();
    room.frames(1);
    room.play_everywhere(HUM, 0.0);
    room.frames(1);
    let gains: Vec<f64> = streams(&room)
        .iter()
        .map(|stream| number(stream, "gain").into())
        .collect();
    assert_eq!(gains.len(), 2);
    assert!((gains[0] / gains[1] - 10.0).abs() < 0.01, "{gains:?}");
}

fn clock_frames(play: &Play) -> u64 {
    let audio = play.world.service::<Audio>().unwrap();
    let clock = play.world.resource::<AudioClock>().unwrap();
    assert_eq!(audio.engine.clock_frames(), clock.frames);
    clock.frames
}

#[test]
fn each_tick_mixes_the_sound_of_its_time() {
    let mut room = Room::new();
    let start = clock_frames(&room);
    room.frames(10);
    assert_eq!(clock_frames(&room), start + 8000);
    room.set_paused(true);
    room.frames(5);
    assert_eq!(clock_frames(&room), start + 8000);
    room.step_while_paused(1);
    room.frames(3);
    assert_eq!(clock_frames(&room), start + 8800);
    room.set_paused(false);
    room.set_play_speed(0.5);
    room.frames(4);
    assert_eq!(clock_frames(&room), start + 8800 + 4 * 400);
    room.set_play_speed(1.0);

    room.play_everywhere(HUM, 0.0);
    room.frames(7);
    assert_eq!(number(&only_stream(&room), "cursor_frames"), 4800.0);
    let state = inspect_sounds(&room.world);
    let clock = state["clock"]["frames"].as_u64().unwrap();
    assert_eq!(clock, clock_frames(&room));
    assert_eq!(state["sound_voices"]["playing"].as_u64(), Some(1));
}

#[test]
fn a_cooked_sound_plays_instead_of_its_file_and_one_cooked_again_is_read_again() {
    let mut room = Room::new();
    let mut length_frames = |cooked: &str, sec: f32| {
        let name = format!("game/cooked/{cooked}.wav");
        write_tone(&room, &name, sec);
        let sounds = json_object! { "game://sounds/hum.wav": format!("cooked/{cooked}.wav") };
        let manifest = json_object! {
            "schema_version": 3, "assets": sounds, "models": Json::object(),
        };
        let path = "game://cooked/asset_manifest.json";
        write_text(&room, path, &manifest.to_compact_text());
        room.assets().load_manifest(path).unwrap();
        room.play_everywhere(HUM, 0.0);
        room.frames(1);
        number(streams(&room).last().unwrap(), "length_frames")
    };
    assert_eq!(length_frames("first", 0.5), 24_000.0);
    assert_eq!(length_frames("second", 2.0), 96_000.0);
}

#[test]
fn rain_is_heard_and_muffled_under_a_roof() {
    let mut room = Room::new();
    for name in ["rain", "downpour", "wind"] {
        write_tone(&room, &format!("engine/audio/weather/{name}.wav"), 1.0);
    }
    let weather = room.world.spawn("Weather");
    let raining = Weather {
        rain_per_hour_mm: 6.0,
        ..Weather::default()
    };
    room.world.insert(weather, raining);
    let heard = |room: &Room, key| number(&inspect_sounds(&room.world)["weather"], key);
    let rain = |room: &Room, key| {
        let rain = streams(room)
            .into_iter()
            .find(|stream| stream["name"].as_str().unwrap().ends_with("rain.wav"));
        number(&rain.unwrap(), key)
    };
    room.frames(60);
    assert!(
        heard(&room, "rain_gain") > 0.8,
        "{}",
        heard(&room, "rain_gain")
    );
    assert!(heard(&room, "downpour_gain") < 0.1);
    assert_eq!(heard(&room, "openness"), 1.0);
    let outside = rain(&room, "gain");
    assert_near(rain(&room, "low_pass_hz"), 20_000.0);

    let layers = br#"{"layers": {"building": {"collides_with": ["default"], "is_wall": true}}}"#;
    let layers = Json::parse(layers).unwrap();
    room.patch_tuning("physics_layers", &layers).unwrap();
    let roof = room.spawn_at(0.0, 4.0, 0.0);
    let collider = Collider {
        half_extents_m: Vec3::new(20.0, 0.1, 20.0),
        layer: StringId::new("building"),
        ..Collider::default()
    };
    room.world.insert(roof, collider);
    room.frames(60);
    assert_eq!(heard(&room, "openness"), 0.0);
    assert!(rain(&room, "gain") < 0.5 * outside);
    assert_near(rain(&room, "low_pass_hz"), 900.0);

    room.world.despawn(weather);
    room.frames(2);
    assert_eq!((heard(&room, "rain_gain"), room.stream_count()), (0.0, 0));
}

#[test]
fn hundreds_of_one_sound_play_only_as_many_as_the_cue_allows_the_nearest_first() {
    let mut room = Room::new();
    for index in 0..300 {
        let emitter = room.spawn_at(0.0, 0.0, -(25.0 - 0.08 * f64::from(index)));
        room.play_at(HUM, emitter);
    }
    room.frames(1);
    let heard = streams(&room);
    assert_eq!(heard.len(), 8);
    assert!(heard.iter().all(|stream| number(stream, "gain") > 0.5));
    assert_eq!(voices(&room, "requests_over_limit"), 292);
}

fn voices(room: &Room, key: &str) -> usize {
    let player = room.world.service::<SoundPlayer>().unwrap();
    player.inspect()[key].as_usize().unwrap()
}

const ONE_VOICE: &str = "game://sounds/one_voice.soundcue.json";

#[test]
fn a_sound_gives_way_to_a_clearly_louder_one_but_not_to_an_equal_one() {
    let mut room = Room::new();
    room.write_cue("one_voice", "hum", r#", "max_voices": 1"#);
    let mut handles = Vec::new();
    for distance_m in [5.0, 5.0, 2.0] {
        let emitter = room.spawn_at(0.0, 0.0, -distance_m);
        room.play_at(ONE_VOICE, emitter);
        room.frames(1);
        handles.push(only_stream(&room)["handle"].as_u64());
    }
    assert_eq!(handles[0], handles[1]);
    assert_ne!(handles[1], handles[2]);
}

#[test]
fn all_cues_together_stay_below_the_total_where_a_high_cue_replaces_a_louder_one() {
    let mut room = Room::new();
    room.write_cue("many", "hum", r#", "max_voices": 1000"#);
    room.write_cue("urgent", "hum", r#", "priority": "High", "volume_db": -30"#);
    let most = voices(&room, "max");
    for _ in 0..most + 20 {
        room.play_everywhere("game://sounds/many.soundcue.json", 0.0);
    }
    room.frames(1);
    assert_eq!(room.stream_count(), most);
    room.play_everywhere(HUM, 0.0);
    room.play_everywhere("game://sounds/urgent.soundcue.json", 0.0);
    room.frames(1);
    let heard = streams(&room);
    assert_eq!(heard.len(), most);
    assert_near(number(&heard[most - 1], "gain"), 0.031_622_8);
}

#[test]
fn a_sound_too_far_away_to_be_heard_does_not_start() {
    let mut room = Room::new();
    let emitter = room.spawn_at(0.0, 0.0, -31.0);
    room.play_at(HUM, emitter);
    room.frames(1);
    assert_eq!(room.stream_count(), 0);
    assert_eq!(voices(&room, "requests_over_limit"), 0);
}

#[test]
fn a_looping_sound_that_lost_its_voice_comes_back_when_there_is_room() {
    let mut room = Room::new();
    room.write_cue("one_voice", "hum", r#", "max_voices": 1"#);
    let fridge = room.spawn_at(0.0, 0.0, -10.0);
    room.add_ambient(fridge, ONE_VOICE);
    room.frames(2);
    assert!(is_on(&only_stream(&room), "looping"));
    let emitter = room.spawn_at(0.0, 0.0, -2.0);
    room.play_at(ONE_VOICE, emitter);
    room.frames(1);
    assert!(!is_on(&only_stream(&room), "looping"));
    room.frames(65);
    assert!(is_on(&only_stream(&room), "looping"));
}

#[test]
fn the_volume_of_a_request_is_added_to_that_of_its_cue() {
    let mut room = Room::new();
    room.write_cue("loud", "hum", r#", "volume_db": 6"#);
    room.play_everywhere("game://sounds/loud.soundcue.json", -26.0);
    room.frames(1);
    assert_near(number(&only_stream(&room), "gain"), 0.1);
}

#[test]
fn an_ambient_sound_waits_as_long_whatever_else_is_heard() {
    let waits = |others: usize| {
        let mut room = Room::new();
        let pipe = room.spawn_at(0.0, 0.0, 10.0);
        let drip = AmbientSound {
            cue: Some(SoundCuePath::from_text(BLIP)),
            looping: false,
            min_interval_sec: 0.2,
            max_interval_sec: 2.0,
        };
        room.world.insert(pipe, drip);
        for _ in 0..others {
            room.play_everywhere(HUM, 0.0);
        }
        let mut waits = Vec::new();
        for _ in 0..300 {
            room.frames(1);
            waits.push(room.world.expect::<AmbientSoundRuntime>(pipe).wait_sec);
        }
        waits
    };
    let alone = waits(0);
    assert!(alone[299].is_some());
    assert_eq!(waits(3), alone);
}

#[test]
fn thunder_comes_as_late_and_as_dull_as_its_lightning_is_far() {
    const DISTANCE_M: f32 = 1200.0;
    let mut room = Room::new();
    write_tone(&room, "engine/audio/weather/thunder_near.wav", 1.0);
    let weather = room.world.spawn("Weather");
    room.world.insert(weather, Weather::default());
    room.frames(10);
    let thunders = |room: &Room| number(&inspect_sounds(&room.world)["weather"], "thunders");
    assert_eq!(thunders(&room), 0.0);

    let tick_sec = room.world.resource::<FixedTime>().unwrap().delta_sec;
    // The next tick makes its age 0, which is when it flashes.
    let flash = json_object! { "lightning_age_sec": -tick_sec, "lightning_distance_m": DISTANCE_M };
    let state = json_object! { "WeatherRuntime": flash };
    let world = &mut room.world;
    world.restore_engine_state_json(weather, &state).unwrap();
    let ticks_until_heard = (DISTANCE_M / 343.0 / tick_sec) as u64;
    room.frames(ticks_until_heard - 2);
    assert_eq!((thunders(&room), room.stream_count()), (1.0, 0));
    room.frames(4);
    let thunder = only_stream(&room);
    assert!((0.4..0.6).contains(&number(&thunder, "gain")));
    assert_near(number(&thunder, "low_pass_hz"), 20_000.0 / 1.0_f32.exp());
    room.frames(70);
    assert_eq!((thunders(&room), room.stream_count()), (0.0, 0));
}

#[test]
fn a_thunder_that_was_on_its_way_is_heard_after_a_rewind() {
    let mut room = Room::new();
    write_tone(&room, "engine/audio/weather/thunder_near.wav", 1.0);
    let weather = room.world.spawn("Weather");
    room.world.insert(weather, Weather::default());
    room.frames(100);
    let tick_sec = room.world.resource::<FixedTime>().unwrap().delta_sec;
    let flash = json_object! { "lightning_age_sec": -tick_sec, "lightning_distance_m": 1200.0 };
    let state = json_object! { "WeatherRuntime": flash };
    let world = &mut room.world;
    world.restore_engine_state_json(weather, &state).unwrap();
    room.frames(60);

    let back = room.rewind(140.0 * f64::from(tick_sec));
    assert!(back.from_keyframe_sec.is_some());
    assert_eq!(room.stream_count(), 0);
    room.set_paused(false);
    room.frames(180);
    assert!(number(&only_stream(&room), "gain") > 0.0);
}

/// A car of 4.4 m with the sound of its engine on a child in its middle, in the open.
#[test]
fn a_sound_is_not_muffled_by_the_body_it_belongs_to() {
    let mut room = Room::new();
    let car = room.spawn_at(0.0, 0.0, -6.0);
    let body = Collider {
        half_extents_m: Vec3::new(1.0, 0.7, 2.2),
        ..Collider::default()
    };
    room.world.insert(car, body);
    let motor = room.spawn_at(0.0, 0.0, 0.0);
    let parent = Some(room.world.entities().make_ref(car));
    room.world.insert(motor, ChildOf { parent });
    room.frames(2);
    room.add_ambient(motor, HUM);
    room.frames(5);
    let heard = number(&only_stream(&room), "gain");
    let in_the_open = (1.0 / 6.0) * (24.0 / 29.0);
    assert!(
        (heard - in_the_open).abs() < 0.01,
        "{heard} is not {in_the_open}"
    );
}
