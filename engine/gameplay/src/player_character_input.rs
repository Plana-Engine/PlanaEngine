use plana_core::angle::Radians;
use plana_core::math::Vec2;
use plana_core::string_id::StringId;
use plana_physics::character::{CharacterMoveInput, CharacterMovement, CharacterMovementRuntime};
use plana_physics::requests::CharacterJumpRequest;
use plana_world::SystemParam;
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::world::Entities;
use plana_world::world::params::{Res, Sender, Steering};
use plana_world::world_systems::ActiveCamera;

use crate::camera_rig::{
    CameraRig, FirstPersonCamera, FirstPersonCameraRuntime, FixedAngleCamera, ThirdPersonCamera,
    ThirdPersonCameraRuntime,
};
use crate::input_names::InputActionNames;
use crate::player::{PlayerInputs, Players};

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

/// Nobody but those who ask in this tick moves a character, so one that is left alone stands still.
pub(crate) fn forget_last_move_input(
    steering: Steering,
    mut characters: Query<(EntityId, &mut CharacterMoveInput)>,
) {
    for (entity, asked) in &mut characters {
        if !steering.is_elsewhere(entity) {
            asked.move_input = Vec2::ZERO;
            asked.crouch = false;
        }
    }
}

/// Lets every player walk, sprint, crouch and jump with the character they steer, as its camera looks, by the
/// `CharacterActions` of the game. A game adds it in the stage `Input`.
pub fn apply_player_character_input(
    entities: &Entities,
    steering: Steering,
    players: Players,
    inputs: Res<PlayerInputs>,
    names: Res<InputActionNames>,
    views: CharacterViews,
    mut characters: Query<(
        &CharacterMovement,
        Option<&CharacterMovementRuntime>,
        &mut CharacterMoveInput,
    )>,
    mut jumps: Sender<CharacterJumpRequest>,
) {
    let actions = &names.character;
    for (_, player) in players.iter() {
        let Some(entity) = players.controlled_by(player) else {
            continue;
        };
        let Some((character, run, asked)) = characters.get_mut(entity) else {
            continue;
        };
        if !character.enabled || steering.is_elsewhere(entity) {
            continue;
        }
        if let Some(yaw) = views.yaw_of(entity, &players) {
            asked.reference_yaw_rad = yaw;
        }
        let input = inputs.for_player(player);
        let is_down =
            |action: Option<StringId>| action.is_some_and(|action| input.is_action_down(action));
        asked.move_input = input.move_vector;
        asked.crouch = is_down(actions.crouch);
        asked.move_speed_mps = if run.is_some_and(|run| run.using_crouch_shape) {
            character.crouch_speed_mps
        } else if is_down(actions.sprint) {
            character.sprint_speed_mps
        } else {
            character.walk_speed_mps
        };
        if (actions.jump).is_some_and(|jump| input.was_action_pressed(jump)) {
            jumps.send(CharacterJumpRequest {
                target: entities.make_ref(entity),
            });
        }
    }
}
