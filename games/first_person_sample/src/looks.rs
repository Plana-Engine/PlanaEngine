use plana_anim::components::LeaderPose;
use plana_core::asset_path::UiScreenPath;
use plana_core::math::rotation_facing;
use plana_gameplay::camera_rig::FirstPersonCamera;
use plana_gameplay::player::Players;
use plana_gameplay::ui::OpenScreenRequest;
use plana_world::SystemParam;
use plana_world::components::{ChildOf, Transform, Visibility, VisibilityMode};
use plana_world::entity::EntityId;
use plana_world::prefab::SpawnOptions;
use plana_world::query::Query;
use plana_world::world::params::Sender;
use plana_world::world::{Commands, Entities};

use crate::{FirstPersonModel, Projectile, ProjectileLauncher, WeaponHolder};

/// The first-person cameras on this machine and the characters they look out of.
#[derive(SystemParam)]
pub struct FirstPersonViews<'w> {
    players: Players<'w>,
    cameras: Query<'w, (EntityId, &'static FirstPersonCamera, &'static Transform)>,
}

impl FirstPersonViews<'_> {
    pub fn of(&self, character: EntityId) -> Option<(EntityId, &Transform)> {
        self.cameras
            .iter()
            .find(|(_, camera, _)| self.character_of(camera) == Some(character))
            .map(|(entity, _, eye)| (entity, eye))
    }
    fn character_of(&self, camera: &FirstPersonCamera) -> Option<EntityId> {
        self.players
            .followed(&camera.target, camera.follow_player_slot)
            .filter(|_| camera.enabled)
    }
}

pub fn show_first_person_models(
    entities: &Entities,
    views: FirstPersonViews,
    holders: Query<&WeaponHolder>,
    launchers: Query<&ProjectileLauncher>,
    models: Query<(EntityId, &FirstPersonModel, &ChildOf)>,
    commands: Commands,
    mut screens: Sender<OpenScreenRequest>,
) {
    for (camera_entity, camera, _) in &views.cameras {
        let weapon = views
            .character_of(camera)
            .and_then(|character| holders.get(character))
            .and_then(|holder| entities.resolve(&holder.equipped));
        let camera = entities.make_ref(camera_entity);
        let mut is_shown = false;
        for (entity, model, _) in models.iter().filter(|(_, _, on)| on.parent == camera) {
            if weapon.is_some() && entities.resolve(&model.weapon) == weapon {
                is_shown = true;
            } else {
                commands.despawn(entity);
            }
        }
        let Some(weapon) = weapon.filter(|_| !is_shown) else {
            continue;
        };
        let Some(launcher) = launchers.get(weapon) else {
            continue;
        };
        if !launcher.first_person_model.is_set() {
            continue;
        }
        let weapon = entities.make_ref(weapon);
        let options = SpawnOptions::under(camera)
            .edit_root::<FirstPersonModel>(move |model| model.weapon = weapon);
        commands.spawn_prefab(&launcher.first_person_model, options);
        screens.send(OpenScreenRequest {
            path: UiScreenPath::from_text("game://ui/crosshair.ui.json"),
        });
    }
}

/// Only the others see a player's body.
pub fn hide_own_body(
    entities: &Entities,
    views: FirstPersonViews,
    mut bodies: Query<(&LeaderPose, &mut Visibility)>,
) {
    for (body, mut shown) in &mut bodies {
        let is_own = entities
            .resolve(&body.leader)
            .is_some_and(|character| views.of(character).is_some());
        let value = if is_own {
            VisibilityMode::Hidden
        } else {
            VisibilityMode::Inherited
        };
        shown.set(Visibility { value });
    }
}

pub fn show_impacts(
    entities: &Entities,
    mut balls: Query<&mut Projectile>,
    launchers: Query<&ProjectileLauncher>,
    commands: Commands,
) {
    for ball in &mut balls {
        if ball.showed_impact || !ball.first_hit.is_set() {
            continue;
        }
        ball.showed_impact = true;
        let launcher = entities
            .resolve(&ball.launcher)
            .and_then(|launcher| launchers.get(launcher));
        if let Some(launcher) = launcher.filter(|launcher| launcher.impact_effect.is_set()) {
            let options =
                SpawnOptions::at(ball.hit_position).with_rotation(rotation_facing(ball.hit_normal));
            commands.spawn_prefab(&launcher.impact_effect, options);
        }
    }
}
