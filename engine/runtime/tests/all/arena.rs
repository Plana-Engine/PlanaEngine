//! A game in which each player's hero walks by its input, a little off course by chance, and leaves a spark behind
//! every ten steps.

use std::ops::{Deref, DerefMut};
use std::path::{Path, PathBuf};
use std::time::{Duration, Instant};

use plana_ai::navigation::components::{
    NavigationAgentRuntime, NavigationAgentStatus, NavigationMoveRequest,
};
use plana_cooker::gltf_cook::{GltfCookOptions, cook_gltf_file};
use plana_core::asset_path::{PrefabPath, SCENE_SUFFIX};
use plana_core::files::Files;
use plana_core::input::InputFrame;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Vec2, Vec3, WorldPosition};
use plana_core::scene_files::write_scene;
use plana_core::uuid::Uuid;
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::game_state::GameState;
use plana_gameplay::player::{Player, PlayerInputs, Players};
use plana_gameplay::player_character_input::PlayerCharacters;
use plana_gameplay::player_spawn::PlayerSpawns;
use plana_input::InputAxes;
use plana_physics::character::CharacterMoveInput;
use plana_platform::file_system::{Access, FileSystem};
use plana_platform::platform::{PlatformConfig, PlatformMode};
use plana_runtime::config::RuntimeConfig;
use plana_runtime::runtime::{Runtime, StartedRewind};
use plana_world::components::{Name, Transform};
use plana_world::entity::EntityId;
use plana_world::prefab::SpawnOptions;
use plana_world::query::Query;
use plana_world::system::SystemStage::{Gameplay, Input};
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, ResMut, Sender, TickRandom};
use plana_world::world::{Commands, Entities};
use plana_world::{Component, NamedEnum, Reflect, Resource};
use tempfile::TempDir;

pub const ARENA: &str = "game://scenes/arena.scene.json";
pub const CAVE: &str = "game://scenes/cave.scene.json";
const SCENE_SCHEMA: i64 = plana_world::scene::SCHEMA_VERSION as i64;
pub const TICK_SEC: f64 = 1.0 / 60.0;

/// Test character that walks by the input of a player
#[derive(Clone, Debug, Reflect, Component)]
pub struct Hero {
    pub steps: u32,
}

/// Test character that walks to a place by the navigation mesh
#[derive(Clone, Debug, Reflect, Component)]
pub struct Courier {
    pub to_m: Vec3,
    pub speed_mps: f32,
}

/// How test characters walk
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(tuning = "hero")]
pub struct HeroParams {
    #[field(default = 3.0, range(0.0, 100.0))]
    pub speed_mps: f32,
    #[field(default = 0.1, range(0.0, 1.0))]
    pub stagger_mps: f32,
    /// Changes nothing in the simulation
    #[field(view_option)]
    pub show_path: bool,
}

/// Test game resource: sparks left behind
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
pub struct Score {
    pub sparks: u32,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, NamedEnum)]
pub enum Round {
    #[default]
    First,
    Second,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, NamedEnum)]
pub enum Pause {
    #[default]
    Menu,
}

fn prefab(name: &str) -> PrefabPath {
    PrefabPath::from_text(format!("game://prefabs/{name}.prefab.json"))
}

fn give_heroes(mut spawns: PlayerSpawns) {
    for player in spawns.joining() {
        spawns.spawn_at_start(player, &prefab("hero"));
    }
}

#[allow(clippy::too_many_arguments)]
fn walk(
    players: Players,
    mut heroes: Query<(&mut Hero, &mut Transform)>,
    inputs: Res<PlayerInputs>,
    params: Res<HeroParams>,
    time: Res<FixedTime>,
    random: TickRandom,
    mut score: ResMut<Score>,
    commands: Commands,
) {
    for (_, player) in players.iter() {
        let input = inputs.for_player(player).axis_2d(InputAxis::Move);
        let hero = players.controlled_by(player);
        let Some((hero, mut place)) = hero.and_then(|hero| heroes.get_mut(hero)) else {
            continue;
        };
        if input == Vec2::ZERO {
            continue;
        }
        let stagger = random
            .stream(player.controlled.unwrap().id, 0)
            .next_f32_in(-params.stagger_mps, params.stagger_mps);
        let moved = f64::from(time.delta_sec);
        place.edit(|place| {
            place.position.x += f64::from(input.x * params.speed_mps + stagger) * moved;
            place.position.z -= f64::from(input.y * params.speed_mps) * moved;
        });
        hero.steps += 1;
        if hero.steps % 10 == 0 {
            score.sparks += 1;
            commands.spawn_prefab(&prefab("spark"), SpawnOptions::at(place.position));
        }
    }
}

fn send_couriers(
    entities: &Entities,
    mut couriers: Query<(
        EntityId,
        &Courier,
        &NavigationAgentRuntime,
        &mut CharacterMoveInput,
    )>,
    mut moves: Sender<NavigationMoveRequest>,
) {
    for (entity, courier, agent, input) in &mut couriers {
        input.move_speed_mps = courier.speed_mps;
        if agent.status == NavigationAgentStatus::Idle {
            moves.send(NavigationMoveRequest {
                agent: entities.make_ref(entity),
                destination: WorldPosition::default().translated(courier.to_m),
            });
        }
    }
}

#[derive(Clone, Copy, InputAxes)]
enum InputAxis {
    Move,
    Look,
}

fn look_around(mut characters: PlayerCharacters) {
    for (_, mut character) in characters.iter_mut() {
        character.look_with(InputAxis::Look);
    }
}

pub struct ArenaGame;
impl Game for ArenaGame {
    fn name(&self) -> &'static str {
        "arena"
    }
    fn register_types(&self, types: &mut GameTypes) {
        types.input_axes::<InputAxis>();
        types.component::<Hero>();
        types.component::<Courier>();
        types.tuning::<HeroParams>();
        types.interaction_action("open");
        types.resource::<Score>();
        types.states(Round::First);
        types.pauses::<Pause>();
    }
    fn add_systems(&self, systems: &mut GameSystems) {
        systems.on_player_joined(give_heroes);
        systems.add(Input, look_around);
        systems.add(Gameplay, walk);
        systems.add(Gameplay, send_couriers);
    }
}

pub fn uuid(last: u8) -> Uuid {
    Uuid::parse(&format!("00000000-0000-4000-8000-0000000000{last:02x}")).unwrap()
}
pub const CRATE: u8 = 1;
pub const POST: u8 = 2;

pub fn entity(last: u8, name: &str, components: Json) -> Json {
    json_object! { "uuid": uuid(last).to_string(), "name": name, "components": components }
}
pub fn at(x: f64) -> Json {
    json_object! { "position": Json::from(vec![Json::from(x), Json::from(0.0), Json::from(0.0)]) }
}
pub fn file(schema: i64, entities: Vec<Json>) -> Json {
    json_object! { "schema_version": schema, "entities": Json::from(entities) }
}
pub fn open_content(root: &Path) -> FileSystem {
    let mut files = FileSystem::default();
    files.mount_folder("game", root, 0, Access::ReadWrite);
    files
}
/// `path`: of a file in the content folder `root`. A scene gets all its files.
pub fn write(root: &Path, path: &str, json: &Json) {
    if path.ends_with(SCENE_SUFFIX) {
        return write_scene(&open_content(root), &format!("game://{path}"), json).unwrap();
    }
    let path = root.join(path);
    std::fs::create_dir_all(path.parent().unwrap()).unwrap();
    std::fs::write(path, json.to_canonical_text()).unwrap();
}

fn write_content(root: &Path) {
    let placed = |last, name, x| entity(last, name, json_object! { "Transform": at(x) });
    let start = json_object! { "Transform": at(0.0), "PlayerStart": Json::object() };
    let kept = json_object! { "Transform": at(5.0), "Saved": Json::object() };
    let mut arena = file(
        SCENE_SCHEMA,
        vec![
            entity(CRATE, "Crate", kept),
            placed(POST, "Post", 8.0),
            entity(3, "Start", start.clone()),
        ],
    );
    arena.set("scene_name", "arena");
    write(root, "scenes/arena.scene.json", &arena);
    let mut cave = file(SCENE_SCHEMA, vec![entity(4, "Start", start)]);
    cave.set("scene_name", "cave");
    write(root, "scenes/cave.scene.json", &cave);

    let hero = json_object! {
        "Transform": Json::object(), "Hero": Json::object(), "Saved": Json::object(),
    };
    write(
        root,
        "prefabs/hero.prefab.json",
        &file(5, vec![entity(5, "Hero", hero)]),
    );
    let spark = placed(6, "Spark", 0.0);
    write(root, "prefabs/spark.prefab.json", &file(5, vec![spark]));
}

pub fn engine_content() -> PathBuf {
    Path::new(env!("CARGO_MANIFEST_DIR")).join("../content")
}
/// Cooks a model of the engine's content into this game.
pub fn cook_model(game: &Path, name: &str, key: &str) {
    let options = GltfCookOptions {
        key: Some(key.to_owned()),
        ..GltfCookOptions::default()
    };
    let source = engine_content().join(format!("models/{name}/{name}.gltf"));
    cook_gltf_file(&source, &game.join("cooked"), &options).unwrap();
}

/// The files of one player: content, saves and settings.
pub struct Disk {
    pub folder: TempDir,
}

impl Disk {
    pub fn new() -> Self {
        let folder = tempfile::tempdir().unwrap();
        write_content(&folder.path().join("game"));
        // Only the sticks and what a test injects moves a player.
        let axes = json_object! {
            "move": json_object! { "sources": vec!["LeftStick"] },
            "look": json_object! { "sources": vec!["MouseMove", "RightStick"] },
        };
        let sticks = json_object! { "Default": json_object! { "axes_2d": axes } };
        let bindings = json_object! {
            "schema_version": 1, "values": json_object! { "contexts": sticks },
        };
        let game = folder.path().join("game");
        write(&game, "tuning/input_bindings.json", &bindings);
        Self { folder }
    }
    pub fn game(&self) -> PathBuf {
        self.folder.path().join("game")
    }
    pub fn config(&self) -> RuntimeConfig {
        let folder = |name| Some(self.folder.path().join(name));
        let mut config = RuntimeConfig {
            platform: PlatformConfig {
                mode: PlatformMode::Headless,
                ..PlatformConfig::default()
            },
            scene: Some(ARENA.to_owned()),
            hot_reload: false,
            ..RuntimeConfig::default()
        };
        config.files.content_root = folder("engine");
        config.files.game_content_root = folder("game");
        config.files.save_folder = folder("save");
        config.files.capture_folder = folder("capture");
        config
    }
}

pub struct Play {
    pub runtime: Runtime,
    pub disk: Disk,
}
impl Deref for Play {
    type Target = Runtime;
    fn deref(&self) -> &Runtime {
        &self.runtime
    }
}
impl DerefMut for Play {
    fn deref_mut(&mut self) -> &mut Runtime {
        &mut self.runtime
    }
}

impl Play {
    pub fn new() -> Self {
        Self::with(|_| {})
    }
    pub fn with(change: impl FnOnce(&mut RuntimeConfig)) -> Self {
        Self::on(Disk::new(), change)
    }
    pub fn on(disk: Disk, change: impl FnOnce(&mut RuntimeConfig)) -> Self {
        let mut config = disk.config();
        change(&mut config);
        Self::play_game(ArenaGame, disk, config)
    }
    pub fn play_game(game: impl Game + 'static, disk: Disk, config: RuntimeConfig) -> Self {
        let runtime = Runtime::new(config, Some(Box::new(game))).expect("the game starts");
        Self::of(runtime, disk)
    }
    pub fn of(runtime: Runtime, disk: Disk) -> Self {
        Self { runtime, disk }
    }

    pub fn frames(&mut self, count: u64) {
        assert_eq!(self.step_frames(count).unwrap(), count);
    }
    pub fn input(&mut self, move_x: f32, move_y: f32) {
        self.platform().inject_input(InputFrame {
            injected_left_stick: Vec2::new(move_x, move_y),
            injected: true,
            ..InputFrame::default()
        });
    }
    /// Walks in a way that depends on the number of the frame.
    pub fn walk(&mut self, from: u64, frames: u64) {
        for frame in from..from + frames {
            let turn = (frame / 25) % 4;
            self.input([0.0, 1.0, 0.0, -1.0][turn as usize], 1.0);
            self.frames(1);
        }
    }
    /// Until the replay or rewind has ended.
    pub fn watch(&mut self) {
        for _ in 0..1000 {
            if !self.is_replaying() {
                return;
            }
            self.frames(1);
        }
        panic!("the replay does not end");
    }
    pub fn rewind(&mut self, time_sec: f64) -> StartedRewind {
        let started = self.rewind_to(time_sec).unwrap();
        self.watch();
        started
    }

    pub fn state(&self) -> String {
        self.world
            .resource::<GameState>()
            .unwrap()
            .current
            .map_or_else(String::new, |state| state.to_string())
    }
    pub fn score(&self) -> u32 {
        self.world.resource::<Score>().unwrap().sparks
    }
    pub fn speed(&self) -> f32 {
        self.world.resource::<HeroParams>().unwrap().speed_mps
    }
    pub fn set_speed(&mut self, speed: f64) {
        self.patch_tuning("hero", &json_object! { "speed_mps": speed })
            .unwrap();
    }
    pub fn moved(&self) -> Vec2 {
        self.moved_by(0)
    }
    pub fn moved_by(&self, slot: usize) -> Vec2 {
        self.world.resource::<PlayerInputs>().unwrap().slots[slot].axis_2d(InputAxis::Move)
    }
    pub fn x_of(&self, last: u8) -> f64 {
        let entity = self.entity(last).expect("the scene has it");
        self.world.expect::<Transform>(entity).position.x
    }
    pub fn entity(&self, last: u8) -> Option<EntityId> {
        self.world.entities().find_by_uuid(uuid(last))
    }
    pub fn count_named(&self, name: &str) -> usize {
        let names = self.world.query::<&Name>();
        names.iter().filter(|found| found.name == name).count()
    }
    pub fn count_players(&self) -> usize {
        self.world.query::<&Player>().iter().count()
    }
    /// Moves an entity of the scene as the Editor does.
    pub fn edit_x(&mut self, last: u8, x: f64) {
        let entity = self.entity(last).unwrap();
        let (world, edits) = self.runtime.world_and_edits();
        let mut place = world.get_mut::<Transform>(entity).unwrap();
        place.edit(|place| place.position.x = x);
        edits.record_fields(world, entity, "Transform", &["position"]);
    }
    pub fn phase(&self) -> String {
        self.inspect_replay().str_or("phase", "").to_owned()
    }
    pub fn matches_recording(&self) -> Option<bool> {
        self.inspect_replay()["result"]["matches"].as_bool()
    }
}

pub fn write_text(play: &Play, path: &str, text: &str) {
    play.files().write(path, text).unwrap();
}

pub fn wait_until(mut is_done: impl FnMut() -> bool) {
    let deadline = Instant::now() + Duration::from_mins(2);
    while !is_done() {
        assert!(Instant::now() < deadline, "it takes too long");
        std::thread::sleep(Duration::from_millis(10));
    }
}
