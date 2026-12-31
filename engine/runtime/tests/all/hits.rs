//! Who decides about a hit when two machines see the same thing at different places.

use plana_core::input::KeyCode;
use plana_core::math::{Vec2, Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::hits::{HitMessage, HitRequest};
use plana_gameplay::player::{PlayerInputs, Players};
use plana_gameplay::player_character_input::PlayerCharacters;
use plana_gameplay::player_spawn::PlayerSpawns;
use plana_input::{InputActions, InputAxes};
use plana_net::LineConditions;
use plana_playtest::multiplayer::{ANN, BEN, GameMachine, GameTable};
use plana_world::components::Transform;
use plana_world::entity::{EntityId, EntityRef};
use plana_world::query::Query;
use plana_world::system::SystemStage::{Gameplay, Input, PrePhysics};
use plana_world::time::FixedTime;
use plana_world::world::params::{MessageWriter, Messages, Res, ResMut, Sender};
use plana_world::world::{Entities, Message, SharedBy};
use plana_world::{Component, Reflect, Resource};

use crate::multiplayer::{Disk, FIELD, prefab};

const FULL_HEALTH: f32 = 100.0;
const DRONE_SPEED_MPS: f64 = 6.0;
const BLOW_REACH_M: f32 = 2.0;

/// Test drone that flies from side to side and hits who stands near it
#[derive(Clone, Debug, Reflect, Component)]
struct Drone {
    #[field(default = FULL_HEALTH, replicated)]
    health: f32,
    flies: bool,
}

/// Test game resource
#[derive(Clone, Debug, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct Fight {
    #[field(default = FULL_HEALTH, replicated)]
    health_of_ben: f32,
    shots_here: u32,
    hits: Vec<EntityRef>,
    /// The test asks for a blow of the drone.
    strikes: bool,
}

/// The drone begins a blow
#[derive(Clone, Debug, Reflect)]
struct BlowMessage {
    #[field(replicated)]
    drone: EntityRef,
}
impl Message for BlowMessage {
    const SHARED_BY: SharedBy<Self> = SharedBy::Host;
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

fn spawn_heroes(mut spawns: PlayerSpawns) {
    for player in spawns.joining() {
        spawns.spawn_at_start(player, &prefab("hero"));
    }
}
fn control_characters(mut characters: PlayerCharacters) {
    for (input, mut character) in characters.iter_mut() {
        character.walk(input.axis_2d(InputAxis::Move));
    }
}

fn fly(mut drones: Query<(&Drone, &mut Transform)>, time: Res<FixedTime>) {
    for (drone, mut place) in &mut drones {
        if drone.flies {
            let way_m = time.game_sec * DRONE_SPEED_MPS;
            place.edit(|place| place.position.x = (way_m % 20.0 - 10.0).abs() - 5.0);
        }
    }
}

/// Everybody aims without fault at what their screen shows.
fn shoot(
    entities: &Entities,
    players: Players,
    inputs: Res<PlayerInputs>,
    places: Query<(EntityId, &Transform)>,
    drones: Query<(&Drone, &Transform)>,
    mut fight: ResMut<Fight>,
    mut shots: Sender<HitRequest>,
) {
    for (_, player) in players.iter() {
        let input = inputs.for_player(player);
        let Some(character) = players.controlled_by(player) else {
            continue;
        };
        if player.slot.is_none() || !input.was_action_pressed(InputAction::Interact) {
            continue;
        }
        let (_, place) = places.get(character).unwrap();
        let origin = place.position.translated(Vec3::Y * 1.5);
        for (_, drone) in &drones {
            fight.shots_here += 1;
            shots.send(HitRequest {
                attacker: entities.make_ref(character),
                attack: StringId::new("shot"),
                origin,
                direction: drone.position.offset_from(origin).as_vec3(),
                ..HitRequest::default()
            });
        }
    }
}

fn begin_blows(
    entities: &Entities,
    drones: Query<(EntityId, &Drone)>,
    mut fight: ResMut<Fight>,
    mut blows: MessageWriter<BlowMessage>,
) {
    if std::mem::take(&mut fight.strikes) {
        for (drone, _) in &drones {
            let drone = entities.make_ref(drone);
            blows.write(BlowMessage { drone });
        }
    }
}
/// On every machine, from where the drone is there.
fn strike(
    entities: &Entities,
    blows: Messages<BlowMessage>,
    places: Query<&Transform>,
    mut hits: Sender<HitRequest>,
) {
    for blow in blows.iter() {
        let place = entities
            .resolve(&blow.drone)
            .and_then(|drone| places.get(drone));
        hits.send(HitRequest {
            attacker: blow.drone,
            attack: StringId::new("blow"),
            origin: place.unwrap().position,
            direction: Vec3::X,
            distance_m: BLOW_REACH_M,
            radius_m: 0.4,
            goes_through: false,
        });
    }
}

fn hurt(
    entities: &Entities,
    hits: Messages<HitMessage>,
    mut drones: Query<&mut Drone>,
    mut fight: ResMut<Fight>,
) {
    for hit in hits.iter() {
        fight.hits.push(hit.target);
        let target = entities.resolve(&hit.target);
        if let Some(drone) = target.and_then(|target| drones.get_mut(target)) {
            drone.health -= 1.0;
        } else if hit.attack.text() == "blow" {
            fight.health_of_ben -= 10.0;
        }
    }
}

struct FightGame;
impl Game for FightGame {
    fn name(&self) -> &'static str {
        "field"
    }
    fn register_types(&self, types: &mut GameTypes) {
        types.input_actions::<InputAction>();
        types.input_axes::<InputAxis>();
        types.resource::<Fight>();
        types.component::<Drone>();
        types.message::<BlowMessage>();
    }
    fn add_systems(&self, systems: &mut GameSystems) {
        systems.add(Input, control_characters);
        systems.on_player_joined(spawn_heroes);
        systems.add(Gameplay, shoot);
        systems.add(PrePhysics, fly);
        systems.add(Gameplay, begin_blows).after("field.shoot");
        systems.add(Gameplay, strike);
        systems.add(Gameplay, hurt).after("field.begin_blows");
    }
}

/// Everything takes 100 ms there and back, on top of the line of the table.
fn table(drone: &str) -> (Disk, GameTable) {
    let disk = Disk::with_things(&format!(
        r#"{{"uuid": "00000000-0000-4000-8000-0000000000d1", "name": "Drone", "components": {drone}}}"#
    ));
    let host = GameMachine::new(Box::new(FightGame), ANN, disk.config("host", Some(FIELD)));
    let guest = GameMachine::new(Box::new(FightGame), BEN, disk.config("guest", None));
    let mut table = GameTable::new(host, guest);
    for machine in [&mut table.host, &mut table.guest] {
        machine.set_line_conditions(LineConditions {
            latency_sec: 0.05,
            loss_rate: 0.05,
            ..LineConditions::default()
        });
    }
    table.wait_for_both_characters();
    table.frames(60);
    (disk, table)
}

fn fight(machine: &GameMachine) -> &Fight {
    machine.world.resource().unwrap()
}
fn drone(machine: &GameMachine) -> &Drone {
    machine
        .world
        .expect(machine.world.find_by_name("Drone").unwrap())
}

#[test]
fn every_hit_on_the_screen_of_the_shooter_counts_and_health_is_the_same_everywhere() {
    let (_disk, mut table) = table(
        r#"{"Transform": {"position": [0.0, 4.0, -12.0]}, "Replicated": {}, "Drone": {"flies": true},
            "Collider": {"shape": "Sphere", "radius_m": 0.3}, "RigidBody": {"motion_kind": "Kinematic"}}"#,
    );
    let mut most_apart_m: f64 = 0.0;
    for _ in 0..40 {
        let places = [&table.host, &table.guest].map(|machine| machine.place_named("Drone"));
        most_apart_m = most_apart_m.max(places[0].distance_to(places[1]));
        table.guest.key = Some(KeyCode::KeyE);
        table.frames(1);
        table.guest.key = None;
        table.frames(5);
    }
    // The host sees the drone well outside the place that the guest shot at.
    assert!(most_apart_m > 0.6, "{most_apart_m}");
    table.frames(60);
    assert_eq!(fight(&table.guest).shots_here, 40);
    for machine in [&table.host, &table.guest] {
        assert_eq!(fight(machine).hits.len(), 40);
        assert!((drone(machine).health - (FULL_HEALTH - 40.0)).abs() < 1.0e-3);
    }
}

#[test]
fn an_enemy_hits_a_player_only_where_that_player_sees_it() {
    let (_disk, mut table) = table(
        r#"{"Transform": {"position": [1.0, 1.0, 0.0]}, "Drone": {},
            "Collider": {"shape": "Sphere", "radius_m": 0.3}, "RigidBody": {"motion_kind": "Kinematic"}}"#,
    );
    let strike = |table: &mut GameTable| {
        let fight = table.host.world.resource_mut::<Fight>();
        fight.unwrap().strikes = true;
        table.frames(1);
    };
    let healths = |table: &GameTable| {
        [&table.host, &table.guest].map(|machine| fight(machine).health_of_ben as i32)
    };
    strike(&mut table);
    table.frames(60);
    assert_eq!(healths(&table), [90, 90]);
    assert_eq!(fight(&table.host).hits.len(), 1);

    // Ben runs; his own screen shows him out of reach while the host still sees him in it.
    let reach_x = 1.0 + f64::from(BLOW_REACH_M) + 0.4 + 0.5;
    table.guest.stick = Vec2::new(1.0, 0.0);
    table.frames_until("Ben is out of reach on his screen", |table| {
        table.guest.place_of(BEN).x > reach_x
    });
    let seen_by_host: WorldPosition = table.host.place_of(BEN);
    assert!(seen_by_host.x < reach_x - 0.2, "{seen_by_host:?}");
    strike(&mut table);
    table.frames(60);
    assert_eq!(healths(&table), [90, 90]);
}
