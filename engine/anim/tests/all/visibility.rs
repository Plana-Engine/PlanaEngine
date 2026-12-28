use plana_anim::components::Animator;
use plana_anim::engine::AnimationEngine;
use plana_anim::runtime::AnimationWorldState;
use plana_core::angle::Degrees;
use plana_core::math::WorldPosition;
use plana_core::string_id::StringId;
use plana_world::components::{BoneSocket, Camera, ChildOf, Projection, ProjectionKind, Transform};

use crate::TICK_SEC;
use crate::stage::{BLEND_SPACE_GRAPH, HUMAN, Stage};

fn inspected(stage: &Stage, key: &str) -> u64 {
    let engine: &AnimationEngine = stage.world.service().unwrap();
    engine.inspect(&stage.world)[key].as_u64().unwrap()
}
fn held(stage: &Stage) -> u64 {
    inspected(stage, "last_throttled_entities")
}
fn steps(stage: &Stage) -> u64 {
    inspected(stage, "steps_executed")
}

/// How many poses of four ticks were held.
fn held_in_4_ticks(stage: &mut Stage) -> u64 {
    let mut count = 0;
    for _ in 0..4 {
        stage.tick(TICK_SEC);
        count += held(stage);
    }
    count
}

#[test]
fn a_character_that_looks_small_is_posed_every_second_tick() {
    let mut stage = Stage::new();
    let camera = stage.world.spawn("Camera");
    stage.world.insert(camera, Transform::default());
    stage.world.insert(camera, Camera::default());
    stage.world.insert(camera, Projection::default());
    let [_, small] = [30.0, 60.0].map(|distance_m| {
        let npc = stage.spawn_with_graph("Npc", HUMAN, BLEND_SPACE_GRAPH);
        stage.place(npc, WorldPosition::new(0.0, 0.0, distance_m), 0.0);
        npc
    });
    stage.world.update_active_camera();
    stage.world.sync_transforms();
    stage.tick(TICK_SEC);
    assert_eq!(held(&stage), 0);
    assert_eq!(held_in_4_ticks(&mut stage), 2);
    assert_eq!(steps(&stage), 5);
    stage.tick(0.0);
    assert_eq!((held(&stage), steps(&stage)), (0, 5));

    let after_five_steps = stage.world.capture_snapshot().unwrap();
    stage.world.set_resource(AnimationWorldState::default());
    assert_eq!(steps(&stage), 0);
    stage.world.restore_snapshot(&after_five_steps).unwrap();
    assert_eq!(steps(&stage), 5);

    let zoomed_in = Projection {
        fov_y_deg: Degrees(20.0),
        ..Projection::default()
    };
    let orthographic = |orthographic_height_m| Projection {
        kind: ProjectionKind::Orthographic,
        orthographic_height_m,
        ..Projection::default()
    };
    for (projection, expected) in [
        (zoomed_in, 0),
        (orthographic(100.0), 4),
        (orthographic(10.0), 0),
        (Projection::default(), 2),
    ] {
        stage.world.insert(camera, projection.clone());
        assert_eq!(held_in_4_ticks(&mut stage), expected, "{projection:?}");
    }

    let hung = stage.world.spawn("Hung");
    let parent = stage.world.entities().make_ref(small);
    stage.world.insert(
        hung,
        ChildOf {
            parent: Some(parent),
        },
    );
    let socket_name = StringId::new("RightHand");
    stage.world.insert(
        hung,
        BoneSocket {
            socket_name: Some(socket_name),
        },
    );
    assert_eq!(held_in_4_ticks(&mut stage), 0);
}

#[test]
fn a_skinned_mesh_without_an_animator_stands_in_its_bind_pose() {
    let mut stage = Stage::new();
    let statue = stage.spawn_animated("Statue", HUMAN);
    stage.world.remove::<Animator>(statue);
    stage.ticks(1);
    assert!(stage.model_matrices(statue).len() > 1);
}
