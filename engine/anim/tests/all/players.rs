use plana_anim::clip_channels::precise_loop_time_sec;
use plana_anim::components::{
    AnimationClipPlayer, AnimationExternalDriveRequest, AnimationGraphPlayer,
    AnimationMontageRequest, Animator, LeaderPose, MontageSlot, SkinnedMesh, SpringBone,
};
use plana_anim::runtime::{SkinnedMeshRuntime, SpringBoneRuntime};
use plana_anim::shown_pose::ShownPoses;
use plana_core::asset_path::AnimationClipPath;
use plana_core::error::Result;
use plana_core::json::Json;
use plana_core::json_object;
use plana_core::math::Mat4;
use plana_core::reflect::FieldFilter;
use plana_core::string_id::StringId;
use plana_world::components::{Mesh, Transform, Visibility, VisibilityMode};
use plana_world::entity::EntityId;
use plana_world::scheduler::Scheduler;
use plana_world::system::SystemStage;
use plana_world::time::FixedTime;
use plana_world::world_systems::add_world_systems;

use crate::stage::{BASIC_MOTION_MATCHING_GRAPH, BLEND_SPACE_GRAPH, HUMAN, Stage, VROID};
use crate::{TICK_SEC, assert_near};

fn clip_path(name: &str) -> AnimationClipPath {
    AnimationClipPath::from_text(format!("{HUMAN}/{name}"))
}

fn clip(name: &str) -> AnimationClipPlayer {
    AnimationClipPlayer {
        clip_asset_path: Some(clip_path(name)),
        ..AnimationClipPlayer::default()
    }
}

#[test]
fn an_animator_plays_through_one_player() {
    let mut stage = Stage::without_content();
    let world = &mut stage.world;
    let empty = || Json::object();
    let with = |players: &[&str]| {
        let mut components = json_object! {
            "Transform": empty(), "Mesh": empty(), "SkinnedMesh": empty(),
        };
        for player in players {
            components.set(player, empty());
        }
        components
    };
    const CONFLICT: &str = "AnimationClipPlayer conflicts with AnimationGraphPlayer";
    let both = with(&["Animator", "AnimationClipPlayer", "AnimationGraphPlayer"]);
    let fails = |result: Result<()>, text: &str| {
        let error = result.unwrap_err().to_string();
        assert!(error.contains(text), "{error}");
    };
    fails(world.check_rules_after(None, &both, &[]), CONFLICT);
    let clip_only = with(&["AnimationClipPlayer"]);
    fails(
        world.check_rules_after(None, &clip_only, &[]),
        "AnimationClipPlayer needs Animator",
    );
    let graph = with(&["Animator", "AnimationGraphPlayer"]);
    world.check_rules_after(None, &graph, &[]).unwrap();

    let character = world.spawn("Character");
    world.insert(character, Transform::default());
    world.insert(character, Mesh::default());
    world.insert(character, SkinnedMesh::default());
    world.insert(character, Animator::default());
    world.insert(character, AnimationGraphPlayer::default());
    let added = json_object! {"AnimationClipPlayer": empty()};
    fails(
        world.check_rules_after(Some(character), &added, &[]),
        CONFLICT,
    );
    let removed = ["AnimationGraphPlayer".to_owned()];
    world
        .check_rules_after(Some(character), &added, &removed)
        .unwrap();

    world.recheck_rules().unwrap();
    world.insert(character, AnimationClipPlayer::default());
    fails(world.recheck_rules(), CONFLICT);
}

#[test]
fn a_clip_player_poses_the_skeleton_and_an_animator_alone_holds_the_bind_pose() {
    let mut stage = Stage::new();
    let still = stage.spawn_animated("Still", HUMAN);
    let running = stage.spawn_animated("Running", HUMAN);
    stage.world.insert(running, clip("anim_RunFwd"));
    stage.ticks(5);

    let shown: &SkinnedMeshRuntime = stage.world.expect(still);
    assert_eq!(shown.local_poses.len(), shown.model_matrices.len());
    for skin in shown.skinning_matrices.matrices() {
        assert!(skin.abs_diff_eq(Mat4::IDENTITY, 1e-4), "{skin:?}");
    }
    assert!(stage.pose_distance_m(still, running) > 0.1);
}

#[test]
fn a_long_running_loop_time_wraps_by_whole_clips() {
    assert_eq!(precise_loop_time_sec(100.0, 1.5), 100.0);
    assert_eq!(precise_loop_time_sec(3601.0, 1.5), 1.0);
    assert_eq!(precise_loop_time_sec(-3601.0, 1.5), -1.0);
}

#[test]
fn a_character_that_stood_for_days_still_moves_at_its_normal_speed() {
    let mut stage = Stage::new();
    let guard = stage.spawn_with_graph("Guard", HUMAN, BLEND_SPACE_GRAPH);
    stage
        .world
        .get_mut::<Animator>(guard)
        .unwrap()
        .start_time_sec = 600_000.0;
    stage.ticks(1);
    let start_sec = stage.run(guard).current_time_sec;
    stage.ticks(60);
    assert_near(stage.run(guard).current_time_sec - start_sec, 1.0, 0.01);
}

#[test]
fn the_swing_state_follows_the_spring_bone_component_and_is_never_saved() {
    let mut stage = Stage::new();
    let heroine = stage.spawn_animated("Heroine", VROID);
    stage.world.insert(heroine, SpringBone::default());
    stage.ticks(2);
    let simulation = &stage.world.expect::<SpringBoneRuntime>(heroine).simulation;
    assert!(simulation.initialized);
    let has_state = |stage: &Stage, filter| {
        let entity = stage.world.entity_to_json(heroine, filter);
        entity["components"].contains("SpringBoneRuntime")
    };
    assert!(has_state(&stage, FieldFilter::All));
    assert!(!has_state(&stage, FieldFilter::Saved));

    let resets_before = simulation.reset_count;
    stage.drop_caches();
    stage.ticks(1);
    let simulation = &stage.world.expect::<SpringBoneRuntime>(heroine).simulation;
    assert_eq!(simulation.reset_count, resets_before);
    stage.world.remove::<SpringBone>(heroine);
    stage.ticks(1);
    assert!(!stage.world.has::<SpringBoneRuntime>(heroine));
}

#[test]
fn a_character_driven_by_a_timeline_shows_its_clip_alone() {
    let mut stage = Stage::new();
    let rolling = stage.spawn_with_graph("Rolling", HUMAN, BLEND_SPACE_GRAPH);
    let standing = stage.spawn_with_graph("Standing", HUMAN, BLEND_SPACE_GRAPH);
    stage.ticks(10);
    let target = stage.world.entities().make_ref(rolling);
    stage.world.send_request(AnimationMontageRequest {
        target,
        montage: Some(StringId::new("Rolling")),
        slot: MontageSlot::FullBody,
    });
    stage.ticks(3);
    for tick in 0..5 {
        for driven in [rolling, standing] {
            let target = stage.world.entities().make_ref(driven);
            stage.world.send_request(AnimationExternalDriveRequest {
                target,
                clip_path: clip_path("anim_WaveUpperBody"),
                time_sec: 0.5,
                cut: false,
            });
        }
        stage.ticks(1);
        let (shown, expected) = (
            stage.model_matrices(rolling),
            stage.model_matrices(standing),
        );
        for (shown, expected) in shown.iter().zip(expected) {
            let distance_m = (shown.w_axis.truncate() - expected.w_axis.truncate()).length();
            assert!(distance_m < 1e-3, "tick {tick}: {distance_m} m");
        }
    }
}

#[test]
fn an_edit_of_the_start_time_or_clip_shows_at_once_in_a_paused_scene() {
    let mut stage = Stage::new();
    let mut spawn = |name, start_time_sec, clip_name| {
        let entity = stage.spawn_animated(name, HUMAN);
        stage.world.insert(
            entity,
            Animator {
                start_time_sec,
                ..Animator::default()
            },
        );
        stage.world.insert(entity, clip(clip_name));
        entity
    };
    let edited = spawn("Edited", 0.0, "anim_RunFwd");
    let later = spawn("Later", 0.3, "anim_RunFwd");
    let walking = spawn("Walking", 0.3, "anim_WalkFwd");
    let hold = |stage: &mut Stage| (0..3).for_each(|_| stage.tick(0.0));

    hold(&mut stage);
    assert!(stage.pose_distance_m(edited, later) > 0.1);
    stage
        .world
        .get_mut::<Animator>(edited)
        .unwrap()
        .start_time_sec = 0.3;
    hold(&mut stage);
    assert_near(stage.pose_distance_m(edited, later), 0.0, 1e-3);
    stage.world.insert(edited, clip("anim_WalkFwd"));
    hold(&mut stage);
    assert_near(stage.pose_distance_m(edited, walking), 0.0, 1e-3);
}

#[test]
fn followers_show_the_pose_of_their_leader() {
    let mut stage = Stage::new();
    let skeleton = format!("{HUMAN}/skeleton");
    let leader = stage.spawn_mesh("Leader", &skeleton, "");
    let follower = stage.spawn_mesh("Follower", &skeleton, "");
    let extra = stage.spawn_mesh("Extra", &skeleton, "");
    let follow = |stage: &mut Stage, follower, leader| {
        let leader = stage.world.entities().make_ref(leader);
        stage.world.insert(follower, LeaderPose { leader });
    };
    let tracked = |stage: &mut Stage| {
        let inspected = {
            let world = &stage.world;
            world
                .service::<plana_anim::engine::AnimationEngine>()
                .unwrap()
                .inspect(world)
        };
        inspected["tracked_entities"].as_u64()
    };
    follow(&mut stage, follower, leader);
    stage.tick(TICK_SEC);

    let run = |stage: &Stage, entity: EntityId| -> SkinnedMeshRuntime {
        stage.world.expect::<SkinnedMeshRuntime>(entity).clone()
    };
    assert!(!run(&stage, leader).shows_leader_pose);
    assert!(run(&stage, follower).shows_leader_pose);
    let shown = ShownPoses::of(&stage.world);
    assert_eq!(shown.owner(follower), leader);
    assert_ne!(shown.skinning_matrices(leader), []);
    assert!(std::ptr::eq(
        shown.skinning_matrices(follower),
        shown.skinning_matrices(leader)
    ));
    assert!(std::ptr::eq(
        shown.avatar(follower).unwrap(),
        shown.avatar(leader).unwrap()
    ));
    assert_eq!(tracked(&mut stage), Some(3));

    follow(&mut stage, extra, follower);
    stage.tick(TICK_SEC);
    assert_eq!(ShownPoses::of(&stage.world).owner(extra), leader);
    stage.world.remove::<LeaderPose>(extra);

    stage.drop_caches();
    let shown = ShownPoses::of(&stage.world);
    assert!(shown.avatar(leader).is_some());
    assert_ne!(shown.skinning_matrices(leader), []);

    stage.tick(TICK_SEC);
    stage.world.despawn(extra);
    stage.world.remove::<LeaderPose>(follower);
    stage.world.remove::<SkinnedMesh>(follower);
    stage.tick(TICK_SEC);
    assert_eq!(tracked(&mut stage), Some(1));
    assert!(!stage.world.has::<SkinnedMeshRuntime>(follower));
    let shown = ShownPoses::of(&stage.world);
    assert_eq!(shown.owner(follower), follower);
    assert_eq!(shown.skinning_matrices(follower), []);
}

#[test]
fn a_hidden_leader_of_a_hidden_leader_moves_for_the_follower_that_is_seen() {
    let mut stage = Stage::new();
    let walking = stage.spawn_with_graph("Walker", HUMAN, BLEND_SPACE_GRAPH);
    stage.steer(walking, |input| {
        input.local_move_velocity_xz_mps.y = -2.5;
        input.locomotion_speed_mps = 2.5;
    });
    let skeleton = format!("{HUMAN}/skeleton");
    let between = stage.spawn_mesh("Between", &skeleton, "");
    let seen = stage.spawn_mesh("Seen", &skeleton, "");
    for (follower, leader) in [(between, walking), (seen, between)] {
        let leader_pose = LeaderPose {
            leader: stage.world.entities().make_ref(leader),
        };
        stage.world.insert(follower, leader_pose);
        let hidden = Visibility {
            value: VisibilityMode::Hidden,
        };
        stage.world.insert(leader, hidden);
    }
    stage.world.sync_transforms();
    stage.ticks(10);
    let shown = |stage: &Stage| {
        ShownPoses::of(&stage.world)
            .skinning_matrices(seen)
            .to_vec()
    };
    let before = shown(&stage);
    stage.ticks(10);
    assert_ne!(shown(&stage), before);
}

#[test]
fn a_crowd_moves_the_same_on_one_and_on_four_threads() {
    let poses_on = |threads| {
        let pool = rayon::ThreadPoolBuilder::new().num_threads(threads);
        pool.build().unwrap().install(|| {
            let mut stage = Stage::new();
            let crowd: Vec<EntityId> = (0_u8..12)
                .map(|index| {
                    let (model, graph) = if index % 3 == 0 {
                        (HUMAN, BASIC_MOTION_MATCHING_GRAPH)
                    } else {
                        (VROID, BLEND_SPACE_GRAPH)
                    };
                    let entity = stage.spawn_with_graph("Walker", model, graph);
                    stage.world.insert(entity, SpringBone::default());
                    let speed_mps = f32::from(index) * 0.3;
                    stage.steer(entity, |input| {
                        input.local_move_velocity_xz_mps.y = -speed_mps;
                        input.local_move_input.y = -1.0;
                        input.asked_speed_mps = speed_mps;
                        input.locomotion_speed_mps = speed_mps;
                    });
                    entity
                })
                .collect();
            stage.ticks(120);
            let shown = crowd
                .iter()
                .map(|entity| stage.model_matrices(*entity).to_vec());
            shown.collect::<Vec<_>>()
        })
    };
    assert_eq!(poses_on(1), poses_on(4));
}

#[test]
fn another_clip_of_a_clip_player_starts_at_its_start() {
    let mut stage = Stage::new();
    let chest = stage.spawn_animated("Chest", HUMAN);
    let player = |name: &str, looping| AnimationClipPlayer {
        clip_asset_path: Some(AnimationClipPath::from_text(format!("{HUMAN}/{name}"))),
        looping,
        ..AnimationClipPlayer::default()
    };
    stage.world.insert(chest, player("anim_Idle", true));
    stage.ticks(600);
    stage
        .world
        .insert(chest, player("anim_RollRootMotion", false));
    stage.ticks(30);
    // Half a second of the new clip has played. At 10 s it stands at its last pose from the first tick on.
    let time_sec = stage.run(chest).current_time_sec;
    assert!((time_sec - 0.5).abs() < 0.1, "{time_sec} s");
}

#[test]
fn a_change_to_a_clip_that_still_loads_shows_no_bind_pose() {
    let mut stage = Stage::new();
    let actor = stage.spawn_animated("Actor", HUMAN);
    stage.world.insert(actor, clip("anim_RunFwd"));
    stage.ticks(20);
    let stands_in_bind_pose = |stage: &Stage| {
        let shown: &SkinnedMeshRuntime = stage.world.expect(actor);
        let mut skins = shown.skinning_matrices.matrices().iter();
        skins.all(|skin| skin.abs_diff_eq(Mat4::IDENTITY, 1e-3))
    };
    assert!(!stands_in_bind_pose(&stage));

    // The stage's own ticks wait for each load, as a test does; a game does not.
    let mut systems = Scheduler::default();
    add_world_systems(&mut systems);
    plana_anim::add_systems(&mut systems);
    systems.build().unwrap();
    stage.world.insert(actor, clip("anim_WalkBack"));
    stage.world.set_resource(FixedTime {
        delta_sec: TICK_SEC,
        deterministic: false,
        ..FixedTime::default()
    });
    systems
        .run_stage(SystemStage::Animation, &mut stage.world)
        .unwrap();
    assert!(!stands_in_bind_pose(&stage));
}
