use plana_core::json::Json;
use plana_core::reflect::Reflect;
use plana_core::string_id::StringId;
use plana_physics::character::{CharacterController, CharacterMoveInput};
use plana_physics::components::{Collider, CollisionMessage, RigidBody};
use plana_physics::layers::LayerMask;
use plana_physics::ragdoll::{Ragdoll, RagdollRuntime, RagdollState};
use plana_physics::surface::{SurfaceMaterialsParams, SurfaceType};
use plana_world::NamedEnum;

use crate::{Stage, ball_of, box_of};

#[test]
fn defaults_are_the_ones_of_the_scenes() {
    let body = RigidBody::default();
    assert_eq!((body.mass_kg, body.gravity_scale), (25.0, 1.0));
    assert!(body.enabled && body.allow_sleeping);
    let collider = Collider::default();
    assert_eq!(collider.layer, StringId::new("default"));
    assert_eq!(collider.override_friction, -1.0);
    let character = CharacterController::default();
    assert_eq!(character.max_step_height_m, 0.42);
    assert_eq!(CharacterMoveInput::default().move_speed_mps, 1.6);
    assert_eq!(Ragdoll::default().total_mass_kg, 75.0);
    assert_eq!(CollisionMessage::NAME, "CollisionMessage");
}

#[test]
fn every_surface_has_its_material() {
    let materials = SurfaceMaterialsParams::default();
    assert_eq!(materials.of(SurfaceType::Ice).friction, 0.1);
    assert_eq!(materials.of(SurfaceType::Rubber).restitution, 0.55);
    for (name, surface) in SurfaceType::ALL {
        assert_eq!(SurfaceType::from_name(name), Some(*surface));
    }
}

#[test]
fn a_ragdoll_is_drawn_with_the_bounds_of_its_state() {
    let mut runtime = RagdollRuntime::default();
    assert_eq!(runtime.draw_bounds_radius_m(), 0.0);
    runtime.state = RagdollState::ActivePhysics;
    assert_eq!(runtime.draw_bounds_radius_m(), 1.25);
    runtime.state = RagdollState::GettingUpFaceUp;
    assert_eq!(runtime.draw_bounds_radius_m(), 1.85);
}

#[test]
fn layers_of_the_project_collide_when_either_side_names_the_pair() {
    let mut stage = Stage::new();
    let layers = br#"{"Layers": {"enemy_hitbox": {"CollidesWith": []},
        "projectile": {"CollidesWith": ["default", "enemy_hitbox"]}}}"#;
    let layers = Json::parse(layers).unwrap();
    stage.world.patch_tuning("physics_layers", &layers).unwrap();
    let on = |collider: Collider, layer| Collider {
        layer: StringId::new(layer),
        ..collider
    };
    stage.spawn([0.0, 2.0, 0.0], on(box_of([1.0, 0.5, 1.0]), "enemy_hitbox"));
    let prop = stage.spawn_body([-0.5, 3.5, 0.0], ball_of(0.25), RigidBody::default());
    let projectile = on(ball_of(0.25), "projectile");
    let bullet = stage.spawn_body([0.5, 3.5, 0.0], projectile, RigidBody::default());
    stage.step(60);
    assert!(stage.position(prop).y < 1.5, "a prop fell on a hitbox");
    assert!(stage.position(bullet).y > 2.6, "a bullet passed a hitbox");

    let physics = stage.physics();
    let hitboxes = physics.world().layer_mask([StringId::new("enemy_hitbox")]);
    let unknown = physics.world().layer_mask([StringId::new("no_such_layer")]);
    assert!(!hitboxes.is_empty() && hitboxes != LayerMask::ALL);
    assert_eq!(unknown, LayerMask::NONE);
    let default = physics.world().layer_mask([StringId::new("default")]);
    assert_eq!(physics.world().wall_layers(), default);
}
