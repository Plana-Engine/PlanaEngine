use plana_core::error::{ErrorCode, Result};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::reflect::FieldFilter;
use plana_core::uuid::Uuid;
use plana_gameplay::game::GameTypes;
use plana_gameplay::game_state::GameState;
use plana_gameplay::kinematic_mover::KinematicMoverRuntime;
use plana_gameplay::player::Player;
use plana_gameplay::save_game::{
    FastRestartRun, SaveContents, SaveScope, SaveSlotItem, SaveSlotOperation,
    SaveSlotResultMessage, SaveSlots, SaveSlotsUpdateRequest, Saved, fast_restart_to_json,
    save_game_from_json, save_game_from_json_with, save_game_to_json, save_slot_path,
    slot_of_save_file,
};
use plana_physics::character::CharacterMovement;
use plana_world::components::{ChildOf, Transform};
use plana_world::world::World;
use plana_world::{Component, NamedEnum, Reflect, Resource};

use crate::{EmptyGame, Session, id};

const SCENE: &str = "engine://scenes/default_sandbox.scene.json";

#[derive(Clone, Copy, Debug, Default, PartialEq, NamedEnum)]
enum Flow {
    #[default]
    Title,
    Playing,
}

/// Test game resource: keys found and doors opened
#[derive(Clone, Debug, PartialEq, Reflect, Resource)]
#[resource(on_scene_load = Reset)]
struct Progress {
    keys_found: u32,
    cellar_door_open: bool,
}

/// One component in two builds of a game: the same name, other fields.
mod first_build {
    use super::*;
    /// Test door
    #[derive(Clone, Debug, Reflect, Component)]
    pub struct Door {
        pub is_open: bool,
        pub angle_deg: f32,
        pub code: i32,
    }
}
mod second_build {
    use super::*;
    /// Test door
    #[derive(Clone, Debug, Reflect, Component)]
    pub struct Door {
        pub is_open: bool,
        #[field(default = "none".to_owned())]
        pub code: String,
        #[field(default = 2.0)]
        pub speed_mps: f32,
    }
}

fn game_world() -> World {
    let mut world = World::new(1);
    plana_gameplay::register_types(&mut world);
    let mut types = GameTypes::new(&mut world);
    types.states(Flow::Title);
    types.resource::<Progress>();
    world
}
fn progress(world: &World) -> &Progress {
    world.resource().unwrap()
}
fn read(root: Json, world: &World) -> Result<SaveContents> {
    save_game_from_json(root, world, SaveScope::Game)
}
fn valid() -> Json {
    json_object! {
        "SchemaVersion": 1,
        "Scene": SCENE,
        "GameState": "Playing",
        "GameResources": json_object! {
            "Progress": json_object! {"KeysFound": 2, "CellarDoorOpen": true},
        },
    }
}
fn with(change: impl FnOnce(&mut Json)) -> Json {
    let mut root = valid();
    change(&mut root);
    root
}
#[track_caller]
fn refused(root: Json, code: ErrorCode, text: &str) {
    let world = game_world();
    let error = read(root, &world).err().expect("must be refused");
    assert_eq!(error.code, code, "{}", error.message);
    assert!(error.message.contains(text), "{}", error.message);
}

#[test]
fn a_slot_name_is_a_portable_file_name() {
    assert_eq!(
        save_slot_path(id("slot_2-b")).unwrap(),
        "save://slot_2-b.save.json"
    );
    for bad in [
        "",
        "Slot1",
        "../escape",
        "a/b",
        "a b",
        "slot.json",
        &"a".repeat(65),
    ] {
        let error = save_slot_path(id(bad)).expect_err(bad);
        assert_eq!(error.code, ErrorCode::InvalidData);
    }
    assert_eq!(slot_of_save_file("save://auto.save.json"), Some(id("auto")));
    assert_eq!(slot_of_save_file("save://settings.json"), None);
    assert_eq!(slot_of_save_file("save://Bad Slot.save.json"), None);
}

#[test]
fn a_save_is_checked_against_the_game_before_anything_changes() {
    let mut world = game_world();
    world.resource_mut::<Progress>().unwrap().keys_found = 4;
    let contents = read(valid(), &world).unwrap();
    assert_eq!(contents.scene.as_deref(), Some(SCENE));
    assert_eq!(contents.game_state, Some(id("Playing")));
    assert_eq!(progress(&world).keys_found, 4);
    for set in contents.game_resources {
        set(&mut world);
    }
    assert_eq!(
        *progress(&world),
        Progress {
            keys_found: 2,
            cellar_door_open: true
        }
    );
}

#[test]
fn a_save_that_does_not_fit_the_game_says_why() {
    use ErrorCode::{InvalidData, Unsupported};
    refused(with(|root| root.set("SchemaVersion", 99)), Unsupported, "");
    refused(
        with(|root| root.set("GameState", "Credits")),
        InvalidData,
        "'Credits' is not a state of this game",
    );
    refused(
        with(|root| root["GameResources"].set("Inventory", Json::object())),
        InvalidData,
        "'Inventory' is not a game resource",
    );
    refused(
        with(|root| {
            let progress = &mut root["GameResources"]["Progress"];
            progress.set("KeysFound", "two");
        }),
        InvalidData,
        "KeysFound",
    );
    refused(
        with(|root| root.set("Scene", "scenes/house.json")),
        InvalidData,
        "save.Scene",
    );
    refused(
        with(|root| root.set("Checksum", 1)),
        InvalidData,
        "Checksum",
    );
    refused(
        with(|root| root.set("Scope", "FastRestart")),
        InvalidData,
        "expected a Game file",
    );
    let player = json_object! {"Slot": 0, "Controlled": "00000000-0000-4000-8000-00000000000c"};
    refused(
        with(|root| root.set("Players", vec![player])),
        InvalidData,
        "is not a saved entity",
    );
}

#[test]
fn an_old_save_is_upgraded_before_it_is_checked() {
    let world = game_world();
    let rename: plana_core::schema_upgrade::SchemaUpgradeStep = |root| {
        let scene = root["Level"].clone();
        root.set("Scene", scene);
        root.remove("Level");
        Ok(())
    };
    let old = with(|root| {
        root.remove("Scene");
        root.set("Level", SCENE);
    });
    let contents = save_game_from_json_with(old, &world, SaveScope::Game, &[rename]).unwrap();
    assert_eq!(contents.scene.as_deref(), Some(SCENE));
}

#[test]
fn a_save_of_the_first_version_keeps_its_movers() {
    let mut world = game_world();
    let door = world.spawn("Door");
    let uuid = world.entities().uuid(door).unwrap().to_string();
    let mover = json_object! {
        "RestPosition": vec![1.0, 0.0, 0.0], "RestRotation": vec![0.0, 90.0, 0.0],
        "LeftPosition": vec![1.0, 2.0, 0.0], "LeftRotation": vec![0.0, 90.0, 0.0],
        "FromPosition": vec![1.0, 0.0, 0.0], "FromRotation": vec![0.0, 90.0, 0.0],
        "ToPosition": vec![1.0, 4.0, 0.0], "ToRotation": vec![0.0, 90.0, 0.0],
        "MoveProgressFraction": 0.5, "Moving": true, "HasRest": true,
    };
    let read = |mover: Json| {
        let entity = json_object! {
            "Uuid": uuid.as_str(),
            "Components": json_object! { "KinematicMoverRuntime": mover },
        };
        let save = json_object! {
            "SchemaVersion": 1, "Scene": SCENE, "Entities": vec![entity], "UuidCounter": 1,
        };
        let contents = save_game_from_json(save, &world, SaveScope::Game).unwrap();
        let state = &contents.entities[0].engine_state["KinematicMoverRuntime"];
        let mut mover = KinematicMoverRuntime::default();
        mover.patch(state, FieldFilter::All).unwrap();
        mover
    };
    let read_mover = read(mover.clone());
    let stand = read_mover.stand.unwrap();
    assert_eq!((stand.rest.position.y, stand.left.position.y), (0.0, 2.0));
    let under_way = read_mover.under_way.unwrap();
    assert_eq!(under_way.to.position.y, 4.0);
    assert_eq!(under_way.progress_fraction, 0.5);

    let mut resting = mover;
    resting.set("Moving", false);
    assert!(read(resting).under_way.is_none());
}

#[test]
fn a_save_of_the_second_version_keeps_its_characters() {
    let mut world = game_world();
    world.register::<CharacterMovement>();
    let hero = json_object! {
        "Uuid": "00000000-0000-4000-8000-00000000000c",
        "Components": json_object! {
            "Transform": Json::object(),
            "CharacterController": json_object! { "WalkSpeedMps": 2.5 },
        },
    };
    let save = json_object! {
        "SchemaVersion": 2, "Scene": SCENE, "Entities": vec![hero], "UuidCounter": 1,
    };
    let contents = read(save, &world).unwrap();
    let movement = &contents.entities[0].components["CharacterMovement"];
    assert_eq!(movement["WalkSpeedMps"].as_f64(), Some(2.5));
}

#[test]
fn a_save_holds_marked_entities_with_their_children_and_who_steers_them() {
    let mut world = game_world();
    let hero = world.spawn("Hero");
    world.insert(hero, Transform::default());
    world.insert(hero, Saved {});
    let hat = world.spawn("Hat");
    let link = ChildOf {
        parent: Some(world.entities().make_ref(hero)),
    };
    world.insert(hat, link);
    let lamp = world.spawn("Lamp");
    world.insert(lamp, Transform::default());
    for (slot, steered) in [(0, hero), (1, lamp)] {
        let controlled = world.entities().make_ref(steered);
        let player = world.spawn("Player");
        let slot = Some(slot);
        world.insert(
            player,
            Player {
                slot,
                controlled: Some(controlled),
                ..Player::default()
            },
        );
    }
    world.resource_mut::<Progress>().unwrap().keys_found = 2;

    let written = save_game_to_json(&world, SCENE).unwrap();
    let contents = read(written.clone(), &world).unwrap();
    let mut names: Vec<_> = contents
        .entities
        .iter()
        .map(|entity| &*entity.name)
        .collect();
    names.sort_unstable();
    assert_eq!(names, ["Hat", "Hero"]);
    let [player] = &contents.players[..] else {
        panic!("{:?}", contents.players)
    };
    assert_eq!(player.slot, Some(0));
    assert_eq!(Some(player.controlled), world.entities().uuid(hero));
    assert_eq!(contents.uuid_counter, world.uuid_counter());

    let twice = {
        let mut root = written.clone();
        let entities = &mut root["Entities"];
        let first = entities.elements()[0].clone();
        entities.push(first);
        root
    };
    let error = read(twice, &world).err().unwrap();
    assert!(
        error.message.contains("is saved twice"),
        "{}",
        error.message
    );

    let mut foreign = written;
    let entity = &mut foreign["Entities"][0];
    entity["Components"].set("Wobble", Json::object());
    let error = read(foreign, &world).err().unwrap();
    assert!(error.message.contains("Wobble"), "{}", error.message);
}

#[test]
fn a_save_needs_a_scene() {
    let world = game_world();
    assert!(save_game_to_json(&world, "").is_err());
    assert!(fast_restart_to_json(&world, "", &FastRestartRun::default()).is_ok());
}

#[test]
fn a_fast_restart_into_a_changed_build_keeps_the_rest_and_says_what_it_dropped() {
    let mut old = game_world();
    old.register::<first_build::Door>();
    let door = old.spawn("Door");
    let open = first_build::Door {
        is_open: true,
        angle_deg: 80.0,
        code: 1234,
    };
    old.insert(door, open);
    let state = old.resource_mut::<GameState>().unwrap();
    state.current = Some(id("Playing"));
    let run = FastRestartRun {
        tick: 77,
        paused: true,
        ..FastRestartRun::default()
    };
    let mut written = fast_restart_to_json(&old, SCENE, &run).unwrap();
    written.set("GamePause", "Bag");
    let resources = &mut written["GameResources"];
    resources.set("Inventory", Json::object());

    let mut new = game_world();
    new.register::<second_build::Door>();
    assert!(read(written.clone(), &new).is_err());
    let contents = save_game_from_json(written, &new, SaveScope::FastRestart).unwrap();
    assert_eq!((contents.run.tick, contents.run.paused), (77, true));
    assert_eq!(contents.game_state, Some(id("Playing")));
    assert_eq!(contents.game_pause, None);
    let dropped: Vec<_> = contents.dropped.iter().map(String::as_str).collect();
    let [angle, code, inventory, pause] = dropped[..] else {
        panic!("{dropped:?}")
    };
    assert_eq!(angle, "Door.AngleDeg: no such field in this build");
    assert!(code.starts_with("Door.Code: "), "{code}");
    assert_eq!(inventory, "Inventory: no such game resource in this build");
    assert!(pause.starts_with("game pause 'Bag'"), "{pause}");

    let saved = &contents.entities[0];
    let restored = new.spawn_with_uuid(&saved.name, saved.uuid).unwrap();
    new.patch_components_json(restored, &saved.components, FieldFilter::All)
        .unwrap();
    let door = new.expect::<second_build::Door>(restored);
    assert!(door.is_open);
    assert_eq!((&*door.code, door.speed_mps), ("none", 2.0));
}

#[test]
fn an_answer_of_the_runtime_updates_the_slots_and_tells_the_game() {
    let mut session = Session::new(&EmptyGame);
    let slots = vec![SaveSlotItem {
        slot: id("auto"),
        written_unix_sec: 5,
    }];
    let answer = |result| SaveSlotsUpdateRequest {
        slots: slots.clone(),
        result,
    };
    session.world.send_request(answer(None));
    session.tick();
    let known = session.world.resource::<SaveSlots>().unwrap();
    assert_eq!(known.find(id("auto")).unwrap().written_unix_sec, 5);
    assert!(known.find(id("other")).is_none());
    assert!(session.world.messages::<SaveSlotResultMessage>().is_empty());

    session
        .world
        .send_request(answer(Some(SaveSlotResultMessage {
            slot: id("other"),
            operation: SaveSlotOperation::Load,
            error: Some("missing".to_owned()),
        })));
    session.tick();
    let [result] = session.world.messages::<SaveSlotResultMessage>() else {
        panic!("one result")
    };
    assert_eq!(result.slot, id("other"));
    assert_eq!(result.operation, SaveSlotOperation::Load);
    assert!(!result.succeeded());
}

#[test]
fn a_saved_uuid_must_be_one() {
    let mut world = game_world();
    let entity = world.spawn("Hero");
    world.insert(entity, Saved {});
    let mut written = save_game_to_json(&world, SCENE).unwrap();
    let uuid = Uuid::NIL.to_string();
    written["Entities"][0].set("Uuid", uuid);
    assert!(read(written, &world).is_err());
}

#[test]
fn a_number_that_no_file_can_hold_is_refused_with_its_place() {
    let mut world = game_world();
    let entity = world.spawn("Hero");
    world.insert(entity, Saved {});
    let mut transform = Transform::default();
    transform.position.y = f64::NAN;
    world.insert(entity, transform);
    let error = save_game_to_json(&world, SCENE).expect_err("no save can hold NaN");
    let message = error.message;
    assert!(
        message.contains("Transform.Position[1] of 'Hero'"),
        "{message}"
    );
}

#[derive(Clone, Debug, Reflect)]
struct Plate {
    #[field(at_least = 0.0)]
    thickness_m: f32,
}
#[derive(Clone, Debug, Reflect, Component)]
struct Hull {
    #[field(default = 100.0, at_least = 0.0)]
    points: f32,
    plates: Vec<Plate>,
}

#[test]
fn a_value_past_the_limit_of_its_field_is_saved_as_the_limit() {
    let mut world = game_world();
    world.register::<Hull>();
    let ship = world.spawn("Ship");
    world.insert(ship, Saved::default());
    // As a system writes it: 12 off 5, and a plate worn off.
    let hull = Hull {
        points: 5.0 - 12.0,
        plates: vec![Plate { thickness_m: 0.2 }, Plate { thickness_m: -0.1 }],
    };
    world.insert(ship, hull);
    let (save, lines) = plana_core::logging::capture(|| save_game_to_json(&world, SCENE).unwrap());
    let hull = &save["Entities"][0]["Components"]["Hull"];
    assert_eq!(hull["Points"].as_f32(), Some(0.0));
    assert_eq!(hull["Plates"][1]["ThicknessM"].as_f32(), Some(0.0));
    assert_eq!(lines.len(), 1, "{lines:?}");
    assert!(lines[0].1.contains("Hull of 'Ship'") && lines[0].1.contains("Points, Plates"));
    assert!(save_game_from_json(save, &world, SaveScope::Game).is_ok());
    // The game itself goes on with what it had.
    assert_eq!(world.expect::<Hull>(ship).points, -7.0);
}
