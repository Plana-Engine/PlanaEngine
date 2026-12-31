//! Two machines in one game: characters that walk on a floor, a wave of enemies and a gate that opens.

use std::collections::BTreeSet;
use std::time::Duration;

use plana_core::asset_path::{PrefabPath, ScenePath};
use plana_core::input::KeyCode;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::{Vec2, Vec3};
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::game_state::SceneLoadRequest;
use plana_gameplay::interaction::{
    InteractableRuntime, InteractionCanceledMessage, InteractionMessage, InteractionReleaseRequest,
    InteractionStartedMessage, InteractorRuntime,
};
use plana_gameplay::kinematic_mover::MoverMoveRequest;
use plana_gameplay::multiplayer::{LeaveGameRequest, MultiplayerState};
use plana_gameplay::player_character_input::PlayerCharacters;
use plana_gameplay::player_spawn::PlayerSpawns;
use plana_gameplay::save_game::{
    LoadGameRequest, SaveGameRequest, SaveSlotOperation, SaveSlotResultMessage,
};
use plana_input::{InputActions, InputAxes};
use plana_physics::character::CharacterMovementRuntime;
use plana_platform::platform::{PlatformConfig, PlatformMode};
use plana_playtest::multiplayer::{ANN, BEN, GameMachine, GameTable};
use plana_runtime::config::{HeadlessClock, RuntimeConfig};
use plana_runtime::runtime::SceneStage;
use plana_world::components::Name;
use plana_world::entity::{EntityId, EntityRef};
use plana_world::prefab::SpawnOptions;
use plana_world::query::Query;
use plana_world::system::SystemStage::{Gameplay, Input};
use plana_world::time::FixedTime;
use plana_world::world::Commands;
use plana_world::world::params::{Messages, Res, ResMut, Sender};
use plana_world::{Component, Reflect, Resource};
use tempfile::TempDir;

use crate::arena::{cook_model, engine_content, write};

pub const FIELD: &str = "game://scenes/field.scene.json";
pub const ARENA: &str = "game://scenes/arena.scene.json";

/// Two starts 6 m apart on a floor whose top is at height 0.
const FIELD_SCENE: &str = r#"{
  "schema_version": 5,
  "scene_name": "field",
  "entities": [
    {"uuid": "00000000-0000-4000-8000-00000000000a", "name": "Floor",
     "components": {"Transform": {"position": [0.0, -0.5, 0.0]},
                    "Collider": {"shape": "Box", "half_extents_m": [100.0, 0.5, 100.0]}}},
    {"uuid": "00000000-0000-4000-8000-00000000000b", "name": "StartA",
     "components": {"Transform": {"position": [-3.0, 0.0, 0.0]}, "PlayerStart": {}}},
    {"uuid": "00000000-0000-4000-8000-00000000000c", "name": "StartB",
     "components": {"Transform": {"position": [3.0, 0.0, 0.0]}, "PlayerStart": {}}},
    {"uuid": "00000000-0000-4000-8000-00000000000d", "name": "Crate",
     "components": {"Transform": {"position": [0.0, 6.0, 20.0]}, "Collider": {"shape": "Box"},
                    "RigidBody": {"motion_kind": "Dynamic"}}},
    {"uuid": "00000000-0000-4000-8000-00000000000e", "name": "Gate",
     "components": {"Transform": {"position": [3.0, 1.0, -1.5]}, "Collider": {"shape": "Box"},
                    "RigidBody": {"motion_kind": "Kinematic"}, "KinematicMover": {"move_duration_sec": 0.2},
                    "Interactable": {"actions": [{"action": "open"}]}}}
  ]
}"#;

/// Test game resource: ticks counted by the host and by every machine
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct Match {
    #[field(replicated)]
    host_ticks: u32,
    own_ticks: u32,
    gates_opened: u32,
    starts: Vec<EntityRef>,
    uses: Vec<EntityRef>,
    cancels: Vec<EntityRef>,
}

/// Test enemy that loses health all the time
#[derive(Clone, Debug, Reflect, Component)]
struct Enemy {
    #[field(default = 1.0, replicated)]
    health: f32,
}

pub fn prefab(name: &str) -> PrefabPath {
    PrefabPath::from_text(format!("game://prefabs/{name}.prefab.json"))
}

fn count_host_ticks(mut game: ResMut<Match>) {
    game.host_ticks += 1;
}
fn count_own_ticks(mut game: ResMut<Match>) {
    game.own_ticks += 1;
}

fn note_interactions(
    started: Messages<InteractionStartedMessage>,
    completed: Messages<InteractionMessage>,
    canceled: Messages<InteractionCanceledMessage>,
    mut game: ResMut<Match>,
) {
    let game = &mut *game;
    game.starts.extend(started.iter().map(|one| one.interactor));
    game.uses.extend(completed.iter().map(|one| one.interactor));
    game.cancels
        .extend(canceled.iter().map(|one| one.interactor));
}

/// Written as for a game of one machine.
fn run_wave(mut enemies: Query<(EntityId, &mut Enemy)>, time: Res<FixedTime>, commands: Commands) {
    let mut any = false;
    for (entity, enemy) in &mut enemies {
        any = true;
        enemy.health -= time.delta_sec;
        if enemy.health <= 0.0 {
            commands.despawn(entity);
            commands.spawn_prefab(&prefab("spark"), SpawnOptions::default());
        }
    }
    if !any {
        commands.spawn_prefab(&prefab("enemy"), SpawnOptions::default());
    }
}

fn open_gates(
    interactions: Messages<InteractionMessage>,
    mut game: ResMut<Match>,
    mut moves: Sender<MoverMoveRequest>,
) {
    for interaction in interactions.iter() {
        if interaction.action.text() != "open" {
            continue;
        }
        game.gates_opened += 1;
        moves.send(MoverMoveRequest {
            mover: interaction.target,
            offset_m: Vec3::new(0.0, 2.0, 0.0),
            ..MoverMoveRequest::default()
        });
    }
}

fn spawn_heroes(mut spawns: PlayerSpawns) {
    for player in spawns.joining() {
        spawns.spawn_at_start(player, &prefab("hero"));
    }
}

#[derive(Clone, Copy, InputActions)]
enum InputAction {
    Interact,
    InteractNext,
}

#[derive(Clone, Copy, InputAxes)]
enum InputAxis {
    Move,
}

fn control_characters(mut characters: PlayerCharacters) {
    for (input, mut character) in characters.iter_mut() {
        character.walk(input.axis_2d(InputAxis::Move));
        character.interact_with(InputAction::Interact, InputAction::InteractNext);
    }
}

pub struct FieldGame;
impl Game for FieldGame {
    fn name(&self) -> &'static str {
        "field"
    }
    fn register_types(&self, types: &mut GameTypes) {
        types.input_actions::<InputAction>();
        types.input_axes::<InputAxis>();
        types.resource::<Match>();
        types.component::<Enemy>();
    }
    fn add_systems(&self, systems: &mut GameSystems) {
        systems.add(Gameplay, count_host_ticks);
        systems
            .add(Gameplay, count_own_ticks)
            .after("field.count_host_ticks");
        systems.add(Gameplay, run_wave);
        systems
            .add(Gameplay, open_gates)
            .after("field.count_own_ticks");
        systems
            .add(Gameplay, note_interactions)
            .after("field.open_gates");
        systems.on_player_joined(spawn_heroes);
        systems.add(Input, control_characters);
    }
}

pub struct Disk(TempDir);

impl Disk {
    pub fn new() -> Self {
        Self::with_field(FIELD_SCENE)
    }

    /// Both characters stand in front of one thing.
    fn with_thing(interactable: &str) -> Self {
        let gate = r#""KinematicMover": {"move_duration_sec": 0.2},
                    "Interactable": {"actions": [{"action": "open"}]}"#;
        let far_start = r#"{"position": [-3.0, 0.0, 0.0]}"#;
        assert!(FIELD_SCENE.contains(gate) && FIELD_SCENE.contains(far_start));
        let scene = FIELD_SCENE
            .replace(gate, &format!(r#""Interactable": {interactable}"#))
            .replace(far_start, r#"{"position": [3.0, 0.0, -3.0]}"#);
        Self::with_field(&scene)
    }

    /// The field with one more entity.
    pub fn with_things(entity: &str) -> Self {
        let end = FIELD_SCENE.rfind(']').expect("a list of entities");
        let (before, after) = FIELD_SCENE.split_at(end);
        Self::with_field(&format!("{before},\n{entity}{after}"))
    }

    fn with_field(field: &str) -> Self {
        let disk = Self(tempfile::tempdir().unwrap());
        let one = |uuid: &str, name: &str, components: Json| {
            let entity = json_object! { "uuid": uuid, "name": name, "components": components };
            let entities = Json::from(vec![entity]);
            json_object! { "schema_version": 5, "entities": entities }.to_canonical_text()
        };
        let place = || json_object! { "Transform": Json::object() };
        let mut hero = place();
        hero.set("CharacterMovement", Json::object());
        hero.set("CharacterMoveInput", Json::object());
        hero.set("Interactor", json_object! { "probe_mode": "Proximity" });
        hero.set("Ragdoll", Json::object());
        hero.set("Mesh", Json::object());
        hero.set("SkinnedMesh", Json::object());
        hero.set("Animator", Json::object());
        let mut enemy = place();
        enemy.set("Enemy", Json::object());
        let bindings = r#"{"schema_version": 1, "values": {"contexts": {
            "Default": {"actions": {"interact": ["KeyE"], "interact_next": []}, "axes_2d": {"move": {"sources": ["LeftStick"]}}}}}}"#;
        for (path, text) in [
            (
                "prefabs/hero.prefab.json",
                one("11111111-1111-4111-8111-111111111111", "Hero", hero),
            ),
            (
                "prefabs/enemy.prefab.json",
                one("22222222-2222-4222-8222-222222222222", "Enemy", enemy),
            ),
            (
                "prefabs/spark.prefab.json",
                one("33333333-3333-4333-8333-333333333333", "Spark", place()),
            ),
            ("tuning/input_bindings.json", bindings.to_owned()),
        ] {
            let path = disk.0.path().join("game").join(path);
            std::fs::create_dir_all(path.parent().unwrap()).unwrap();
            std::fs::write(path, text).unwrap();
        }
        for (path, text) in [
            ("scenes/field.scene.json", field),
            ("scenes/arena.scene.json", FIELD_SCENE),
        ] {
            let scene = Json::parse(text.as_bytes()).unwrap();
            write(&disk.0.path().join("game"), path, &scene);
        }
        disk
    }

    pub fn config(&self, machine: &str, scene: Option<&str>) -> RuntimeConfig {
        let folder = |name: &str| Some(self.0.path().join(name));
        let mut config = RuntimeConfig {
            platform: PlatformConfig {
                mode: PlatformMode::Headless,
                ..PlatformConfig::default()
            },
            scene: scene.map(str::to_owned),
            hot_reload: false,
            ..RuntimeConfig::default()
        };
        config.files.content_root = folder("engine");
        config.files.game_content_root = folder("game");
        config.files.save_folder = folder(&format!("{machine}/save"));
        config.files.capture_folder = folder(&format!("{machine}/capture"));
        config
    }
    fn guest(&self, machine: &str) -> GameMachine {
        GameMachine::new(Box::new(FieldGame), BEN, self.config(machine, None))
    }
    pub fn table(&self) -> GameTable {
        let config = self.config("host", Some(FIELD));
        let host = GameMachine::new(Box::new(FieldGame), ANN, config);
        GameTable::new(host, self.guest("guest"))
    }
}

fn game(machine: &GameMachine) -> &Match {
    machine.world.resource().expect("the game has a match")
}
fn enemies(machine: &GameMachine) -> BTreeSet<Uuid> {
    let enemies = machine.world.query::<(EntityId, &Enemy)>();
    let uuid_of = |entity| machine.world.entities().uuid(entity).unwrap();
    enemies.iter().map(|(entity, _)| uuid_of(entity)).collect()
}

#[test]
fn two_machines_play_one_game_each_steering_its_own_character() {
    let disk = Disk::new();
    let mut table = disk.table();
    assert_eq!(table.host.state(), MultiplayerState::Hosting);
    assert_eq!(table.guest.state(), MultiplayerState::Connecting);
    table.wait_for_both_characters();
    assert_eq!(table.guest.state(), MultiplayerState::Joined);
    assert_eq!(table.guest.world.scene_name, "field");

    let host = &table.host;
    assert_eq!(host.player_of(BEN).unwrap().slot, None);
    assert!(host.world.is_steered_elsewhere(host.character_of(BEN)));
    assert!(!host.world.is_steered_elsewhere(host.character_of(ANN)));
    table.frames(20);
    let guest = &table.guest;
    assert!(!guest.world.is_steered_elsewhere(guest.character_of(BEN)));

    table.guest.stick = Vec2::new(1.0, 0.0);
    table.frames(60);
    let host = &table.host;
    let seen_walk = host
        .world
        .expect::<CharacterMovementRuntime>(host.character_of(BEN));
    assert!(seen_walk.speed_over_ground_mps > 1.0);
    assert!(seen_walk.is_grounded);
    table.guest.stick = Vec2::ZERO;
    table.host.stick = Vec2::new(0.0, 1.0);
    table.frames(60);
    table.host.stick = Vec2::ZERO;
    table.frames(60);

    let (host, guest) = (&table.host, &table.guest);
    assert!(guest.place_of(BEN).x > 4.0);
    assert!(host.place_of(BEN).distance_to(guest.place_of(BEN)) < 0.02);
    assert!(host.place_of(ANN).z < -0.8);
    assert!(host.place_of(ANN).distance_to(guest.place_of(ANN)) < 0.02);
    let crates = [host, guest].map(|machine| machine.place_named("Crate"));
    assert!(crates[0].y < 1.0);
    assert!(crates[0].distance_to(crates[1]) < 0.02);

    let (at_host, at_guest) = (game(host), game(guest));
    assert!(at_host.host_ticks > at_guest.own_ticks);
    assert!(at_guest.host_ticks > at_guest.own_ticks);
    assert!(at_guest.host_ticks <= at_host.host_ticks);
    assert!(at_guest.host_ticks + 30 > at_host.host_ticks);

    let refused = table.host.rewind_to(0.1).unwrap_err();
    assert!(refused.message.contains("other machines"));
    let recording = table.host.build_replay().unwrap();
    assert!(recording.to_canonical_text().contains("\"multiplayer\""));
}

#[test]
fn rules_written_for_one_machine_give_one_game_on_all_of_them() {
    let disk = Disk::new();
    let mut table = disk.table();
    table.wait_for_both_characters();
    table.frames(20);

    let mut made_by_host = BTreeSet::new();
    let mut seen_by_guest = BTreeSet::new();
    for _ in 0..200 {
        table.frames(1);
        made_by_host.append(&mut enemies(&table.host));
        let seen = enemies(&table.guest);
        assert!(seen.len() <= 1);
        seen_by_guest.extend(seen);
    }
    assert!(seen_by_guest.len() >= 3);
    assert!(made_by_host.is_superset(&seen_by_guest));
    let sparks = {
        let names = table.guest.world.query::<&Name>();
        names.iter().filter(|named| named.name == "Spark").count()
    };
    assert!(sparks >= seen_by_guest.len() - enemies(&table.guest).len());

    assert!(table.host.place_named("Gate").y < 1.01);
    table.guest.key = Some(KeyCode::KeyE);
    table.frames(5);
    table.guest.key = None;
    table.frames(60);
    for machine in [&table.host, &table.guest] {
        assert!(machine.place_named("Gate").y > 2.98);
        assert_eq!(game(machine).gates_opened, 1);
    }
}

const E: Option<KeyCode> = Some(KeyCode::KeyE);

#[test]
fn every_use_of_a_guest_reaches_the_host_once_however_fast_they_follow() {
    let disk = Disk::with_thing(r#"{"actions": [{"action": "ring"}]}"#);
    let mut table = disk.table();
    table.wait_for_both_characters();
    table.frames(40);
    for frames_between in [1, 3] {
        for _ in 0..60 {
            table.guest.key = E;
            table.frames(frames_between);
            table.guest.key = None;
            table.frames(frames_between);
        }
    }
    table.frames(60);
    for machine in [&table.host, &table.guest] {
        let ben = machine.world.entities().make_ref(machine.character_of(BEN));
        let game = game(machine);
        assert_eq!(game.uses, vec![ben; 120]);
        assert_eq!((game.starts.len(), game.cancels.len()), (120, 0));
    }
}

/// Who used the thing on each machine, when each person holds the key from the frame on.
fn hold_from(interactable: &str, ann_frame: u32, ben_frame: u32) -> GameTable {
    let disk = Disk::with_thing(interactable);
    let mut table = disk.table();
    table.wait_for_both_characters();
    table.frames(40);
    for frame in 0..200 {
        if frame == ann_frame {
            table.host.key = E;
        }
        if frame == ben_frame {
            table.guest.key = E;
        }
        table.frames(1);
    }
    table
}

const CHEST: &str =
    r#"{"actions": [{"action": "search", "duration_sec": 1.0, "stays_occupied": true}]}"#;
const SEAT: &str = r#"{"actions": [{"action": "sit", "stays_occupied": true}]}"#;

#[test]
fn who_starts_first_gets_it_on_every_machine() {
    for (ann_frame, ben_frame, winner) in [(20, 0, BEN), (0, 20, ANN)] {
        let table = hold_from(CHEST, ann_frame, ben_frame);
        for machine in [&table.host, &table.guest] {
            let entities = machine.world.entities();
            let winner = entities.make_ref(machine.character_of(winner));
            assert_eq!(game(machine).uses, [winner]);
            let chest = machine.world.find_by_name("Gate").unwrap();
            let users = &machine.world.expect::<InteractableRuntime>(chest).users;
            assert!(users.len() == 1 && users[0].user == winner && users[0].stays);
        }
    }
}

#[test]
fn when_both_sit_down_at_once_the_guest_only_starts_and_is_refused() {
    let table = hold_from(SEAT, 0, 0);
    let ann = |machine: &GameMachine| machine.world.entities().make_ref(machine.character_of(ANN));
    assert_eq!(game(&table.host).uses, [ann(&table.host)]);
    let guest = game(&table.guest);
    assert_eq!(guest.uses, [ann(&table.guest)]);
    assert_eq!((guest.starts.len(), guest.cancels.len()), (2, 1));
    assert_ne!(guest.cancels, guest.uses);
}

#[test]
fn a_guest_who_lets_go_or_leaves_frees_the_thing_and_one_who_stands_up_too() {
    let users_of = |machine: &GameMachine| {
        let thing = machine.world.find_by_name("Gate").unwrap();
        let runtime = machine.world.expect::<InteractableRuntime>(thing);
        runtime.users.len()
    };
    for leaves in [false, true] {
        let disk = Disk::with_thing(CHEST);
        let mut table = disk.table();
        table.wait_for_both_characters();
        table.frames(40);
        table.guest.key = E;
        table.frames(20);
        assert_eq!(users_of(&table.host), 1);
        table.guest.key = None;
        if leaves {
            table.end_guest();
            table.frames_of_host(60);
        } else {
            table.frames(20);
            assert_eq!(game(&table.guest).cancels.len(), 1);
        }
        assert_eq!(users_of(&table.host), 0);
        assert_eq!(game(&table.host).cancels.len(), 1);
        assert_eq!(game(&table.host).uses, []);
    }

    let mut table = hold_from(SEAT, 1000, 0);
    assert_eq!(users_of(&table.host), 1);
    let ben = table.guest.character_of(BEN);
    let ben = table.guest.world.entities().make_ref(ben);
    let world = &mut table.guest.world;
    world.send_request(InteractionReleaseRequest { interactor: ben });
    table.frames(20);
    assert_eq!(users_of(&table.host), 0);
    assert_eq!(users_of(&table.guest), 0);
}

#[test]
fn everybody_sees_how_far_each_one_is_with_an_action() {
    for person in [ANN, BEN] {
        let disk = Disk::with_thing(CHEST);
        let mut table = disk.table();
        table.wait_for_both_characters();
        table.frames(40);
        let worker = if person == ANN {
            &mut table.host
        } else {
            &mut table.guest
        };
        worker.key = E;
        table.frames(30);
        for machine in [&table.host, &table.guest] {
            let character = machine.character_of(person);
            let focus = machine.world.expect::<InteractorRuntime>(character);
            let done = focus.progress_fraction();
            assert!((0.2..0.6).contains(&done), "{done}");
        }
    }
}

#[test]
fn a_guest_who_goes_on_alone_leaves_nothing_in_use() {
    for lets_go in [false, true] {
        let disk = Disk::with_thing(CHEST);
        let mut table = disk.table();
        table.wait_for_both_characters();
        table.frames(40);
        table.guest.key = E;
        table.frames(20);
        table.guest.world.send_request(LeaveGameRequest {});
        if lets_go {
            table.guest.key = None;
        }
        table.frames(120);
        let chest = table.guest.world.find_by_name("Gate").unwrap();
        let runtime = table.guest.world.expect::<InteractableRuntime>(chest);
        let stays: Vec<_> = runtime.users.iter().map(|item| item.stays).collect();
        assert_eq!(stays, vec![true; usize::from(!lets_go)]);
    }
}

#[test]
fn a_guest_who_comes_back_steers_the_character_they_left() {
    let disk = Disk::new();
    let mut table = disk.table();
    table.wait_for_both_characters();
    table.frames(20);
    table.guest.stick = Vec2::new(1.0, 0.0);
    table.frames(60);
    let hero = table.host.character_of(BEN);

    table.end_guest();
    table.frames_of_host(60);
    assert!(!table.host.player_of(BEN).unwrap().connected);
    table.frames_of_host(60);
    let left = table.host.place_of(BEN);
    table.frames_of_host(30);
    assert!(table.host.place_of(BEN).distance_to(left) < 0.01);
    assert!(left.x > 4.0);
    assert!(!table.host.world.is_steered_elsewhere(hero));

    table.join_again(disk.guest("again"));
    table.frames_until("Ben is back", |table| {
        let connected = |player: plana_gameplay::player::Player| player.connected;
        table.host.player_of(BEN).is_some_and(connected) && table.guest.has_both_characters()
    });
    table.frames(20);
    assert_eq!(table.host.character_of(BEN), hero);
    assert!(table.guest.place_of(BEN).distance_to(left) < 0.02);
    table.guest.stick = Vec2::new(-1.0, 0.0);
    table.frames(90);
    assert!(table.host.place_of(BEN).x < left.x - 1.0);
}

#[test]
fn everyone_plays_the_scene_the_host_chooses() {
    let disk = Disk::new();
    let mut table = disk.table();
    table.wait_for_both_characters();

    let arena = || SceneLoadRequest {
        path: Some(ScenePath::from_text(ARENA)),
        ..SceneLoadRequest::default()
    };
    table.guest.world.send_request(arena());
    table.frames(30);
    assert_eq!(table.guest.scene_path(), Some(FIELD));
    assert_eq!(table.host.scene_path(), Some(FIELD));

    table.host.world.send_request(arena());
    table.frames_until("both are in the arena", |table| {
        table.guest.scene_path() == Some(ARENA) && table.guest.has_both_characters()
    });
    assert!(table.host.has_both_characters());

    table.guest.world.send_request(LeaveGameRequest {});
    table.frames(30);
    let left = table.guest.multiplayer();
    assert_eq!(left.state, MultiplayerState::Offline);
    assert_eq!(left.end_reason, StringId::named("Left"));
    assert!(table.guest.world.entities().is_host());
    let before = table.guest.place_of(BEN).x;
    table.guest.stick = Vec2::new(1.0, 0.0);
    table.frames(60);
    assert!(table.guest.place_of(BEN).x > before + 0.5);
    assert_eq!(table.host.state(), MultiplayerState::Hosting);
}

#[test]
fn a_machine_that_still_loads_the_scene_stays_in_the_game_and_catches_up() {
    const YARD: &str = "game://scenes/yard.scene.json";
    let disk = Disk::new();
    let game = disk.0.path().join("game");
    cook_model(&game, "lookdev_kit", "game://models/kit.gltf");
    let furniture = json_object! {
        "Transform": Json::object(),
        "Mesh": json_object! { "mesh_asset_path": "game://models/kit.gltf/mesh_Pedestal" },
    };
    let mut yard = Json::parse(FIELD_SCENE.as_bytes()).unwrap();
    let mut entities = yard["entities"].clone();
    entities.push(json_object! {
        "uuid": "00000000-0000-4000-8000-00000000000f", "name": "Chair", "components": furniture,
    });
    yard.set("entities", entities);
    write(&game, "scenes/yard.scene.json", &yard);

    let in_real_time = |machine, scene, person| {
        let mut config = disk.config(machine, scene);
        config.files.content_root = Some(engine_content());
        config.headless_clock = HeadlessClock::RealTime;
        GameMachine::new(Box::new(FieldGame), person, config)
    };
    let host = in_real_time("host", Some(FIELD), ANN);
    let mut table = GameTable::new(host, in_real_time("guest", None, BEN));
    let frame = |table: &mut GameTable| {
        std::thread::sleep(Duration::from_secs_f64(1.0 / 60.0));
        table.frames(1);
    };
    let have_characters =
        |table: &GameTable| table.host.has_both_characters() && table.guest.has_both_characters();
    for _ in 0..3600 {
        frame(&mut table);
        if have_characters(&table) {
            break;
        }
    }

    // The guest waits this long between the first tick of the next scene and its second.
    let shows_at_once = json_object! { "show_after_sec": 0.0, "min_shown_sec": 1.0 };
    table
        .guest
        .patch_tuning("loading_screen", &shows_at_once)
        .unwrap();
    table.host.world.send_request(SceneLoadRequest {
        path: Some(ScenePath::from_text(YARD)),
        ..SceneLoadRequest::default()
    });
    let mut held_frames = 0;
    let is_in_yard = (0..3600).any(|_| {
        frame(&mut table);
        let is_there = table.guest.scene_path() == Some(YARD);
        let waits = table.guest.scene_load_progress().stage != SceneStage::Shown;
        held_frames += u32::from(is_there && waits);
        is_there && !waits && have_characters(&table)
    });
    assert!(is_in_yard);
    assert!(held_frames > 0);

    let mut walk = |host: Vec2, guest: Vec2| {
        (table.host.stick, table.guest.stick) = (host, guest);
        for _ in 0..60 {
            frame(&mut table);
            assert_eq!(table.host.state(), MultiplayerState::Hosting);
            assert_eq!(table.guest.state(), MultiplayerState::Joined);
        }
    };
    walk(Vec2::ZERO, Vec2::ZERO);
    walk(Vec2::ZERO, Vec2::new(1.0, 0.0));
    walk(Vec2::ZERO, Vec2::ZERO);
    walk(Vec2::new(0.0, 1.0), Vec2::ZERO);
    walk(Vec2::ZERO, Vec2::ZERO);
    let (host, guest) = (&table.host, &table.guest);
    assert!(guest.place_of(BEN).x > 4.0);
    assert!(host.place_of(BEN).distance_to(guest.place_of(BEN)) < 0.02);
    assert!(host.place_of(ANN).z < -0.8);
    assert!(host.place_of(ANN).distance_to(guest.place_of(ANN)) < 0.02);
}

#[test]
fn a_joined_machine_that_opens_another_scene_leaves_the_game() {
    let disk = Disk::new();
    let mut table = disk.table();
    table.wait_for_both_characters();
    table.guest.load_scene(ARENA).unwrap();
    assert_eq!(table.guest.state(), MultiplayerState::Offline);
    table.frames(60);
    assert_eq!(table.guest.scene_path(), Some(ARENA));
    assert!(table.guest.find_character(BEN).is_some());
    assert_eq!(table.host.scene_path(), Some(FIELD));
}

#[test]
fn stopping_the_play_or_opening_an_empty_scene_ends_the_game_of_all() {
    let stop = |host: &mut GameMachine| assert!(host.stop_play().unwrap().is_some());
    let open_empty = |host: &mut GameMachine| host.open_empty_scene("empty").unwrap();
    for end in [stop, open_empty] {
        let disk = Disk::new();
        let mut table = disk.table();
        table.wait_for_both_characters();
        end(&mut table.host);
        assert_eq!(table.host.state(), MultiplayerState::Offline);
        table.frames(60);
        assert_eq!(table.guest.state(), MultiplayerState::Offline);
    }
}

#[test]
fn a_joined_machine_that_saves_or_loads_is_told_that_the_host_does_it() {
    let disk = Disk::new();
    let mut table = disk.table();
    table.wait_for_both_characters();
    let slot = StringId::new("slot");
    table.guest.world.send_request(SaveGameRequest { slot });
    table.guest.world.send_request(LoadGameRequest { slot });
    let mut answers: Vec<SaveSlotResultMessage> = Vec::new();
    for _ in 0..30 {
        table.frames(1);
        answers.extend_from_slice(table.guest.world.messages());
    }
    let operations: Vec<_> = answers.iter().map(|answer| answer.operation).collect();
    assert_eq!(
        operations,
        [SaveSlotOperation::Save, SaveSlotOperation::Load]
    );
    for answer in answers {
        assert_eq!(answer.slot, slot);
        assert!(answer.error.unwrap().contains("host"));
    }
}

#[test]
fn no_replay_starts_in_a_game_of_several_machines() {
    let disk = Disk::new();
    let mut table = disk.table();
    table.wait_for_both_characters();
    let recording = table.host.build_replay().unwrap();
    let error = table.host.start_replay(&recording, None).err().unwrap();
    assert!(error.message.contains("leave the multiplayer game"));
    table.frames(10);
    assert_eq!(enemies(&table.host), enemies(&table.guest));
}
