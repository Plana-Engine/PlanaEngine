use std::sync::Arc;

use plana_core::math::{Vec2, Vec3};
use plana_gameplay::game::{Game, GameSystems, GameTypes};
use plana_gameplay::player::{Player, PlayerInputs};
use plana_gameplay::player_character_input::apply_player_character_input;
use plana_physics::character::{
    CharacterController, CharacterControllerRuntime, CharacterMoveInput,
};
use plana_physics::components::Collider;
use plana_platform::input_actions::{ActionState, InputNameCatalog, ResolvedInputActions};
use plana_world::entity::EntityId;
use plana_world::system::SystemStage::Input;

use crate::{Session, id};

struct WalkingGame;
impl Game for WalkingGame {
    fn name(&self) -> &'static str {
        "walking"
    }
    fn register_types(&self, _: &mut GameTypes) {}
    fn add_systems(&self, systems: &mut GameSystems) {
        systems.add(Input, apply_player_character_input);
    }
}

const WALK_MPS: f32 = 1.0;
const SPRINT_MPS: f32 = 3.0;
const CROUCH_MPS: f32 = 0.5;

fn character(session: &mut Session, x: f64) -> EntityId {
    let entity = session.spawn_at("Character", x, 1.0, 0.0);
    let controller = CharacterController {
        walk_speed_mps: WALK_MPS,
        sprint_speed_mps: SPRINT_MPS,
        crouch_speed_mps: CROUCH_MPS,
        ..CharacterController::default()
    };
    session.world.insert(entity, controller);
    session.world.insert(entity, CharacterMoveInput::default());
    entity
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
        move_vector,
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
    let ground = session.spawn_at("Ground", 0.0, 0.5, 0.0);
    let ground_box = Collider {
        half_extents_m: Vec3::new(20.0, 0.5, 20.0),
        ..Collider::default()
    };
    session.world.insert(ground, ground_box);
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
    let run: &CharacterControllerRuntime = session.world.expect(own);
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
