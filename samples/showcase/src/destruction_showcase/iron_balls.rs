//! Throws iron balls where the player points. The pieces and what falls after them are up to the engine: this file only
//! sends a BreakRequest for what a ball is about to hit.

use plana_core::asset_path::{PrefabPath, ScenePath, UiScreenPath};
use plana_core::string_id::StringId;
use plana_gameplay::game::{GameSystems, GameTypes};
use plana_gameplay::game_state::{GameQuitRequest, SceneLoadRequest};
use plana_gameplay::player::{PlayerInputs, Players};
use plana_gameplay::ui::OpenScreenRequest;
use plana_physics::breakable::{BreakRequest, Breakable};
use plana_physics::components::{Collider, RigidBody, RigidBodyRuntime};
use plana_physics::queries::{Physics, PhysicsQueryFilter, ProbeShape, ShapeSweep};
use plana_world::components::Transform;
use plana_world::entity::EntityId;
use plana_world::prefab::SpawnOptions;
use plana_world::query::{Query, With};
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world::params::{Res, Sender};
use plana_world::world::{Commands, Entities};
use plana_world::{Component, Reflect};

/// Destruction showcase: the player's iron balls, and the scene that stands everything up again
#[derive(Clone, Debug, Reflect, Component)]
pub struct BallThrower {
    pub ball: PrefabPath,
    #[field(default = 24.0, at_least = 0.0)]
    pub speed_mps: f32,
    pub screen: UiScreenPath,
    pub scene: ScenePath,
    #[field(transient, read_only)]
    pub opened: bool,
}

/// Destruction showcase: breaks what it flies into
#[derive(Clone, Debug, Reflect, Component)]
#[component(requires(RigidBody, Collider))]
pub struct IronBall {
    /// How far around the hit pieces come loose
    #[field(default = 0.35, at_least = 0.0)]
    pub break_radius_m: f32,
    /// A slower ball breaks nothing
    #[field(default = 6.0, at_least = 0.0)]
    pub least_speed_mps: f32,
    pub remaining_sec: f32,
}

fn throw_balls(
    players: Players,
    inputs: Res<PlayerInputs>,
    mut throwers: Query<&mut BallThrower>,
    mut screens: Sender<OpenScreenRequest>,
    mut scenes: Sender<SceneLoadRequest>,
    mut quits: Sender<GameQuitRequest>,
    commands: Commands,
) {
    /// The ball appears in front of the lens.
    const START_M: f32 = 0.8;
    for thrower in &mut throwers {
        if !thrower.opened {
            thrower.opened = true;
            screens.send(OpenScreenRequest {
                path: thrower.screen.clone(),
            });
        }
        for (_, player) in players.iter() {
            let input = inputs.for_player(player);
            if input.was_action_pressed(StringId::new("menu")) {
                quits.send(GameQuitRequest {});
            }
            if input.was_action_pressed(StringId::new("start_over")) {
                scenes.send(SceneLoadRequest {
                    path: Some(thrower.scene.clone()),
                    ..SceneLoadRequest::default()
                });
            }
            let pointer = input.pointer.filter(|pointer| !pointer.over_ui);
            if let Some(pointer) = pointer
                && input.was_action_pressed(StringId::new("throw"))
            {
                let direction = pointer.ray_direction;
                let start = pointer.ray_origin.translated(direction * START_M);
                let velocity_mps = direction * thrower.speed_mps;
                let ball = SpawnOptions::at(start).edit_root::<RigidBody>(move |body| {
                    body.initial_linear_velocity_mps = velocity_mps;
                });
                commands.spawn_prefab(&thrower.ball, ball);
            }
        }
    }
}

/// Looks one tick ahead, so the ball flies on through the hole.
fn break_what_is_ahead(
    entities: &Entities,
    time: Res<FixedTime>,
    physics: Physics,
    mut balls: Query<(
        EntityId,
        &mut IronBall,
        &Transform,
        &Collider,
        &RigidBody,
        &RigidBodyRuntime,
    )>,
    breakables: Query<EntityId, With<Breakable>>,
    mut breaks: Sender<BreakRequest>,
    commands: Commands,
) {
    for (entity, ball, place, collider, body, motion) in &mut balls {
        ball.remaining_sec -= time.delta_sec;
        if ball.remaining_sec <= 0.0 {
            commands.despawn(entity);
        }
        let velocity_mps = motion.linear_velocity_mps;
        if velocity_mps.length() < ball.least_speed_mps {
            continue;
        }
        let way = ShapeSweep {
            shape: ProbeShape::Sphere {
                radius_m: collider.radius_m,
            },
            rotation: place.rotation,
            start: place.position,
            end: place
                .position
                .translated(velocity_mps * time.delta_sec * 1.5),
            filter: PhysicsQueryFilter {
                ignore: &[entity],
                ..PhysicsQueryFilter::default()
            },
        };
        if let Some(hit) = physics.sweep_closest(&way)
            && breakables.contains(hit.entity)
        {
            breaks.send(BreakRequest {
                target: entities.make_ref(hit.entity),
                position: hit.contact_point,
                radius_m: ball.break_radius_m,
                impulse_ns: velocity_mps * body.mass_kg,
            });
        }
    }
}

pub fn register_types(types: &mut GameTypes) {
    types.component::<BallThrower>();
    types.component::<IronBall>();
}

pub fn add_systems(systems: &mut GameSystems) {
    systems.add(SystemStage::PrePhysics, break_what_is_ahead);
    systems.add(SystemStage::Gameplay, throw_balls);
}
