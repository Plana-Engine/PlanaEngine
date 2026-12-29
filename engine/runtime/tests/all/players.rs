use plana_core::input::{GamepadAnalog, GamepadFrame, InputFrame, KeyCode};
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Vec2;
use plana_core::person_id::PersonId;
use plana_core::string_id::StringId;
use plana_core::uuid::Uuid;
use plana_gameplay::player::{MAX_PLAYER_SLOTS, Player, PlayerInputs, PlayerRuntime};
use plana_gameplay::save_game::SavedPlayer;
use plana_runtime::players::{LocalPersons, disconnect_player, join_player, restore_players};
use plana_world::components::Name;
use plana_world::entity::EntityId;
use plana_world::world::World;

use crate::arena::Play;

const ANN: PersonId = PersonId(Uuid { high: 1, low: 1 });
const BEN: PersonId = PersonId(Uuid { high: 2, low: 2 });

fn engine_world() -> World {
    let mut world = World::new(1);
    plana_gameplay::register_types(&mut world);
    world
}
fn player(world: &World, entity: EntityId) -> &Player {
    world.expect(entity)
}
fn count_players(world: &World) -> usize {
    world.query::<&Player>().iter().count()
}
fn find_player(world: &World, person: PersonId) -> Player {
    let players = world.query::<&Player>();
    let found = players.iter().find(|player| player.person == person);
    found.expect("the person has a player").clone()
}
fn controls(world: &World, entity: EntityId) -> Option<EntityId> {
    world.entities().resolve(&player(world, entity).controlled)
}

#[test]
fn a_person_joins_once_and_controls_nothing_yet() {
    let mut world = engine_world();
    let joined = join_player(&mut world, ANN, Some(0));
    assert_eq!(world.expect::<Name>(joined).name, "PlayerSlot0");
    assert!(world.is_spawned_at_runtime(joined));
    let made = player(&world, joined);
    assert_eq!((made.person, made.slot), (ANN, Some(0)));
    assert!(made.connected);
    assert_eq!(controls(&world, joined), None);
    assert!(world.expect::<PlayerRuntime>(joined).joining);

    assert_eq!(join_player(&mut world, ANN, Some(0)), joined);
    assert_eq!(count_players(&world), 1);

    let mut again = engine_world();
    let same = join_player(&mut again, ANN, Some(0));
    assert_eq!(again.entities().uuid(same), world.entities().uuid(joined));
    let other = join_player(&mut world, BEN, None);
    assert_ne!(world.entities().uuid(other), world.entities().uuid(joined));
}

#[test]
fn a_person_joins_although_another_entity_holds_their_uuid() {
    let mut world = engine_world();
    let joined = join_player(&mut world, ANN, Some(0));
    let theirs = world.entities().uuid(joined).unwrap();
    let mut scene = engine_world();
    let other = scene.spawn_with_uuid("Crate", theirs).unwrap();
    let joined = join_player(&mut scene, ANN, Some(0));
    assert!(!scene.entities().is_alive(other));
    assert_eq!(scene.entities().uuid(joined), Some(theirs));
    assert_eq!(player(&scene, joined).person, ANN);
}

#[test]
fn a_person_who_comes_back_steers_the_same_entity_again() {
    let mut world = engine_world();
    let joined = join_player(&mut world, BEN, None);
    let hero = world.spawn("Hero");
    let controlled = world.entities().make_ref(hero);
    world.get_mut::<Player>(joined).unwrap().controlled = Some(controlled);

    disconnect_player(&mut world, BEN);
    assert!(!player(&world, joined).connected);
    assert!(world.entities().is_alive(hero));

    assert_eq!(join_player(&mut world, BEN, Some(1)), joined);
    let back = player(&world, joined);
    assert!(back.connected);
    assert_eq!(back.slot, Some(1));
    assert_eq!(controls(&world, joined), Some(hero));
}

#[test]
fn a_saved_player_waits_for_the_same_person() {
    let mut world = engine_world();
    let hero_of_ann = world.spawn("HeroOfAnn");
    let hero_of_ben = world.spawn("HeroOfBen");
    let uuid = |entity| world.entities().uuid(entity).unwrap();
    let saved = [
        SavedPlayer {
            person: Some(BEN),
            slot: Some(0),
            controlled: uuid(hero_of_ben),
        },
        SavedPlayer {
            person: Some(ANN),
            slot: None,
            controlled: uuid(hero_of_ann),
        },
    ];
    restore_players(
        &mut world,
        &saved,
        LocalPersons::of_owner(ANN).first(MAX_PLAYER_SLOTS as u32),
    );
    assert!(!find_player(&world, ANN).connected);

    let joined = join_player(&mut world, ANN, Some(0));
    assert_eq!(controls(&world, joined), Some(hero_of_ann));
    assert!(!world.expect::<PlayerRuntime>(joined).joining);
    let waiting = find_player(&world, BEN);
    assert!(!waiting.connected);
    assert_eq!(
        world.entities().resolve(&waiting.controlled),
        Some(hero_of_ben)
    );
}

#[test]
fn a_person_the_save_does_not_know_goes_on_at_the_saved_slot() {
    for person in [None, Some(BEN)] {
        let mut world = engine_world();
        let hero = world.spawn("Hero");
        let saved = [SavedPlayer {
            person,
            slot: Some(0),
            controlled: world.entities().uuid(hero).unwrap(),
        }];
        restore_players(
            &mut world,
            &saved,
            LocalPersons::of_owner(ANN).first(MAX_PLAYER_SLOTS as u32),
        );
        let joined = join_player(&mut world, ANN, Some(0));
        assert_eq!(controls(&world, joined), Some(hero));
        assert_eq!(count_players(&world), 1);
    }
}

#[test]
fn a_save_loaded_where_nobody_plays_keeps_the_place_of_who_hosted() {
    let mut world = engine_world();
    let hero = world.spawn("Hero");
    let saved = [SavedPlayer {
        person: Some(BEN),
        slot: Some(0),
        controlled: world.entities().uuid(hero).unwrap(),
    }];
    restore_players(&mut world, &saved, &[]);
    let joined = join_player(&mut world, BEN, None);
    assert_eq!(controls(&world, joined), Some(hero));
}

pub fn ask_for_players(play: &mut Play, count: u32) {
    play.send_recorded_request("LocalPlayersRequest", &json_object! { "count": count })
        .unwrap();
}

/// The gamepads as `Platform` fills them: the second player used theirs last.
pub fn sticks(play: &mut Play, first: Vec2, second: Vec2) {
    let analog = |left_stick| GamepadAnalog {
        left_stick,
        ..GamepadAnalog::default()
    };
    let gamepad = |left_stick| GamepadFrame {
        connected: true,
        analog: analog(left_stick),
        ..GamepadFrame::default()
    };
    let mut frame = InputFrame {
        gamepad: Some(analog(second)),
        ..InputFrame::default()
    };
    frame.player_gamepads[0] = gamepad(first);
    frame.player_gamepads[1] = gamepad(second);
    play.platform().inject_input(frame);
}
pub const FORWARD: Vec2 = Vec2::new(0.0, 1.0);
pub const RIGHT: Vec2 = Vec2::new(1.0, 0.0);

#[test]
fn each_local_player_moves_with_their_own_gamepad() {
    let mut play = Play::new();
    sticks(&mut play, FORWARD, RIGHT);
    play.frames(1);
    assert_eq!(play.count_players(), 1);
    assert!(play.moved().x > 0.9);
    assert_eq!(play.moved_by(1), Vec2::ZERO);

    ask_for_players(&mut play, 2);
    play.frames(1);
    assert_eq!(play.count_players(), 2);
    sticks(&mut play, FORWARD, RIGHT);
    play.frames(1);
    assert!(play.moved().y > 0.9 && play.moved().x == 0.0);
    assert!(play.moved_by(1).x > 0.9 && play.moved_by(1).y == 0.0);

    ask_for_players(&mut play, 1);
    play.frames(2);
    assert_eq!(play.count_players(), 1);
}

#[test]
fn a_replay_repeats_what_every_local_player_did() {
    let mut play = Play::new();
    ask_for_players(&mut play, 2);
    play.frames(2);
    for _ in 0..40 {
        sticks(&mut play, FORWARD, RIGHT);
        play.frames(1);
    }
    let recording = play.build_replay().unwrap();

    let mut watcher = Play::new();
    watcher.start_replay(&recording, None).unwrap();
    watcher.watch();
    assert_eq!(watcher.matches_recording(), Some(true));
    assert_eq!(watcher.count_players(), 2);
    assert_eq!(watcher.moved(), play.moved());
    assert_eq!(watcher.moved_by(1), play.moved_by(1));
    assert!(watcher.moved_by(1).x > 0.9);
}

#[test]
fn each_players_input_is_read_in_the_context_that_the_game_gave_them() {
    let space = |action: &str| {
        let mut actions = Json::object();
        actions.set(action, Json::from(vec![Json::from("Space")]));
        json_object! { "actions": actions }
    };
    let mut play = Play::new();
    let contexts = json_object! { "Default": space("jump"), "Driving": space("brake") };
    play.patch_tuning("input_bindings", &json_object! { "contexts": contexts })
        .unwrap();
    play.frames(1);
    let players = play.world.query::<(EntityId, &Player)>();
    let player = players.iter().next().unwrap().0;
    for (context, jumps, brakes) in [
        ("", true, false),
        ("Driving", false, true),
        ("no_such_context", true, false),
    ] {
        let player = play.world.get_mut::<Player>(player).unwrap();
        player.input_context = StringId::new(context);
        let mut frame = InputFrame::default();
        frame.keys.down.insert(KeyCode::Space);
        play.platform().inject_input(frame);
        play.frames(1);
        let seen = &play.world.resource::<PlayerInputs>().unwrap().slots[0];
        let is_down = |action| seen.is_action_down(StringId::new(action));
        assert_eq!((is_down("jump"), is_down("brake")), (jumps, brakes));
    }
}
