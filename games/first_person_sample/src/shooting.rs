use plana_core::asset_path::PrefabPath;
use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_core::string_id::StringId;
use plana_gameplay::player::{PlayerInputs, Players};
use plana_physics::character::CharacterController;
use plana_physics::components::{CollisionMessage, RigidBody};
use plana_physics::queries::{Physics, PhysicsQueryFilter, ProbeShape, ShapeSweep};
use plana_world::components::{ChildOf, ParticleBurstRequest};
use plana_world::entity::{EntityId, EntityRef};
use plana_world::prefab::SpawnOptions;
use plana_world::query::Query;
use plana_world::time::FixedTime;
use plana_world::world::params::{Messages, Res, Sender};
use plana_world::world::{Commands, Entities};

use crate::looks::FirstPersonViews;
use crate::{FirstPersonModel, Projectile, ProjectileLauncher, WeaponHolder};

#[allow(clippy::too_many_arguments)]
pub fn fire_projectiles(
    entities: &Entities,
    players: Players,
    characters: Query<(&CharacterController, &WeaponHolder)>,
    mut launchers: Query<&mut ProjectileLauncher>,
    views: FirstPersonViews,
    models: Query<&FirstPersonModel>,
    inputs: Res<PlayerInputs>,
    time: Res<FixedTime>,
    mut bursts: Sender<ParticleBurstRequest>,
) {
    for launcher in &mut launchers {
        launcher.cooldown_remaining_sec =
            (launcher.cooldown_remaining_sec - time.delta_sec).max(0.0);
    }

    let fire = StringId::new("primary_action");
    for (_, player) in players.iter() {
        let Some(character) = players.controlled_by(player) else {
            continue;
        };
        let Some((controller, holder)) = characters.get(character) else {
            continue;
        };
        let Some(launcher) = entities
            .resolve(&holder.equipped)
            .and_then(|weapon| launchers.get_mut(weapon))
        else {
            continue;
        };
        if !controller.enabled
            || !launcher.enabled
            || launcher.cooldown_remaining_sec > 0.0
            || !inputs.for_player(player).was_action_pressed(fire)
        {
            continue;
        }
        let Some((_, eye)) = views.of(character) else {
            continue;
        };
        launcher.shots_fired = launcher.shots_fired.wrapping_add(1);
        launcher.aim_position = eye.position;
        launcher.aim_direction = eye.forward();
        launcher.cooldown_remaining_sec = launcher.fire_interval_sec;
        for model in models
            .iter()
            .filter(|model| Some(model.weapon) == holder.equipped)
        {
            if let Some(effect) = model.muzzle_flash {
                bursts.send(ParticleBurstRequest { effect });
            }
        }
    }
}

/// Also for the shots that another machine fired.
pub fn launch_projectiles(
    entities: &Entities,
    mut weapons: Query<(EntityId, &mut ProjectileLauncher, &ChildOf)>,
    mut balls: Query<(EntityId, &mut Projectile)>,
    physics: Physics,
    time: Res<FixedTime>,
    commands: Commands,
) {
    for (entity, ball) in &mut balls {
        let was_alive = ball.remaining_lifetime_sec > 0.0;
        ball.remaining_lifetime_sec = (ball.remaining_lifetime_sec - time.delta_sec).max(0.0);
        if was_alive && ball.remaining_lifetime_sec <= 0.0 {
            commands.despawn(entity);
        }
    }

    for (weapon, launcher, held_by) in &mut weapons {
        if launcher.shots_launched == launcher.shots_fired {
            continue;
        }
        launcher.shots_launched = launcher.shots_fired;
        let weapon = entities.make_ref(weapon);

        let mut live: Vec<(EntityId, &mut Projectile)> = (&mut balls)
            .into_iter()
            .filter(|(_, ball)| ball.launcher == weapon && ball.remaining_lifetime_sec > 0.0)
            .collect();
        let limit = launcher.max_live_projectiles as usize;
        if limit > 0
            && live.len() >= limit
            && let Some((entity, oldest)) = live.iter_mut().min_by_key(|(_, ball)| ball.shot_number)
        {
            oldest.remaining_lifetime_sec = 0.0;
            commands.despawn(*entity);
        }

        let start = find_ball_start(&physics, entities.resolve(&held_by.parent), launcher);
        let ball = PrefabPath::from_text("game://prefabs/projectile_ball.prefab.json");
        commands.spawn_prefab(&ball, ball_options(weapon, launcher, start));
    }
}

/// The muzzle, or where the ball meets something on its way there: a wall can stand closer than the muzzle reaches.
fn find_ball_start(
    physics: &Physics,
    shooter: Option<EntityId>,
    launcher: &ProjectileLauncher,
) -> WorldPosition {
    let eye = launcher.aim_position;
    let muzzle = eye.translated(launcher.aim_direction * launcher.muzzle_distance_m);
    let way_out = ShapeSweep {
        shape: ProbeShape::Sphere {
            radius_m: launcher.projectile_radius_m,
        },
        rotation: Quat::IDENTITY,
        start: eye,
        end: muzzle,
        filter: PhysicsQueryFilter {
            ignore: shooter.as_slice(),
            ..PhysicsQueryFilter::default()
        },
    };
    physics
        .sweep_closest(&way_out)
        .map_or(muzzle, |obstacle| obstacle.center)
}

fn ball_options(
    weapon: EntityRef,
    launcher: &ProjectileLauncher,
    start: WorldPosition,
) -> SpawnOptions {
    let mass_kg = launcher.projectile_mass_kg;
    let velocity_mps = launcher.aim_direction * launcher.launch_speed_mps;
    SpawnOptions::at(start)
        .with_scale(Vec3::splat(launcher.projectile_radius_m * 2.0))
        .with_name(format!("Projectile{}", launcher.shots_launched))
        .edit_root::<RigidBody>(move |body| {
            body.mass_kg = mass_kg;
            body.initial_linear_velocity_mps = velocity_mps;
        })
        .with_root(Projectile {
            launcher: weapon,
            remaining_lifetime_sec: launcher.projectile_lifetime_sec,
            shot_number: launcher.shots_launched,
            ..Projectile::default()
        })
}

pub fn record_projectile_hits(
    entities: &Entities,
    contacts: Messages<CollisionMessage>,
    mut balls: Query<&mut Projectile>,
) {
    for contact in contacts.iter() {
        for side in contact.sides(entities) {
            let (Some(ball), Some(other)) = (side.mine, side.other) else {
                continue;
            };
            let Some(ball) = balls.get_mut(ball) else {
                continue;
            };
            if ball.first_hit.is_none() {
                ball.first_hit = entities.find_ref(other);
                ball.hit_position = contact.contact_point;
                ball.hit_normal = -side.normal_to_other;
            }
        }
    }
}
