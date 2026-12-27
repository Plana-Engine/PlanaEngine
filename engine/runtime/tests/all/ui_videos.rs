//! Videos in the screens of a game, which play with their sound and tell the game when they end.

use plana_asset::format::MANIFEST_SCHEMA_VERSION;
use plana_cooker::audio::DecodedAudio;
use plana_cooker::video::cook_video_data;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::game_state::GameState;
use plana_gameplay::ui::UiActionMessage;
use plana_runtime::config::RuntimeConfig;
use plana_runtime::runtime::Runtime;
use plana_runtime::sounds::inspect_sounds;
use plana_world::system::SystemStage::Gameplay;
use plana_world::world::params::{Messages, ResMut};
use plana_world::{Reflect, Resource};

use crate::arena::{Disk, Pause, Round};

const INTRO: &str = "game://ui/intro.ui.json";
/// 4 red frames, then 4 blue frames, in one second.
const TWO_COLORS: &[u8] = include_bytes!("../../../video/tests/all/two_colors.ivf");

/// Test game resource: videos that ended
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct VideoLog {
    ended: u32,
}

fn hear_end(actions: Messages<UiActionMessage>, mut log: ResMut<VideoLog>) {
    log.ended += actions.iter().count() as u32;
}

struct VideoGame {
    action: &'static str,
}
impl Game for VideoGame {
    fn name(&self) -> &'static str {
        "video_game"
    }
    fn register_types(&self, types: &mut GameTypes) {
        types.states(Round::First);
        types.pauses::<Pause>();
        types.resource::<VideoLog>();
        types.ui_action(self.action);
    }
    fn add_systems(&self, systems: &mut GameSystems) {
        systems.add(Gameplay, hear_end);
        let in_menu = systems.add(Gameplay, hear_end).named("hear_end_in_menu");
        in_menu.after("video_game.hear_end").only_in(Pause::Menu);
    }
}

pub fn intro(video: &str, is_looping: bool, action: &str) -> String {
    let node = json_object! { "Width": "320px", "Height": "180px" };
    let video = json_object! {
        "Video": video, "Loop": is_looping, "FinishedAction": action,
    };
    let clip = json_object! {
        "Name": "clip", "Components": json_object! { "Node": node, "VideoNode": video },
    };
    let screen = json_object! {
        "SchemaVersion": 5, "Screen": "intro", "Entities": Json::from(vec![clip]),
    };
    screen.to_compact_text()
}

pub const VIDEO: &str = "game://videos/two_colors";

/// A game that starts with this screen, and the cooked video beside it.
pub fn disk_with_video(screen: &str) -> (Disk, RuntimeConfig) {
    let disk = Disk::with_menu();
    let silence = DecodedAudio {
        channels: 0,
        samples: Vec::new(),
    };
    let cooked = cook_video_data(TWO_COLORS, &silence, Uuid::default()).unwrap();
    disk.write("game/cooked/two_colors.passet", cooked.cooked.bytes);
    let manifest = json_object! {
        "SchemaVersion": MANIFEST_SCHEMA_VERSION,
        "Assets": json_object! { "game://videos/two_colors": "cooked/two_colors.passet" },
        "Models": Json::object(),
    };
    disk.write(
        "game/cooked/asset_manifest.json",
        manifest.to_compact_text(),
    );
    disk.write("game/ui/intro.ui.json", screen);
    let mut config = disk.config();
    config.asset_manifests = vec!["game://cooked/asset_manifest.json".to_owned()];
    config.ui.screen = Some(INTRO.to_owned());
    (disk, config)
}

fn start(screen: &str) -> (Disk, Runtime) {
    let (disk, config) = disk_with_video(screen);
    let game = VideoGame {
        action: "intro.done",
    };
    let engine = Runtime::new(config, Some(Box::new(game))).unwrap();
    (disk, engine)
}

fn ended(engine: &Runtime) -> u32 {
    engine.world.resource::<VideoLog>().unwrap().ended
}
fn stream_count(engine: &Runtime) -> usize {
    inspect_sounds(&engine.world)
        .get("Streams")
        .elements()
        .len()
}
/// The revision of the picture, and whether it is the red one.
fn picture(engine: &Runtime) -> Option<(u64, bool)> {
    let shown = engine.ui_video_pictures().next()?;
    let clip = engine.ui().world().find_by_name("clip");
    assert_eq!(Some(shown.node), clip);
    assert_eq!((shown.picture.width, shown.picture.height), (64, 64));
    Some((shown.revision, shown.picture.chroma_red[0] > 180))
}

#[test]
fn a_video_goes_on_with_its_sound_and_its_end_reaches_the_game_once() {
    for is_paused in [false, true] {
        let (_disk, mut engine) = start(&intro(VIDEO, false, "intro.done"));
        if is_paused {
            let state = engine.world.resource_mut::<GameState>().unwrap();
            let current = state.current;
            state.go_on_in(current, Some(StringId::new("Menu")));
        }
        engine.step_frame().unwrap();
        assert_eq!(picture(&engine), Some((1, true)));
        assert_eq!(stream_count(&engine), 1);
        engine.step_frames(5).unwrap();
        assert_eq!(picture(&engine), Some((1, true)));
        engine.step_frames(34).unwrap();
        assert_eq!(picture(&engine).map(|(_, is_red)| is_red), Some(false));
        assert_eq!(ended(&engine), 0);
        engine.step_frames(50).unwrap();
        assert_eq!(ended(&engine), 1);
        engine.step_frames(30).unwrap();
        assert_eq!(ended(&engine), 1);
        assert_eq!(picture(&engine).map(|(_, is_red)| is_red), Some(false));
    }
}

#[test]
fn a_looping_video_starts_over_with_its_sound_and_never_ends() {
    let (_disk, mut engine) = start(&intro(VIDEO, true, "intro.done"));
    engine.step_frames(45).unwrap();
    let (before, is_red) = picture(&engine).unwrap();
    assert!(!is_red);
    engine.step_frames(30).unwrap();
    let (after, is_red) = picture(&engine).unwrap();
    assert!(is_red && after > before);
    engine.step_frames(120).unwrap();
    assert_eq!(ended(&engine), 0);
}

#[test]
fn a_video_that_no_screen_shows_any_more_stops() {
    let (_disk, mut engine) = start(&intro(VIDEO, false, "intro.done"));
    engine.step_frames(10).unwrap();
    engine.ui_mut().clear_screens();
    engine.step_frame().unwrap();
    assert_eq!(picture(&engine), None);
    assert_eq!(stream_count(&engine), 0);
    engine.step_frames(90).unwrap();
    assert_eq!(ended(&engine), 0);
}

#[test]
fn a_video_that_does_not_load_shows_nothing_and_stays_quiet() {
    let (_disk, mut engine) = start(&intro("game://videos/missing", false, "intro.done"));
    engine.step_frames(90).unwrap();
    assert_eq!(picture(&engine), None);
    assert_eq!(stream_count(&engine), 0);
    assert_eq!(ended(&engine), 0);
}

#[test]
fn another_build_of_the_game_goes_on_with_the_ui_and_its_own_actions() {
    let (disk, mut engine) = start(&intro(VIDEO, false, "intro.done"));
    engine.step_frames(45).unwrap();
    let game = VideoGame {
        action: "intro.over",
    };
    engine.swap_game(Some(Box::new(game))).unwrap();
    disk.write("game/ui/intro.ui.json", intro(VIDEO, false, "intro.over"));
    engine.load_ui_screen(INTRO).unwrap();
    engine.step_frame().unwrap();
    assert_eq!(picture(&engine), Some((1, true)));
    assert_eq!(stream_count(&engine), 1);
    engine.step_frames(90).unwrap();
    assert_eq!(ended(&engine), 1);
}

#[test]
fn a_video_is_not_heard_while_the_viewer_camera_hides_the_ui() {
    let (_disk, mut engine) = start(&intro(VIDEO, true, ""));
    engine.step_frame().unwrap();
    assert_eq!(stream_count(&engine), 1);
    engine.viewer_camera_mut().enabled = true;
    engine.step_frame().unwrap();
    assert_eq!(stream_count(&engine), 0);
    engine.viewer_camera_mut().enabled = false;
    engine.step_frame().unwrap();
    assert_eq!(stream_count(&engine), 1);
}
