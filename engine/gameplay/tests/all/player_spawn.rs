use std::rc::Rc;

use log::Level;
use plana_core::asset_path::PrefabPath;
use plana_core::files::MemoryFiles;
use plana_core::json::Json;
use plana_core::logging::capture;
use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::player::{Player, begin_player_join};
use plana_gameplay::player_spawn::{PlayerSpawns, PlayerStart};
use plana_physics::components::Collider;
use plana_world::components::Transform;
use plana_world::entity::EntityId;
use plana_world::world::World;
use plana_world::world::params::ResMut;
use plana_world::{Reflect, Resource};

use crate::Session;

const HERO: &str = r#"{"schema_version": 5, "entities": [
    {"uuid": "11111111-1111-4111-8111-111111111111", "name": "Hero", "components": {"Transform": {}}}]}"#;

fn hero() -> PrefabPath {
    PrefabPath::from_text("game://prefabs/hero.prefab.json")
}

/// Test game resource: who joined
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct Joins {
    count: u32,
}

fn give_heroes(mut spawns: PlayerSpawns, mut joins: ResMut<Joins>) {
    for player in spawns.joining() {
        spawns.spawn_at_start(player, &hero());
        joins.count += 1;
    }
}

struct HeroGame;
impl Game for HeroGame {
    fn name(&self) -> &'static str {
        "hero_game"
    }
    fn register_types(&self, types: &mut GameTypes) {
        types.resource::<Joins>();
    }
    fn add_systems(&self, systems: &mut GameSystems) {
        systems.on_player_joined(give_heroes);
    }
}

fn arena() -> Session {
    let mut session = Session::new(&HeroGame);
    let files = MemoryFiles::default();
    let file = Json::parse(HERO.as_bytes()).unwrap();
    files.set(hero().as_str(), file.to_canonical_text());
    session.world.prefabs.files = Some(Rc::new(files));
    session
}
fn at(x: f64, z: f64) -> Transform {
    Transform {
        position: WorldPosition::new(x, 0.0, z),
        ..Transform::default()
    }
}
fn add_start(world: &mut World, place: Transform) {
    let start = world.spawn("Start");
    world.insert(start, place);
    world.insert(start, PlayerStart {});
}
fn join(world: &mut World) -> EntityId {
    let player = world.spawn("Player");
    world.insert(player, Player::default());
    begin_player_join(world, player);
    player
}
fn add_player_at(world: &mut World, x: f64, z: f64) -> EntityId {
    let character = world.spawn("Character");
    world.insert(character, at(x, z));
    let controlled = world.entities().make_ref(character);
    let player = world.spawn("Player");
    world.insert(
        player,
        Player {
            controlled: Some(controlled),
            ..Player::default()
        },
    );
    character
}
fn free_start(world: &mut World) -> Option<f64> {
    let new_player = world.spawn("New player");
    let spawns = world.split::<PlayerSpawns>();
    spawns
        .find_free_start(new_player)
        .map(|start| start.position.x)
}
fn character_of(world: &World, player: EntityId) -> Option<EntityId> {
    world
        .entities()
        .resolve(&world.expect::<Player>(player).controlled)
}

#[test]
fn the_first_start_no_character_stands_on_is_free() {
    let mut session = arena();
    let world = &mut session.world;
    assert_eq!(free_start(world), None);
    add_start(world, at(0.0, 0.0));
    add_start(world, at(5.0, 0.0));
    assert_eq!(free_start(world), Some(0.0));

    let other = add_player_at(world, 0.3, 0.0);
    assert_eq!(free_start(world), Some(5.0));
    world.despawn(other);
    assert_eq!(free_start(world), Some(0.0));

    add_player_at(world, 0.0, 0.5);
    add_player_at(world, 5.0, 0.5);
    let (free, logged) = capture(|| free_start(world));
    assert_eq!(
        free,
        Some(0.0),
        "without ground beside it the start has to do"
    );
    assert!(
        matches!(&logged[..], [(Level::Warn, text)] if text.contains("fewer PlayerStarts")),
        "{logged:?}"
    );
}

#[test]
fn more_players_than_starts_stand_beside_each_other_but_not_behind_a_wall() {
    let mut session = arena();
    let world = &mut session.world;
    add_start(world, at(0.0, 0.0));
    let mut add_box = |name: &str, place: Transform, half_extents_m| {
        let entity = world.spawn(name);
        world.insert(entity, place);
        let collider = Collider {
            half_extents_m,
            ..Collider::default()
        };
        world.insert(entity, collider);
    };
    let mut floor = at(0.0, 0.0);
    floor.position.y = -0.5;
    add_box("Floor", floor, Vec3::new(20.0, 0.5, 20.0));
    add_box("Wall", at(0.0, -0.8), Vec3::new(20.0, 3.0, 0.1));
    session.tick();
    let players: Vec<_> = (0..4).map(|_| join(&mut session.world)).collect();
    session.tick();
    let places: Vec<_> = players
        .iter()
        .map(|&player| {
            let character = character_of(&session.world, player).expect("a character");
            session.world.expect::<Transform>(character).position
        })
        .collect();
    for (index, place) in places.iter().enumerate() {
        assert!(place.z > -0.5, "{place:?} is behind the wall");
        for other in &places[..index] {
            assert!(place.distance_to(*other) >= 0.9, "{places:?}");
        }
    }
}

#[test]
fn a_joining_player_gets_a_character_on_the_free_start_that_faces_its_way() {
    let mut session = arena();
    let turned = Quat::from_axis_angle(Vec3::Y, 90_f32.to_radians());
    let start = Transform {
        rotation: turned,
        ..at(4.0, 2.0)
    };
    add_start(&mut session.world, start);
    let player = join(&mut session.world);
    session.tick();
    let world = &session.world;
    let character = character_of(world, player).expect("a character");
    let place = world.expect::<Transform>(character);
    assert!(
        place
            .position
            .distance_to(WorldPosition::new(4.0, 0.0, 2.0))
            < 1e-6
    );
    assert!((place.rotation.dot(turned).abs() - 1.0).abs() < 1e-5);
}

#[test]
fn players_who_join_in_one_tick_start_on_different_starts() {
    let mut session = arena();
    for x in [0.0, 5.0, 10.0] {
        add_start(&mut session.world, at(x, 0.0));
    }
    let players: Vec<_> = (0..3).map(|_| join(&mut session.world)).collect();
    session.tick();
    let world = &session.world;
    let mut stood_at: Vec<_> = players
        .iter()
        .map(|&player| character_of(world, player).expect("a character"))
        .map(|character| world.expect::<Transform>(character).position.x)
        .collect();
    stood_at.sort_by(f64::total_cmp);
    assert_eq!(stood_at, [0.0, 5.0, 10.0]);
}

#[test]
fn a_join_runs_once_and_waits_while_tools_pause() {
    let mut session = arena();
    let joins = |session: &Session| session.world.resource::<Joins>().unwrap().count;
    session.paused_by_tools = true;
    let player = join(&mut session.world);
    session.ticks(3);
    assert_eq!(joins(&session), 0);
    session.paused_by_tools = false;
    session.ticks(3);
    assert_eq!(joins(&session), 1);
    assert_eq!(character_of(&session.world, player), None);
}

#[test]
fn a_player_who_died_at_the_only_start_comes_back_there() {
    let mut session = arena();
    add_start(&mut session.world, at(0.0, 0.0));
    let player = join(&mut session.world);
    session.tick();
    let first = character_of(&session.world, player).expect("a character");
    let mut spawns = session.world.split::<PlayerSpawns>();
    spawns.spawn_at_start(player, &hero());
    session.world.despawn(first);
    session.ticks(2);
    let second = character_of(&session.world, player).expect("a new character");
    assert_ne!(second, first);
}
