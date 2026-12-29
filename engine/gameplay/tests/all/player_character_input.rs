use plana_anim::components::{Animator, LocomotionInputRuntime};
use std::sync::Arc;

use plana_core::math::{Vec2, Vec3};
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::player::{Player, PlayerInputs};
use plana_gameplay::player_character_input::PlayerCharacters;
use plana_physics::character::{CharacterMoveInput, CharacterMovement, CharacterMovementRuntime};
use plana_physics::components::Collider;
use plana_world::InputActions;
use plana_world::entity::EntityId;
use plana_world::input::actions::{ActionState, InputNameCatalog, ResolvedInputActions};
use plana_world::system::SystemStage::Input;

use crate::{Session, id};

#[derive(Clone, Copy, InputActions)]
enum InputAction {
    Crouch,
    Jump,
    Sprint,
}

fn control_characters(mut characters: PlayerCharacters) {
    for (input, mut character) in characters.iter_mut() {
        character.walk(input.axis_2d(id("move")));
        character.set_crouching(input.is_action_down(InputAction::Crouch));
        character.set_sprinting(input.is_action_down(InputAction::Sprint));
        if input.was_action_pressed(InputAction::Jump) {
            character.jump();
        }
    }
}

struct WalkingGame;
impl Game for WalkingGame {
    fn name(&self) -> &'static str {
        "walking"
    }
    fn register_types(&self, types: &mut GameTypes) {
        types.input_actions::<InputAction>();
    }
    fn add_systems(&self, systems: &mut GameSystems) {
        systems.add(Input, control_characters);
    }
}

const WALK_MPS: f32 = 1.0;
const SPRINT_MPS: f32 = 3.0;
const CROUCH_MPS: f32 = 0.5;

fn character(session: &mut Session, x: f64) -> EntityId {
    let entity = session.spawn_at("Character", x, 1.0, 0.0);
    let movement = CharacterMovement {
        walk_speed_mps: WALK_MPS,
        sprint_speed_mps: SPRINT_MPS,
        crouch_speed_mps: CROUCH_MPS,
        ..CharacterMovement::default()
    };
    session.world.insert(entity, movement);
    session.world.insert(entity, CharacterMoveInput::default());
    entity
}
fn add_ground(session: &mut Session) {
    let ground = session.spawn_at("Ground", 0.0, 0.5, 0.0);
    let ground_box = Collider {
        half_extents_m: Vec3::new(20.0, 0.5, 20.0),
        ..Collider::default()
    };
    session.world.insert(ground, ground_box);
}
fn steer(session: &mut Session, slot: u32, character: EntityId) {
    let player = session.world.spawn("Player");
    let controlled = session.world.entities().make_ref(character);
    session.world.insert(
        player,
        Player {
            slot: Some(slot),
            controlled: Some(controlled),
            ..Player::default()
        },
    );
}
fn asked(session: &Session, character: EntityId) -> &CharacterMoveInput {
    session.world.expect(character)
}

const ACTIONS: [&str; 3] = ["jump", "sprint", "crouch"];

fn input(known: &[&str], held: &[&str], move_vector: Vec2) -> ResolvedInputActions {
    let down = ActionState {
        down: true,
        ..ActionState::default()
    };
    let mut names = InputNameCatalog::default();
    names.actions.extend(known.iter().map(|name| id(name)));
    ResolvedInputActions {
        axes_2d: [(id("move"), move_vector)].into(),
        actions: held.iter().map(|name| (id(name), down)).collect(),
        known_names: Some(Arc::new(names)),
        ..ResolvedInputActions::default()
    }
}
fn play(session: &mut Session, slot: usize, input: ResolvedInputActions, ticks: u32) {
    let mut inputs = PlayerInputs::default();
    inputs.slots[slot] = input;
    session.world.set_resource(inputs);
    session.ticks(ticks);
}

#[test]
fn a_player_walks_sprints_and_crouches_only_the_character_they_steer() {
    let mut session = Session::new(&WalkingGame);
    add_ground(&mut session);
    let own = character(&mut session, 0.0);
    let other = character(&mut session, 6.0);
    steer(&mut session, 1, own);
    let ahead = Vec2::new(0.0, 1.0);

    play(&mut session, 1, input(&ACTIONS, &[], ahead), 2);
    assert_eq!(asked(&session, own).move_input, ahead);
    assert_eq!(asked(&session, own).move_speed_mps, WALK_MPS);
    play(&mut session, 1, input(&ACTIONS, &["sprint"], ahead), 2);
    assert_eq!(asked(&session, own).move_speed_mps, SPRINT_MPS);

    let crouched = input(&ACTIONS, &["crouch"], Vec2::ZERO);
    play(&mut session, 1, crouched, 10);
    assert!(asked(&session, own).crouch);
    let run: &CharacterMovementRuntime = session.world.expect(own);
    assert!(run.using_crouch_shape);
    assert_eq!(asked(&session, own).move_speed_mps, CROUCH_MPS);

    let untouched = CharacterMoveInput::default();
    let other = asked(&session, other);
    assert_eq!(other.move_input, Vec2::ZERO);
    assert_eq!(other.move_speed_mps, untouched.move_speed_mps);
    assert!(!other.crouch);
}

#[test]
fn each_player_steers_with_the_input_of_their_own_slot() {
    let mut session = Session::new(&WalkingGame);
    let characters = [0.0, 6.0].map(|x| character(&mut session, x));
    steer(&mut session, 1, characters[0]);
    steer(&mut session, 2, characters[1]);
    let moves = |session: &Session| characters.map(|entity| asked(session, entity).move_input);

    let aside = Vec2::new(1.0, 0.0);
    play(&mut session, 2, input(&ACTIONS, &[], aside), 1);
    assert_eq!(moves(&session), [Vec2::ZERO, aside]);
    play(&mut session, 1, input(&ACTIONS, &[], aside), 1);
    assert_eq!(moves(&session), [aside, Vec2::ZERO]);
}

#[test]
fn a_game_without_jump_sprint_and_crouch_still_walks() {
    let mut session = Session::new(&WalkingGame);
    let own = character(&mut session, 0.0);
    steer(&mut session, 1, own);
    let ahead = Vec2::new(0.0, 1.0);
    play(&mut session, 1, input(&[], &[], ahead), 40);
    assert_eq!(asked(&session, own).move_input, ahead);
    assert_eq!(asked(&session, own).move_speed_mps, WALK_MPS);
    assert!(!asked(&session, own).crouch);
}

#[test]
fn a_body_that_its_player_leaves_while_walking_stops() {
    let ahead = || input(&ACTIONS, &["crouch"], Vec2::new(0.0, 1.0));
    for player_leaves_the_game in [false, true] {
        let mut session = Session::new(&WalkingGame);
        add_ground(&mut session);
        let [left, next] = [0.0, 6.0].map(|x| character(&mut session, x));
        steer(&mut session, 1, left);
        play(&mut session, 1, ahead(), 30);
        let z = session.place(left).position.z;
        assert!(z < -0.1, "it walks: {z}");

        let player = session.world.find_by_name("Player").unwrap();
        if player_leaves_the_game {
            session.world.despawn(player);
        } else {
            let next = session.world.entities().make_ref(next);
            let player = session.world.get_mut::<Player>(player).unwrap();
            player.controlled = Some(next);
        }
        play(&mut session, 1, ahead(), 60);
        assert_eq!(asked(&session, left).move_input, Vec2::ZERO);
        assert!(!asked(&session, left).crouch);
        let stood_at = session.place(left).position.z;
        session.ticks(60);
        let moved_m = (session.place(left).position.z - stood_at).abs();
        assert!(moved_m < 0.01, "it walked {moved_m} m by itself");
    }
}

#[test]
fn a_character_whose_movement_is_switched_off_does_not_run_on_the_spot() {
    let mut session = Session::new(&WalkingGame);
    add_ground(&mut session);
    let walker = character(&mut session, 0.0);
    session.world.insert(walker, Animator::default());
    steer(&mut session, 1, walker);
    let shown_mps = |session: &Session| {
        let input: &LocomotionInputRuntime = session.world.expect(walker);
        input.locomotion_speed_mps
    };
    let ahead = input(&ACTIONS, &[], Vec2::new(0.0, 1.0));
    play(&mut session, 1, ahead, 60);
    assert!(shown_mps(&session) > 0.5);
    let movement = session.world.get_mut::<CharacterMovement>(walker).unwrap();
    movement.enabled = false;
    session.ticks(1);
    assert_eq!(shown_mps(&session), 0.0);
}

#[test]
fn sprinting_ends_when_the_game_no_longer_asks_for_it() {
    struct AskingOnce;
    impl Game for AskingOnce {
        fn name(&self) -> &'static str {
            "asking_once"
        }
        fn register_types(&self, _: &mut GameTypes) {}
        fn add_systems(&self, systems: &mut GameSystems) {
            systems.add(Input, |mut characters: PlayerCharacters| {
                for (input, mut character) in characters.iter_mut() {
                    if input.is_action_down(id("sprint")) {
                        character.set_sprinting(true);
                        character.set_crouching(false);
                        character.walk(Vec2::new(0.0, 1.0));
                    }
                }
            });
        }
    }
    let mut session = Session::new(&AskingOnce);
    add_ground(&mut session);
    let own = character(&mut session, 0.0);
    steer(&mut session, 0, own);
    play(&mut session, 0, input(&ACTIONS, &["sprint"], Vec2::ZERO), 1);
    assert_eq!(asked(&session, own).move_speed_mps, SPRINT_MPS);
    play(&mut session, 0, input(&ACTIONS, &[], Vec2::ZERO), 1);
    assert_eq!(asked(&session, own).move_speed_mps, WALK_MPS);
    assert_eq!(asked(&session, own).move_input, Vec2::ZERO);
}
