//! Saving and loading scenes while the game runs.

use plana_ai::navigation::navigation_state::NavigationState;
use plana_physics::components::{Collider, RigidBody};
use plana_world::components::Transform;
use serde_json::{Value, json};

use crate::yard::{FENCE, MOVER, POST, YARD, Yard, at, count, drifting, uuid};

fn saved(yard: &Yard, name: &str) -> Value {
    yard.read_entity(YARD, name)["components"].clone()
}

#[test]
fn a_save_writes_what_was_edited_and_never_what_the_game_moved() {
    let mut yard = Yard::with_mover();
    let mut lamp = drifting([0.0, 2.0, 0.0]);
    lamp["Transform"] = json!({ "position": [3.0, 0.0, 0.0] });
    let lamp = json!({ "name": "Lamp", "uuid": FENCE, "components": lamp });
    yard.run("entity_spawn", lamp);
    yard.move_to(POST, 2.0);
    yard.step(30);
    assert!(yard.x_of(MOVER) > 0.1);

    let done = yard.run("scene_save", json!({ "path": YARD }));
    assert_eq!(count(&done["skipped_uuids"]), 0);
    assert!(!yard.has_edits());
    assert_eq!(count(&yard.read(YARD)["entities"]), 3);
    assert_eq!(saved(&yard, "Mover")["Transform"], json!({}));
    let post = json!([2.0, 0.0, 0.0]);
    assert_eq!(saved(&yard, "Post")["Transform"]["position"], post);
    let lamp = json!([3.0, 0.0, 0.0]);
    assert_eq!(saved(&yard, "Lamp")["Transform"]["position"], lamp);

    // A copy leaves the open scene unsaved.
    yard.run("entity_despawn", json!({ "uuid": FENCE }));
    let copy = "game://scenes/copy.scene.json";
    yard.run("scene_save", json!({ "path": copy }));
    assert!(yard.has_edits());
    assert!(yard.read_entity(copy, "Lamp").is_null());
    assert!(yard.read_entity(YARD, "Lamp").is_object());

    // What the game made is no part of the scene.
    let world = &mut yard.runtime_mut().world;
    let made = world.spawn("SpawnedByGame");
    world.insert(made, Transform::default());
    yard.run(
        "entity_patch",
        json!({ "uuid": "SpawnedByGame", "components": at(1.0) }),
    );
    let done = yard.run("scene_save", json!({ "path": YARD }));
    assert_eq!(count(&done["skipped_uuids"]), 1);
    assert!(yard.read_entity(YARD, "SpawnedByGame").is_null());
    assert!(yard.read_entity(YARD, "Lamp").is_null());
}

#[test]
fn an_edit_during_play_saves_only_the_edited_fields() {
    let mut yard = Yard::with_mover();
    yard.step(30);
    let mut lamp = drifting([0.0, 2.0, 0.0]);
    lamp["Transform"] = json!({ "position": [3.0, 0.0, 0.0] });
    let lamp = json!({ "name": "Lamp", "uuid": FENCE, "components": lamp });
    yard.run("entity_spawn", lamp);
    yard.step(30);
    yard.patch(FENCE, json!({ "Transform": { "scale": [2.0, 2.0, 2.0] } }));
    let faster = json!({ "RigidBody": { "initial_linear_velocity_mps": [2.0, 0.0, 0.0] } });
    yard.patch(MOVER, faster);

    // The game gives the Post a body, which it moves.
    let post = yard.entity(POST);
    let world = &mut yard.runtime_mut().world;
    world.insert(post, Collider::default());
    world.insert(
        post,
        RigidBody {
            gravity_scale: 0.0,
            linear_damping_per_sec: 0.0,
            initial_linear_velocity_mps: plana_core::math::Vec3::new(0.0, 0.0, 4.0),
            ..RigidBody::default()
        },
    );
    yard.step(10);
    yard.patch(POST, json!({ "RigidBody": { "enabled": false } }));

    yard.save();
    let mover = saved(&yard, "Mover");
    assert_eq!(mover["Transform"], json!({}));
    let speed = &mover["RigidBody"]["initial_linear_velocity_mps"];
    assert_eq!(*speed, json!([2.0, 0.0, 0.0]));
    let lamp = &saved(&yard, "Lamp")["Transform"];
    assert_eq!(lamp["position"], json!([3.0, 0.0, 0.0]));
    assert_eq!(lamp["scale"], json!([2.0, 2.0, 2.0]));
    let post = saved(&yard, "Post");
    assert_eq!(post["Transform"]["position"], json!([0.0, 0.0, 5.0]));
    assert_eq!(post["RigidBody"], json!({ "enabled": false }));
}

#[test]
fn a_reload_starts_the_scene_from_its_file() {
    let mut yard = Yard::with_mover();
    let entities = yard.world().entities().count();
    yard.step(30);
    assert!(yard.x_of(MOVER) > 0.1);
    yard.run("entity_spawn", json!({ "name": "Extra" }));
    yard.patch(POST, json!({ "Tag": { "tag": "edited" } }));

    let answer = yard.run("scene_reload", json!({}));
    assert_eq!(answer["reloaded"], true);
    assert_eq!(answer["path"], YARD);
    assert_eq!(answer["alive_entities"], entities);
    assert_eq!(answer["discarded_edited_entities"], 2);
    assert_eq!(yard.x_of(MOVER), 0.0);
    assert!(!yard.has_named("Extra"));
    assert!(!yard.has_edits());
    yard.step(30);
    assert!(yard.x_of(MOVER) > 0.1);

    let cleared = yard.run("scene_new", json!({}));
    assert_eq!(cleared["cleared"], true);
    // A player joins when it is played.
    assert_eq!(cleared["alive_entities"], 0);
    assert!(!yard.has(MOVER));
    yard.refusal("scene_reload", json!({}));
}

#[test]
fn a_baked_navigation_mesh_serves_the_next_load() {
    let ground = json!({ "schema_version": 5, "entities": [{
        "uuid": POST, "name": "Ground", "components": {
            "Transform": {}, "NavigationSurface": {},
            "Collider": { "half_extents_m": [5.0, 0.1, 5.0] },
        },
    }] });
    let mut yard = Yard::of_scene(&ground);
    yard.close();
    let content = yard.folder.path().join("engine");
    yard.open_with(None, |config| config.files.content_root = Some(content));
    let rebuilt_tiles = |yard: &Yard| {
        let navigation = yard.world().resource::<NavigationState>().unwrap();
        navigation.mesh().unwrap().rebuilt_tile_count()
    };
    let refused = yard.refusal("navigation_bake", json!({}));
    assert!(refused.contains("NavigationSurface"), "{refused}");
    yard.step(1);
    assert!(yard.run("navigation_bake", json!({}))["path"].is_string());
    assert_ne!(rebuilt_tiles(&yard), 0);
    yard.load_again();
    yard.step(1);
    assert_eq!(rebuilt_tiles(&yard), 0);
}

#[test]
fn a_turn_of_an_agent_is_undone_and_the_progress_of_the_game_stays() {
    use crate::yard::agent;
    let mut yard = Yard::with_mover();
    let rate = yard.tuning("spring_bone")["reference_rate_hz"].clone();
    let turn = yard.commands_mut().begin_undo_group(&agent(), Vec::new());
    let moved = json!({ "Transform": { "position": [1.0, 2.0, 3.0] } });
    let tagged = json!({ "Tag": { "tag": "edited" } });
    for components in [moved, tagged] {
        let params = json!({ "uuid": POST, "components": components });
        yard.agent_runs("entity_patch", params);
    }
    yard.agent_runs("entity_spawn", json!({ "name": "Extra" }));
    let tuning = json!({ "domain": "spring_bone", "patch": { "reference_rate_hz": 77.0 } });
    yard.agent_runs("tuning_patch", tuning);
    yard.agent_runs("sim_step", json!({ "frames": 30 }));
    yard.commands_mut().end_undo_group(&agent());
    let stack = yard.commands().undo_stack();
    assert!(stack.has_step_of(turn));
    let summary = stack.steps()[0].summarize(yard.runtime());
    assert_eq!(summary.entities, 2);
    assert_eq!(summary.tunings, 1);
    assert!(!summary.is_of_replaced_scene);
    let mover_x = yard.x_of(MOVER);
    assert!(mover_x > 0.1);

    let undone = yard.undo();
    assert_eq!(count(&undone["problems"]), 0);
    let summary = "1 entities put back; 1 spawned entities removed; \
                   tuning 'spring_bone.reference_rate_hz' restored";
    assert_eq!(undone["summary"], summary);
    let post = yard.world().expect::<Transform>(yard.entity(POST));
    assert_eq!((post.position.x, post.position.z), (0.0, 5.0));
    assert!(!yard.has_named("Extra"));
    assert_eq!(yard.tuning("spring_bone")["reference_rate_hz"], rate);
    assert!(!yard.has_edits());
    assert_eq!(yard.x_of(MOVER), mover_x);
}

#[test]
fn a_child_that_the_game_made_comes_back_with_its_parent() {
    use plana_world::components::ChildOf;
    let mut yard = Yard::with_mover();
    let post = yard.entity(POST);
    let world = &mut yard.runtime_mut().world;
    let child = world.spawn_with_uuid("PostLamp", uuid(FENCE)).unwrap();
    let parent = world.entities().make_ref(post);
    world.insert(child, Transform::default());
    world.insert(
        child,
        ChildOf {
            parent: Some(parent),
        },
    );

    let gone = yard.run("entity_despawn", json!({ "uuid": POST }));
    assert_eq!(gone["despawned_uuids"], json!([POST, FENCE]));
    assert!(!yard.has(FENCE));
    assert_eq!(count(&yard.undo()["problems"]), 0);
    let child = yard.world().expect::<ChildOf>(yard.entity(FENCE));
    assert_eq!(child.parent.unwrap().id, uuid(POST));
    assert!(!yard.has_edits());
}
