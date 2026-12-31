use plana_anim::components::{AnimationMontageRequest, Animator, MontageSlot, SpringBone};
use plana_anim::engine::AnimationEngine;
use plana_anim::locomotion_adjustment::FootLock;
use plana_anim::runtime::{AnimationWorldState, SkinnedMeshRuntime, SpringBoneRuntime};
use plana_core::angle::Degrees;
use plana_core::math::WorldPosition;
use plana_core::string_id::StringId;
use plana_world::components::{
    BoneSocket, Camera, ChildOf, Projection, ProjectionKind, Transform, Visibility, VisibilityMode,
};
use plana_world::entity::EntityId;

use crate::TICK_SEC;
use crate::mannequin::Mannequin;
use crate::stage::{BLEND_SPACE_GRAPH, HUMAN, Stage, VROID};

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
fn the_smaller_a_character_looks_the_more_rarely_it_is_posed() {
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
        (orthographic(100.0), 6),
        (orthographic(10.0), 0),
        (Projection::default(), 2),
    ] {
        stage.world.insert(camera, projection.clone());
        assert_eq!(held_in_4_ticks(&mut stage), expected, "{projection:?}");
    }

    // However small they look, each is posed once in eight ticks.
    stage.world.insert(camera, orthographic(100_000.0));
    let held = held_in_4_ticks(&mut stage) + held_in_4_ticks(&mut stage);
    assert_eq!(held, 2 * 7);
    stage.world.insert(camera, Projection::default());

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

fn set_visibility(stage: &mut Stage, entity: EntityId, value: VisibilityMode) {
    stage.world.insert(entity, Visibility { value });
    stage.world.sync_transforms();
    let is_shown = value != VisibilityMode::Hidden;
    assert_eq!(stage.world.is_shown(entity), is_shown, "setup");
}

#[test]
fn a_montage_of_a_far_character_moves_it_in_every_tick() {
    let mut stage = Stage::new();
    let camera = stage.world.spawn("Camera");
    stage.world.insert(camera, Transform::default());
    stage.world.insert(camera, Camera::default());
    stage.world.insert(camera, Projection::default());
    let npc = stage.spawn_with_graph("Npc", HUMAN, BLEND_SPACE_GRAPH);
    stage.place(npc, WorldPosition::new(0.0, 0.0, 60.0), 0.0);
    stage.world.update_active_camera();
    stage.world.sync_transforms();
    stage.ticks(4);
    let shown: &SkinnedMeshRuntime = stage.world.expect(npc);
    assert!(shown.looks_small, "setup: far enough to look small");
    let roll = AnimationMontageRequest {
        target: stage.world.entities().make_ref(npc),
        montage: Some(StringId::new("Rolling")),
        slot: MontageSlot::FullBody,
    };
    stage.world.send_request(roll);
    stage.ticks(2);
    for tick in 0..20 {
        stage.ticks(1);
        let motion = stage.run(npc).pending_root_motion;
        assert!(motion.entity_step.is_some(), "tick {tick}");
    }
}

#[test]
fn a_montage_of_a_hidden_character_moves_it_and_ends() {
    let mut stage = Stage::new();
    let hero = stage.spawn_with_graph("Hero", HUMAN, BLEND_SPACE_GRAPH);
    stage.ticks(4);
    set_visibility(&mut stage, hero, VisibilityMode::Hidden);
    let roll = AnimationMontageRequest {
        target: stage.world.entities().make_ref(hero),
        montage: Some(StringId::new("Rolling")),
        slot: MontageSlot::FullBody,
    };
    stage.world.send_request(roll);
    stage.ticks(1);
    assert_eq!(
        stage.run(hero).full_body_montage,
        Some(StringId::new("Rolling")),
        "setup"
    );
    let mut moved_m = 0.0;
    for _ in 0..180 {
        stage.ticks(1);
        let step = stage.run(hero).pending_root_motion.entity_step;
        moved_m += step.unwrap_or_default().translation_m.length();
    }
    // Shown, the roll takes about 1.4 s and goes more than 1.2 m.
    assert_eq!(
        stage.run(hero).full_body_montage,
        None,
        "the roll never ends"
    );
    assert!(moved_m > 1.0, "moved {moved_m} m");
}

#[test]
fn what_a_character_walked_while_it_was_hidden_is_not_one_ticks_motion() {
    const WALK_MPS: f32 = 1.6;
    let mut mannequin = Mannequin::new();
    let entity = mannequin.entity;
    let step = |mannequin: &mut Mannequin| {
        mannequin.walk_on(WALK_MPS);
        mannequin.stage.ticks(1);
    };
    for _ in 0..40 {
        step(&mut mannequin);
    }
    let holds_a_foot = |mannequin: &Mannequin| {
        let feet = &mannequin.run().locomotion.feet;
        feet.iter().any(FootLock::is_locked)
    };
    for _ in 0..60 {
        if holds_a_foot(&mannequin) {
            break;
        }
        step(&mut mannequin);
    }
    assert!(holds_a_foot(&mannequin), "setup");
    set_visibility(&mut mannequin.stage, entity, VisibilityMode::Hidden);
    for _ in 0..300 {
        step(&mut mannequin);
    }
    set_visibility(&mut mannequin.stage, entity, VisibilityMode::Inherited);
    for tick in 0..6 {
        step(&mut mannequin);
        let locomotion = &mannequin.run().locomotion;
        let speed_mps = locomotion.last_velocity_mps.unwrap_or_default().length();
        assert!(speed_mps < 3.0, "tick {tick}: {speed_mps} m/s");
        for foot in &locomotion.feet {
            let off_m = foot.release_offset_m.length();
            assert!(
                off_m < 0.5,
                "tick {tick}: a foot is {off_m} m off its place"
            );
        }
    }
}

#[test]
fn hair_swings_only_where_it_is_large_enough_to_see() {
    let mut stage = Stage::new();
    let camera = stage.world.spawn("Camera");
    stage.world.insert(camera, Transform::default());
    stage.world.insert(camera, Camera::default());
    stage.world.insert(camera, Projection::default());
    let heroine = stage.spawn_with_graph("Heroine", VROID, BLEND_SPACE_GRAPH);
    stage.world.insert(heroine, SpringBone::default());
    stage.world.update_active_camera();
    for (distance_m, swings) in [(5.0, true), (100.0, false), (5.0, true)] {
        stage.place(heroine, WorldPosition::new(0.0, 0.0, distance_m), 0.0);
        stage.world.sync_transforms();
        stage.ticks(10);
        let spring = stage.world.expect::<SpringBoneRuntime>(heroine);
        assert_eq!(spring.simulation.initialized, swings, "{distance_m}");
    }
}
