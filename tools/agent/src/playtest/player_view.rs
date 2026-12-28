//! Where the player's character stands and looks, and the look input that turns it toward a point.

use plana_core::bail;
use plana_core::error::{Error, ErrorCode, Result};
use plana_core::json::Json;
use plana_core::math::{Vec3, WorldPosition, safe_normalize, wrap_signed_rad, yaw_rad_of};
use plana_gameplay::camera_rig::{
    FirstPersonCamera, FirstPersonCameraRuntime, ThirdPersonCamera, ThirdPersonCameraRuntime,
};
use plana_gameplay::player::Player;
use plana_world::components::{GlobalTransform, Name, Transform};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::world::World;

use super::scenario::Target;

pub(super) struct PlayerView {
    pub feet: WorldPosition,
    pub eye: WorldPosition,
    forward: Vec3,
    sensitivity_deg_per_unit: f32,
}

fn not_found(message: impl Into<String>) -> Error {
    Error::new(ErrorCode::NotFound, message)
}

fn the_only<T>(found: impl Iterator<Item = T>, what: &str) -> Result<T> {
    let mut found: Vec<T> = found.collect();
    match found.pop() {
        Some(only) if found.is_empty() => Ok(only),
        last => {
            let count = found.len() + usize::from(last.is_some());
            Err(not_found(format!(
                "{what}: found {count} entities, not one"
            )))
        }
    }
}

pub(super) fn find_position(world: &World, target: &Target) -> Result<WorldPosition> {
    let wanted = match target {
        Target::Position(position) => return Ok(*position),
        Target::Entity(name) => name,
    };
    let named = world.query::<(EntityId, &Name)>().into_iter();
    let named = named.filter(|(_, name)| name.name == *wanted);
    let (entity, _) = the_only(named, wanted)?;
    let global = world.get::<GlobalTransform>(entity);
    let position = global.map(|global| global.position);
    position
        .or_else(|| Some(world.get::<Transform>(entity)?.position))
        .ok_or_else(|| not_found(format!("'{wanted}' has no position")))
}

fn pitch_down_rad_of(unit: Vec3) -> f32 {
    (-unit.y).clamp(-1.0, 1.0).asin()
}

impl PlayerView {
    pub fn read(world: &World) -> Result<Self> {
        let player = the_only(world.query::<&Player>().into_iter(), "the player")?;
        let character = world.entities().resolve(&player.controlled);
        let character = character.ok_or_else(|| not_found("the player controls no character"))?;
        let Some(body) = world.get::<Transform>(character) else {
            return Err(not_found(
                "the player's character has no Transform position",
            ));
        };
        let follows_character =
            |followed: &Option<EntityRef>| world.entities().resolve(followed) == Some(character);
        let first_person = world
            .query::<(
                &FirstPersonCamera,
                &FirstPersonCameraRuntime,
                &GlobalTransform,
            )>()
            .into_iter()
            .find(|(rig, state, _)| rig.enabled && follows_character(&state.followed))
            .map(|(rig, _, place)| (rig.look_sensitivity_deg_per_unit, place));
        let third_person = || {
            world
                .query::<(
                    &ThirdPersonCamera,
                    &ThirdPersonCameraRuntime,
                    &GlobalTransform,
                )>()
                .into_iter()
                .find(|(rig, state, _)| rig.enabled && follows_character(&state.followed))
                .map(|(rig, _, place)| (rig.look_sensitivity_deg_per_unit, place))
        };
        let Some((sensitivity_deg_per_unit, camera)) = first_person.or_else(third_person) else {
            return Err(not_found(
                "no enabled FirstPersonCamera or ThirdPersonCamera follows the player's character",
            ));
        };
        if sensitivity_deg_per_unit <= 0.0 {
            bail!("the player camera rig turns by 0 per look unit");
        }
        Ok(Self {
            feet: body.position,
            eye: camera.position,
            forward: camera.rotation * Vec3::NEG_Z,
            sensitivity_deg_per_unit,
        })
    }

    fn turn_input(&self, wanted: Vec3) -> f32 {
        let turn_rad = wrap_signed_rad(yaw_rad_of(wanted) - yaw_rad_of(self.forward));
        -turn_rad.to_degrees() / self.sensitivity_deg_per_unit
    }

    /// The `look_delta` that makes the camera look along the direction.
    pub fn look_along(&self, direction: Vec3) -> Json {
        let wanted = safe_normalize(direction, self.forward);
        let down_rad = pitch_down_rad_of(wanted) - pitch_down_rad_of(self.forward);
        let down = down_rad.to_degrees() / self.sensitivity_deg_per_unit;
        Json::from(vec![self.turn_input(wanted), down])
    }

    /// The `look_delta` that turns the camera along the direction and leaves its pitch as it is.
    pub fn turn_along(&self, direction: Vec3) -> Json {
        let wanted = safe_normalize(direction, self.forward);
        Json::from(vec![self.turn_input(wanted), 0.0])
    }
}
