use std::cell::RefCell;

use plana_core::angle::Radians;
use plana_core::math::Vec2;
use plana_core::string_id::StringId;
use plana_physics::character::{CharacterMoveInput, CharacterMovement, CharacterMovementRuntime};
use plana_physics::requests::CharacterJumpRequest;
use plana_world::components::GameplayKey;
use plana_world::entity::{EntityId, EntityRef};
use plana_world::input::actions::{InputActionName, InputAxisName, ResolvedInputActions};
use plana_world::query::Query;
use plana_world::system::Access;
use plana_world::world::Entities;
use plana_world::world::params::{Res, ResMut, Sender, Steering, WorldParts};
use plana_world::world_systems::ActiveCamera;
use plana_world::{Resource, SystemParam};

use crate::camera_rig::{
    CameraRig, FirstPersonCamera, FirstPersonCameraRuntime, FixedAngleCamera, ThirdPersonCamera,
    ThirdPersonCameraRuntime,
};
use crate::player::{MAX_PLAYER_SLOTS, Player, PlayerInputs, Players};

/// What the game's code lets each player's camera and interactor listen to in this tick.
#[derive(Clone, Copy, Debug, Default)]
pub struct ListenedInput {
    pub look: Option<StringId>,
    pub interact: Option<StringId>,
    pub interact_next: Option<StringId>,
}

#[derive(Clone, Debug, Default, Resource)]
#[resource(key = GameplayKey)]
pub struct ListenedInputs {
    slots: [ListenedInput; MAX_PLAYER_SLOTS],
}

impl ListenedInputs {
    /// Nothing for a player on another machine.
    pub fn for_player(&self, player: &Player) -> ListenedInput {
        let slot = player.slot.and_then(|slot| self.slots.get(slot as usize));
        slot.copied().unwrap_or_default()
    }
    pub fn in_slot(&self, slot: usize) -> ListenedInput {
        self.slots[slot]
    }
}

/// The cameras that follow a character, and where each of them looks.
#[derive(SystemParam)]
pub struct CharacterViews<'w> {
    active: Res<'w, ActiveCamera>,
    third_person: Query<
        'w,
        (
            EntityId,
            &'static ThirdPersonCamera,
            &'static ThirdPersonCameraRuntime,
        ),
    >,
    first_person: Query<
        'w,
        (
            EntityId,
            &'static FirstPersonCamera,
            &'static FirstPersonCameraRuntime,
        ),
    >,
    fixed_angle: Query<'w, (EntityId, &'static FixedAngleCamera)>,
}

impl CharacterViews<'_> {
    /// Where the camera of the character looks: the active one when several follow it.
    fn yaw_of(&self, character: EntityId, players: &Players) -> Option<Radians> {
        let third_person = (self.third_person.iter())
            .map(|(camera, rig, run)| (camera, rig.followed(players), run.orbit_yaw_deg));
        let first_person = (self.first_person.iter())
            .map(|(camera, rig, run)| (camera, rig.followed(players), run.yaw_deg));
        let fixed_angle = (self.fixed_angle.iter())
            .map(|(camera, rig)| (camera, rig.followed(players), rig.yaw_deg));
        third_person
            .chain(first_person)
            .chain(fixed_angle)
            .filter(|&(_, followed, _)| followed == Some(character))
            .min_by_key(|&(camera, ..)| self.active.entity != Some(camera))
            .map(|(.., yaw_deg)| yaw_deg.into())
    }
}

/// What a player asked for holds for one tick, so a character that is left alone stands still.
pub(crate) fn forget_last_move_input(
    steering: Steering,
    mut characters: Query<(EntityId, &mut CharacterMoveInput)>,
    mut listened: ResMut<ListenedInputs>,
) {
    *listened = ListenedInputs::default();
    for (entity, asked) in &mut characters {
        if !steering.is_elsewhere(entity) {
            asked.move_input = Vec2::ZERO;
            asked.crouch = false;
        }
    }
}

trait JumpQueue {
    fn ask(&self, target: EntityRef);
}
impl JumpQueue for RefCell<Sender<'_, CharacterJumpRequest>> {
    fn ask(&self, target: EntityRef) {
        self.borrow_mut().send(CharacterJumpRequest { target });
    }
}

/// What only a `PlayerCharacter` writes, also in a game's system.
struct AskedByPlayers<'w> {
    listened: ResMut<'w, ListenedInputs>,
    jumps: RefCell<Sender<'w, CharacterJumpRequest>>,
}

impl<K> SystemParam<K> for AskedByPlayers<'_> {
    type Item<'w> = AskedByPlayers<'w>;
    fn declare(access: &mut Access) {
        <ResMut<ListenedInputs> as SystemParam<GameplayKey>>::declare(access);
        <Sender<CharacterJumpRequest> as SystemParam<GameplayKey>>::declare(access);
    }
    fn take<'w>(parts: &mut WorldParts<'w>) -> AskedByPlayers<'w> {
        AskedByPlayers {
            listened: <ResMut<ListenedInputs> as SystemParam<GameplayKey>>::take(parts),
            jumps: RefCell::new(
                <Sender<CharacterJumpRequest> as SystemParam<GameplayKey>>::take(parts),
            ),
        }
    }
}

/// The characters that the players of this machine steer, each with the input of its player. The game's own system in
/// the stage `Input` says what a button or stick does:
///
/// ```ignore
/// for (input, mut character) in characters.iter_mut() {
///     character.walk(input.axis_2d(InputAxis::Move));
///     character.look_with(InputAxis::Look);
/// }
/// ```
///
/// All of it holds for this tick alone: a character that is asked for nothing stands still. What is not a player's
/// character reads `PlayerInputs`.
#[derive(SystemParam)]
pub struct PlayerCharacters<'w> {
    entities: &'w Entities,
    steering: Steering<'w>,
    players: Players<'w>,
    inputs: Res<'w, PlayerInputs>,
    views: CharacterViews<'w>,
    bodies: Query<
        'w,
        (
            EntityId,
            &'static CharacterMovement,
            Option<&'static CharacterMovementRuntime>,
            &'static mut CharacterMoveInput,
        ),
    >,
    asked: AskedByPlayers<'w>,
}

/// A character for as long as its player steers it. Without an enabled `CharacterMovement` it only looks and interacts.
pub struct PlayerCharacter<'a> {
    pub entity: EntityId,
    target: EntityRef,
    listened: &'a mut ListenedInput,
    walker: Option<Walker<'a>>,
    jumps: &'a (dyn JumpQueue + 'a),
}

struct Walker<'a> {
    movement: &'a CharacterMovement,
    is_crouched: bool,
    asked: &'a mut CharacterMoveInput,
}

impl PlayerCharacters<'_> {
    pub fn iter_mut(
        &mut self,
    ) -> impl Iterator<Item = (&ResolvedInputActions, PlayerCharacter<'_>)> {
        let mut steered: [Option<EntityId>; MAX_PLAYER_SLOTS] = Default::default();
        for (_, player) in self.players.iter() {
            let place = player.slot.and_then(|slot| steered.get_mut(slot as usize));
            if let Some(place) = place {
                let character = self.players.controlled_by(player);
                *place = character.filter(|it| !self.steering.is_elsewhere(*it));
            }
        }
        let mut walkers: [Option<Walker>; MAX_PLAYER_SLOTS] = Default::default();
        for (entity, movement, run, asked) in &mut self.bodies {
            let Some(slot) = steered.iter().position(|it| *it == Some(entity)) else {
                continue;
            };
            if !movement.enabled {
                continue;
            }
            if let Some(yaw) = self.views.yaw_of(entity, &self.players) {
                asked.reference_yaw_rad = yaw;
            }
            let is_crouched = run.is_some_and(|run| run.using_crouch_shape);
            asked.move_speed_mps = if is_crouched {
                movement.crouch_speed_mps
            } else {
                movement.walk_speed_mps
            };
            walkers[slot] = Some(Walker {
                movement,
                is_crouched,
                asked,
            });
        }
        let AskedByPlayers { listened, jumps } = &mut self.asked;
        let (entities, jumps) = (self.entities, &*jumps);
        let slots = self.inputs.slots.iter().zip(&mut listened.slots);
        slots.zip(steered.into_iter().zip(walkers)).filter_map(
            move |((input, listened), (entity, walker))| {
                let entity = entity?;
                let character = PlayerCharacter {
                    entity,
                    target: entities.make_ref(entity),
                    listened,
                    walker,
                    jumps,
                };
                Some((input, character))
            },
        )
    }
}

impl PlayerCharacter<'_> {
    /// x to the right and y ahead, as its camera looks; at most 1 long.
    pub fn walk(&mut self, direction: Vec2) {
        if let Some(walker) = &mut self.walker {
            walker.asked.move_input = direction;
        }
    }

    pub fn set_crouching(&mut self, crouches: bool) {
        if let Some(walker) = &mut self.walker {
            walker.asked.crouch = crouches;
        }
    }

    /// Not while it is crouched.
    pub fn set_sprinting(&mut self, sprints: bool) {
        if let Some(walker) = self.walker.as_mut().filter(|walker| !walker.is_crouched) {
            walker.asked.move_speed_mps = if sprints {
                walker.movement.sprint_speed_mps
            } else {
                walker.movement.walk_speed_mps
            };
        }
    }

    pub fn jump(&mut self) {
        if self.walker.is_some() {
            self.jumps.ask(self.target);
        }
    }

    /// Its camera turns with this 2D axis. It takes the axis, not a value, because the camera also reads it between
    /// ticks.
    pub fn look_with(&mut self, axis: impl InputAxisName) {
        self.listened.look = Some(axis.id());
    }

    /// `interact` starts what an `Interactable` offers, unless the offer has its own `input_action`; `next` selects the
    /// next of several offers. It takes the actions because an interaction also watches how long they are held.
    pub fn interact_with(&mut self, interact: impl InputActionName, next: impl InputActionName) {
        self.listened.interact = Some(interact.id());
        self.listened.interact_next = Some(next.id());
    }
}
