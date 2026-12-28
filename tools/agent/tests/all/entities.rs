//! Commands that make and change single entities.

use plana_asset::builtin_primitives::{
    BOX_MESH_PATH, BUILTIN_MESH_PATHS, CAPSULE_MESH_PATH, CONE_MESH_PATH, CYLINDER_MESH_PATH,
    PLANE_MESH_PATH, PrimitiveMesh, RAMP_MESH_PATH, SPHERE_MESH_PATH, build_builtin_mesh,
};
use plana_core::math::{Quat, Vec3, WorldPosition};
use plana_core::reflect::{FieldFilter, FieldValue};
use plana_core::uuid::Uuid;
use plana_physics::components::{Collider, ColliderShapeKind};
use plana_physics::queries::{Physics, Raycast};
use plana_physics::surface::SurfaceType;
use plana_world::components::{GlobalTransform, Mesh, Transform};
use serde_json::{Value, json};

use crate::yard::{
    self, FENCE, FIRST_LAMP as LAMP, MOVER, POST, Yard, at, child_of, count, drifting, text, uuid,
};

const NOBODY: &str = "018f3a10-0000-4000-8000-0000000000b9";

#[test]
fn a_target_is_a_uuid_or_the_name_of_one_entity() {
    let mut yard = Yard::plain();
    yard.refusal("entity_patch", json!({ "name": "Post" }));
    yard.refusal("entity_inspect", json!({ "name": "Post" }));
    let refused = yard.refusal("entity_patch", json!({ "entity_id": 1, "name": "x" }));
    assert!(refused.contains("entity_id"), "{refused}");
    yard.run("entity_patch", json!({ "uuid": POST, "name": "Found" }));
    assert_eq!(yard.uuid_of("Found"), POST);

    yard.run("entity_inspect", json!({ "uuid": "Found" }));
    let refused = yard.refusal("entity_inspect", json!({ "uuid": "Nobody" }));
    let told = "'Nobody' is neither a uuid nor the name of an entity";
    assert!(refused.contains(told), "{refused}");
    yard.run("entity_spawn", json!({ "name": "Found" }));
    let refused = yard.refusal("entity_despawn", json!({ "uuid": "Found" }));
    assert!(
        refused.contains("2 entities are named 'Found'"),
        "{refused}"
    );
    assert!(refused.contains(POST), "{refused}");
    for gone in [NOBODY, ""] {
        let refused = yard.refusal("entity_inspect", json!({ "uuid": gone }));
        assert_ne!(refused, "");
    }
    let refused = yard.refusal("entity_inspect", json!({ "uuid": NOBODY }));
    assert!(refused.contains("no alive entity"), "{refused}");
}

#[test]
fn a_new_entity_gets_a_random_uuid_and_not_the_next_one_of_the_game() {
    let spawn = || {
        let mut yard = Yard::plain();
        let made = yard.make("entity_spawn", json!({ "name": "Crate" }));
        let seed = yard.world().entities().seed();
        assert_ne!(uuid(&made), Uuid::from_seed(seed, 1));
        made
    };
    assert_ne!(spawn(), spawn());
}

#[test]
fn a_uuid_is_well_formed_and_free() {
    let mut yard = Yard::plain();
    let refused = yard.refusal("entity_spawn", json!({ "uuid": "not-a-uuid" }));
    let told = "invalid 'uuid' format (expected non-zero 8-4-4-4-12 hex)";
    assert_eq!(refused, told);
    let taken = json!({ "uuid": POST, "components": { "Tag": { "tag": "second" } } });
    let refused = yard.refusal("entity_spawn", taken);
    let told = format!("an entity with uuid {POST} already exists; use entity_patch to change it");
    assert_eq!(refused, told);
    assert!(!yard.has_edits());
}

#[test]
fn an_edit_moves_a_body_that_only_physics_moves() {
    let mut body = drifting([0.0; 3]);
    body["Transform"] = json!({});
    let mut yard = Yard::of_scene(
        &json!({ "schema_version": 5, "scene_name": "yard", "entities": [
        { "uuid": MOVER, "name": "Ball", "components": body },
    ] }),
    );
    yard.step(2);
    yard.game_moves(MOVER, 4.0);
    yard.step(1);
    assert_eq!(yard.x_of(MOVER), 0.0);

    yard.patch(MOVER, at(4.0));
    let global = yard.world().expect::<GlobalTransform>(yard.entity(MOVER));
    assert_eq!(global.position.x, 4.0);
    yard.step(1);
    assert_eq!(yard.x_of(MOVER), 4.0);
}

#[test]
fn a_patch_with_one_mistake_changes_nothing() {
    let mut yard = Yard::plain();
    let before = yard.capture();
    let half_right = json!({ "uuid": POST, "name": "Changed", "components": {
        "Transform": { "position": [99.0, 99.0, 99.0] },
        "Projection": { "fov_y_deg": "not_a_number" },
    } });
    yard.refusal("entity_patch", half_right);
    let refused = yard.refusal(
        "entity_patch",
        json!({ "uuid": POST, "name": "Changed", "remove_components": ["NoSuchComponent"] }),
    );
    assert_eq!(refused, "unknown component type 'NoSuchComponent'");
    let refused = yard.refusal(
        "entity_patch",
        json!({ "uuid": POST, "name": "Changed", "remove_components": ["RigidBodyRuntime"] }),
    );
    let told = "RigidBodyRuntime is engine state only its module adds or removes";
    assert_eq!(refused, told);
    assert_eq!(yard.capture(), before);
}

#[test]
fn an_entity_under_a_parent_takes_no_derived_or_broken_place() {
    let mut yard = Yard::plain();
    yard.patch(
        LAMP,
        json!({ "Transform": { "position": [0.0, 2.0, 0.0] } }),
    );
    yard.refusal(
        "entity_patch",
        json!({ "uuid": LAMP, "look_at": [0.0, 0.0, 10.0] }),
    );

    // It aims from where the entity stands, not from the origin.
    let mut looking = json!({ "uuid": POST, "look_at": [5.0, 0.0, 10.0] });
    looking["components"] = at(5.0);
    yard.run("entity_patch", looking);
    let post = yard.world().expect::<Transform>(yard.entity(POST));
    let facing = post.forward();
    assert!((facing - Vec3::new(0.0, 0.0, 1.0)).length() < 1e-4);

    let mut refusal = |uuid, components| {
        let params = json!({ "uuid": uuid, "components": components });
        yard.refusal("entity_patch", params)
    };
    let refused = refusal(LAMP, json!({ "RigidBody": {} }));
    assert!(refused.contains("RigidBody"), "{refused}");
    refusal(LAMP, child_of(NOBODY));
    refusal(LAMP, child_of(LAMP));
    let refused = refusal(POST, child_of(LAMP));
    assert!(refused.contains("cycle"), "{refused}");

    yard.patch(LAMP, child_of("00000000-0000-0000-0000-000000000000"));
    yard.move_to(LAMP, 5.0);
}

#[test]
fn an_entity_looks_at_a_point_or_has_a_rotation() {
    let mut yard = Yard::plain();
    let both = |uuid| {
        json!({
            "uuid": uuid, "look_at": [0.0, 0.0, 5.0],
            "components": { "Transform": { "rotation": [0.0, 90.0, 0.0] } },
        })
    };
    let told =
        "look_at and Transform.rotation both set the entity's rotation; give only one of them";
    assert_eq!(yard.refusal("entity_spawn", both(FENCE)), told);
    assert_eq!(yard.refusal("entity_patch", both(POST)), told);
}

// Places in the space of an entity.

const YAW_LEFT: [f32; 3] = [0.0, 90.0, 0.0];

fn quat_of(value: &Value) -> Quat {
    Quat::from_json(&crate::yard::to_json(value), FieldFilter::All).unwrap()
}
#[track_caller]
fn assert_position(value: &Value, expected: [f64; 3]) {
    for (actual, expected) in value.as_array().unwrap().iter().zip(expected) {
        assert!(
            (actual.as_f64().unwrap() - expected).abs() < 1e-5,
            "{value}"
        );
    }
}
fn spawn_at(yard: &mut Yard, transform: &Value) -> String {
    let params = json!({ "components": { "Transform": transform } });
    yard.make("entity_spawn", params)
}
/// At (1, 0, 2), turned to the left.
fn spawn_anchor(yard: &mut Yard) -> String {
    let place = json!({ "position": [1.0, 0.0, 2.0], "rotation": YAW_LEFT });
    spawn_at(yard, &place)
}

#[test]
fn points_are_placed_in_the_space_of_an_anchor() {
    let mut yard = Yard::plain();
    let anchor = spawn_anchor(&mut yard);
    let points = json!([
        { "position": [0.0, 0.0, -2.0] },
        { "position": [1.0, 0.5, 0.0] },
        { "position": [0.0, 0.0, 0.0], "rotation": YAW_LEFT },
    ]);
    let params = json!({ "uuid": anchor, "points": points });
    let answer = yard.run("entity_local_to_world", params);
    assert_eq!(answer["anchor"]["uuid"], anchor);
    let points = answer["points"].as_array().unwrap();
    assert_eq!(points.len(), 3);
    assert_position(&points[0]["position"], [-1.0, 0.0, 2.0]);
    let yaw_left = quat_of(&json!(YAW_LEFT));
    assert!((quat_of(&points[0]["rotation"]).dot(yaw_left).abs() - 1.0).abs() < 1e-5);
    assert_position(&points[1]["position"], [1.0, 0.5, 1.0]);
    let front = quat_of(&points[2]["rotation"]) * Vec3::NEG_Z;
    assert!((front - Vec3::new(0.0, 0.0, 1.0)).length() < 1e-5);

    // The answer goes into entity_spawn as it is.
    let placed = spawn_at(&mut yard, &points[0]);
    yard.step(1);
    let place = yard.world().expect::<GlobalTransform>(yard.entity(&placed));
    let offset = place
        .position
        .offset_from(WorldPosition::new(-1.0, 0.0, 2.0));
    assert!(offset.length() < 1e-5);
    assert!(place.rotation.dot(yaw_left).abs() > 1.0 - 1e-5);
}

#[test]
fn the_front_tilts_with_the_anchor_and_does_not_stretch_with_its_scale() {
    let mut yard = Yard::plain();
    let place = json!({
        "position": [0.0, 3.0, 0.0], "rotation": [-30.0, 0.0, 0.0], "scale": [2.0, 2.0, 2.0],
    });
    let camera = spawn_at(&mut yard, &place);
    let params = json!({ "uuid": camera, "points": [{ "position": [0.0, 0.0, -2.0] }] });
    let answer = yard.run("entity_local_to_world", params);
    let expected = [0.0, 3.0 - 1.0, -2.0 * 0.866_025_4];
    assert_position(&answer["points"][0]["position"], expected);
}

#[test]
fn points_without_a_usable_anchor_or_rotation_are_refused() {
    let mut yard = Yard::plain();
    let anchor = spawn_anchor(&mut yard);
    let bare = yard.make("entity_spawn", json!({ "name": "Bare" }));
    let front = json!([{ "position": [0.0, 0.0, -1.0] }]);
    let no_turn = json!([{ "position": [0.0, 0.0, 0.0], "rotation": [1.0, 0.0, 0.0, 0.0] }]);
    for (params, told) in [
        (
            json!({ "uuid": NOBODY, "points": front }),
            "no alive entity",
        ),
        (json!({ "uuid": bare, "points": front }), "no Transform"),
        (json!({ "name": "Bare", "points": front }), "name"),
        (json!({ "uuid": anchor, "points": [] }), "points"),
        (
            json!({ "uuid": anchor, "points": [{ "position": [0.0, 1.0] }] }),
            "position",
        ),
        (json!({ "uuid": anchor, "points": no_turn }), "rotation"),
    ] {
        let refused = yard.refusal("entity_local_to_world", params);
        assert!(refused.contains(told), "{refused}");
    }
}

// Primitives.

/// To the nearest triangle that is drawn, from either side.
fn distance_to_mesh(mesh: &PrimitiveMesh, scale: Vec3, from: Vec3, to: Vec3) -> Option<f32> {
    let corner = |index: u32| mesh.vertices[index as usize].position * scale;
    let mut distances = Vec::new();
    let (triangles, _) = mesh.indices.as_chunks::<3>();
    for triangle in triangles {
        let [a, b, c] = triangle.map(corner);
        let (edge_b, edge_c) = (b - a, c - a);
        let cross = to.cross(edge_c);
        let determinant = edge_b.dot(cross);
        if determinant.abs() < 1.0e-8 {
            continue;
        }
        let from_a = from - a;
        let u = from_a.dot(cross) / determinant;
        let side = from_a.cross(edge_b);
        let v = to.dot(side) / determinant;
        let distance_m = edge_c.dot(side) / determinant;
        if u >= 0.0 && v >= 0.0 && u + v <= 1.0 && distance_m > 0.0 {
            distances.push(distance_m);
        }
    }
    distances.into_iter().reduce(f32::min)
}

#[track_caller]
fn assert_collides_where_drawn(path: &str, scale: Vec3) {
    const START_M: f32 = 10.0;
    let mut yard = Yard::of_scene(&json!({ "schema_version": 5, "entities": [] }));
    let spawned = json!({
        "primitive": path, "components": { "Transform": { "scale": [scale.x, scale.y, scale.z] } },
    });
    let spawned = yard.make("entity_spawn", spawned);
    yard.step(1);
    let mesh = build_builtin_mesh(path).unwrap();
    // Off the center, so that the rays do not run along the edges between triangles.
    for (from, to) in [
        (Vec3::new(0.13, START_M, 0.07), Vec3::new(0.0, -1.0, 0.0)),
        (Vec3::new(-0.31, START_M, 0.24), Vec3::new(0.0, -1.0, 0.0)),
        (Vec3::new(START_M, -0.11, 0.07), Vec3::new(-1.0, 0.0, 0.0)),
        (Vec3::new(-START_M, -0.23, -0.12), Vec3::new(1.0, 0.0, 0.0)),
        (Vec3::new(0.09, -0.17, START_M), Vec3::new(0.0, 0.0, -1.0)),
        (Vec3::new(-0.14, -0.08, -START_M), Vec3::new(0.0, 0.0, 1.0)),
    ] {
        let drawn = distance_to_mesh(&mesh, scale, from, to);
        let ray = Raycast {
            origin: WorldPosition::default() + from.as_dvec3(),
            direction: to,
            ..Raycast::default()
        };
        let physics = Physics::of(yard.world()).unwrap();
        let hit = physics.raycast_closest(&ray);
        // The plane is drawn without thickness, so only its collider has sides.
        if path == PLANE_MESH_PATH && drawn.is_none() {
            continue;
        }
        let what = format!("{path} at scale {scale:?} from {from:?}: drawn {drawn:?}, {hit:?}");
        assert_eq!(hit.is_some(), drawn.is_some(), "{what}");
        if let (Some(hit), Some(drawn)) = (hit, drawn) {
            assert_eq!(hit.entity, yard.entity(&spawned), "{what}");
            assert!((hit.distance_m - f64::from(drawn)).abs() < 0.03, "{what}");
        }
    }
}

#[test]
fn a_primitive_collides_where_it_is_drawn() {
    for path in BUILTIN_MESH_PATHS {
        assert_collides_where_drawn(path, Vec3::splat(1.0));
        assert_collides_where_drawn(path, Vec3::splat(2.0));
    }
    for path in [
        BOX_MESH_PATH,
        PLANE_MESH_PATH,
        CONE_MESH_PATH,
        RAMP_MESH_PATH,
    ] {
        assert_collides_where_drawn(path, Vec3::new(3.0, 1.5, 2.0));
    }
    assert_collides_where_drawn(CYLINDER_MESH_PATH, Vec3::new(2.0, 4.0, 2.0));
}

#[test]
fn the_fields_that_are_given_go_over_those_of_the_primitive() {
    let mut yard = Yard::plain();
    for path in [CONE_MESH_PATH, CYLINDER_MESH_PATH] {
        let metal = json!({
            "primitive": path, "components": { "Collider": { "surface": "Metal" } },
        });
        let metal = yard.make("entity_spawn", metal);
        let collider = yard.world().expect::<Collider>(yard.entity(&metal));
        assert_eq!(collider.surface, SurfaceType::Metal);
        assert_eq!(collider.shape, ColliderShapeKind::ConvexHull);
        assert_eq!(collider.mesh_asset_path.as_deref(), Some(path));
    }

    // A Collider needs an entity without a parent.
    let part = json!({
        "primitive": SPHERE_MESH_PATH,
        "components": { "Transform": {}, "ChildOf": { "parent": POST } },
    });
    let part = yard.make("entity_spawn", part);
    let part = yard.entity(&part);
    let mesh = yard.world().expect::<Mesh>(part);
    assert_eq!(mesh.mesh_asset_path.as_deref(), Some(SPHERE_MESH_PATH));
    assert!(!yard.world().has::<Collider>(part));

    let torus = json!({ "primitive": "engine://primitives/torus" });
    let refused = yard.refusal("entity_spawn", torus);
    assert!(refused.contains(CAPSULE_MESH_PATH), "{refused}");
}

#[test]
fn components_that_are_no_object_are_refused() {
    let mut yard = Yard::with_prefabs();
    let odd = json!({ "primitive": CONE_MESH_PATH, "components": -1 });
    let refused = yard.refusal("entity_spawn", odd.clone());
    assert!(refused.contains("must be a JSON object"), "{refused}");

    // An open prefab puts every new entity under its root.
    yard.run("scene_load", json!({ "path": yard::LAMP }));
    let refused = yard.refusal("entity_spawn", odd);
    assert!(refused.contains("must be a JSON object"), "{refused}");
}

#[test]
fn a_despawn_names_everything_that_went() {
    let mut yard = Yard::plain();
    let gone = yard.run("entity_despawn", json!({ "uuid": POST }));
    assert_eq!(gone["despawned_uuids"], json!([POST, LAMP]));
    let refused = yard.refusal("entity_duplicate", json!({ "uuid": POST }));
    assert!(refused.contains("no alive entity"), "{refused}");
    let undone = yard.undo();
    assert_eq!(count(&undone["revived_uuids"]), 2);
    assert!(text(&undone["summary"]).contains("2 entities"), "{undone}");
}
