//! What the frames between two ticks show of a running game.

use std::sync::Arc;
use std::sync::atomic::{AtomicU64, Ordering};

use plana_anim::components::{AnimationClipPlayer, Animator, SkinnedMesh};
use plana_asset::animation::AnimationClip;
use plana_asset::builtin_primitives::BOX_MESH_PATH;
use plana_asset::format::{AnimationChannelRecord, Interpolation, TargetProperty};
use plana_asset::humanoid::{Avatar, BoneId, BoneMapping};
use plana_asset::lease::Lease;
use plana_asset::skeleton::{Joint, Skeleton};
use plana_core::asset_path::{AnimationClipPath, AvatarPath, MeshPath, SkeletonPath};
use plana_core::input::InputFrame;
use plana_core::math::{Vec2, Vec3, WorldPosition, quat_from_pitch_yaw_roll_deg};
use plana_gameplay::camera_rig::{FirstPersonCamera, FirstPersonCameraRuntime};
use plana_render::scene::{RenderScene, SceneObject};
use plana_render_extract::{FrameRequest, HistoryUse, RenderExtractor};
use plana_runtime::config::{HeadlessClock, InputRecording};
use plana_world::components::{
    Camera, ChildOf, FreeFlyCamera, GlobalTransform, Mesh, Transform, Visibility, VisibilityMode,
};
use plana_world::entity::EntityId;
use plana_world::query::Query;
use plana_world::system::{SystemStage, WhilePaused};
use plana_world::time::{FixedTime, FrameTime};
use plana_world::world::params::Res;

use crate::arena::{Play, TICK_SEC};

const FRAME_SEC: f64 = 1.0 / 144.0;
const SPEED_MPS: f64 = 3.0;
const FROM: WorldPosition = WorldPosition::new(0.0, 1.5, 4.0);

fn play_at_144_hz() -> Play {
    Play::with(|config| config.headless_clock = HeadlessClock::FrameSec(FRAME_SEC))
}

fn box_mesh() -> Mesh {
    Mesh {
        mesh_asset_path: Some(MeshPath::new(BOX_MESH_PATH)),
        ..Mesh::default()
    }
}

impl Play {
    /// Nothing is drawn before the first tick.
    pub fn draw_frame(&mut self) -> RenderScene {
        const FRAMES_PER_TICK: usize = 3;
        let mut frame = || {
            self.extractor().request(FrameRequest {
                history: HistoryUse::Record,
                wait_for_assets: true,
                ..FrameRequest::default()
            });
            self.frames(1);
            self.extractor().take_scene()
        };
        let drawn = (0..FRAMES_PER_TICK).find_map(|_| frame());
        drawn.expect("a frame is drawn once a tick has run")
    }
    fn extractor(&mut self) -> &mut RenderExtractor {
        self.world.service_mut().unwrap()
    }
    fn draw_until_tick(&mut self) -> RenderScene {
        let tick = self.tick();
        loop {
            let scene = self.draw_frame();
            if self.tick() != tick {
                return scene;
            }
        }
    }

    fn spawn_at(&mut self, name: &str, position: WorldPosition) -> EntityId {
        let entity = self.world.spawn(name);
        let place = Transform {
            position,
            ..Transform::default()
        };
        self.world.insert(entity, place);
        entity
    }
    /// A camera and a box that both move along X every tick.
    fn add_moving_camera_and_box(&mut self) -> (EntityId, EntityId) {
        let camera = self.spawn_at("Camera", FROM);
        self.world.insert(camera, Camera::default());
        let moved_box = self.spawn_at("Box", WorldPosition::new(0.0, 0.5, 0.0));
        self.world.insert(moved_box, box_mesh());
        self.systems()
            .add(
                SystemStage::PrePhysics,
                move |time: Res<FixedTime>, mut places: Query<&mut Transform>| {
                    if time.delta_sec == 0.0 {
                        return;
                    }
                    for entity in [camera, moved_box] {
                        let mut place = places.get_mut(entity).unwrap();
                        place.edit(|place| place.position.x += SPEED_MPS * TICK_SEC);
                    }
                },
            )
            .named("test.move");
        (camera, moved_box)
    }
    fn x_in_tick(&self, entity: EntityId) -> f64 {
        self.world.expect::<GlobalTransform>(entity).position.x
    }
}

fn object_of(scene: &RenderScene, entity: EntityId) -> Option<&SceneObject> {
    let mut objects = scene.objects.iter();
    objects.find(|object| object.entity_id == entity.to_bits())
}
fn x_of(scene: &RenderScene, entity: EntityId) -> f64 {
    let object = object_of(scene, entity).expect("the entity is drawn");
    object.placement.position.x
}

#[test]
fn frames_between_ticks_draw_motion_at_even_steps() {
    const FRAMES: u64 = 144;
    let mut play = play_at_144_hz();
    let (camera, moved_box) = play.add_moving_camera_and_box();
    play.frames(4);

    let first_tick = play.tick();
    let mut before: Option<[f64; 2]> = None;
    for frame in 0..FRAMES {
        let scene = play.draw_frame();
        let drawn = [scene.camera.world_origin.x, x_of(&scene, moved_box)];
        for (now, before) in drawn.iter().zip(before.iter().flatten()) {
            let step = now - before;
            assert!(
                (step - SPEED_MPS * FRAME_SEC).abs() < 1e-9,
                "frame {frame}: {step} m"
            );
        }
        before = Some(drawn);
        let behind = play.x_in_tick(moved_box) - drawn[1];
        assert!((-1e-9..SPEED_MPS * TICK_SEC + 1e-9).contains(&behind));
    }
    assert!((59..=61).contains(&(play.tick() - first_tick)));

    play.set_paused(true);
    play.frames(2);
    let paused = play.draw_frame();
    let time = play.world.resource::<FrameTime>().unwrap();
    assert_eq!(time.interpolation_alpha, 1.0);
    assert_eq!(paused.camera.world_origin.x, play.x_in_tick(camera));
    assert_eq!(x_of(&paused, moved_box), play.x_in_tick(moved_box));
}

/// Only on a real clock does it move every frame.
#[test]
fn a_flying_camera_on_a_deterministic_clock_is_drawn_between_ticks() {
    let mut play = play_at_144_hz();
    let (camera, _) = play.add_moving_camera_and_box();
    play.world.insert(camera, FreeFlyCamera::default());
    play.frames(4);
    let is_between =
        |play: &mut Play| play.draw_frame().camera.world_origin.x < play.x_in_tick(camera);
    assert!((0..12).any(|_| is_between(&mut play)));
}

#[test]
fn a_teleport_and_a_camera_cut_show_the_new_place_at_once() {
    let mut play = play_at_144_hz();
    let (camera, moved_box) = play.add_moving_camera_and_box();
    play.frames(20);

    let next_tick = play.tick();
    play.systems()
        .add(
            SystemStage::Physics,
            move |time: Res<FixedTime>, mut boxes: Query<&mut Transform>| {
                if time.tick == next_tick {
                    let mut place = boxes.get_mut(moved_box).unwrap();
                    place.edit(|place| {
                        place.position.x += 100.0;
                        place.mark_teleported();
                    });
                }
            },
        )
        .named("test.teleport")
        .after("physics.sync_from_world")
        .before("physics.step");
    let scene = play.draw_until_tick();
    assert_eq!(x_of(&scene, moved_box), play.x_in_tick(moved_box));
    assert!(scene.camera.world_origin.x < play.x_in_tick(camera));

    let next_tick = play.tick();
    play.systems()
        .add(
            SystemStage::Gameplay,
            move |time: Res<FixedTime>, mut cameras: Query<&mut Camera>| {
                if time.tick == next_tick {
                    cameras.get_mut(camera).unwrap().mark_cut();
                }
            },
        )
        .named("test.cut");
    let scene = play.draw_until_tick();
    assert_eq!(scene.camera.world_origin.x, play.x_in_tick(camera));
    assert!(x_of(&scene, moved_box) < play.x_in_tick(moved_box));
}

#[test]
fn what_was_hidden_appears_at_its_place_without_sliding_there() {
    let mut play = play_at_144_hz();
    let hidden = play.spawn_at("Box", WorldPosition::new(0.0, 0.5, 0.0));
    play.world.insert(hidden, box_mesh());
    let visibility = |value| Visibility { value };
    play.world
        .insert(hidden, visibility(VisibilityMode::Hidden));
    let lid = play.spawn_at("Lid", WorldPosition::new(0.0, 1.0, 0.0));
    play.world.insert(lid, box_mesh());
    let parent = play.world.entities().make_ref(hidden);
    play.world.insert(
        lid,
        ChildOf {
            parent: Some(parent),
        },
    );
    for _ in 0..6 {
        assert!(object_of(&play.draw_frame(), hidden).is_none());
    }

    let mut place = play.world.get_mut::<Transform>(hidden).unwrap();
    place.edit(|place| place.position.x = 50.0);
    play.world
        .insert(hidden, visibility(VisibilityMode::Visible));
    play.draw_until_tick();
    for _ in 0..6 {
        let scene = play.draw_frame();
        assert_eq!(x_of(&scene, hidden), 50.0);
        assert!((x_of(&scene, lid) - 50.0).abs() < 1e-6);
    }
}

#[test]
fn poses_are_made_once_a_tick_however_many_frames_show_them() {
    let mut play = play_at_144_hz();
    let count = Arc::new(AtomicU64::new(0));
    let counted = count.clone();
    play.systems()
        .add(SystemStage::Animation, move |_: Res<FixedTime>| {
            counted.fetch_add(1, Ordering::Relaxed);
        })
        .in_pause(WhilePaused::RunsInAnyPause)
        .named("test.count");
    for paused in [false, true] {
        play.set_paused(paused);
        let (tick, animated) = (play.tick(), count.load(Ordering::Relaxed));
        play.frames(48);
        let ticks = play.tick() - tick;
        assert!(ticks < 24);
        assert_eq!(count.load(Ordering::Relaxed) - animated, ticks);
    }
}

#[test]
fn a_first_person_view_and_what_it_holds_turn_with_the_mouse_before_a_tick() {
    const MOUSE_STEP: f32 = 1.5;
    const HELD_OFFSET: Vec3 = Vec3::new(0.2, -0.2, -0.5);
    let mut play = play_at_144_hz();
    let camera = play.spawn_at("Eyes", WorldPosition::default());
    play.world.insert(camera, Camera::default());
    play.world.insert(camera, FirstPersonCamera::default());
    let held = play.spawn_at("Held", WorldPosition::default().translated(HELD_OFFSET));
    play.world.insert(held, box_mesh());
    let parent = play.world.entities().make_ref(camera);
    play.world.insert(
        held,
        ChildOf {
            parent: Some(parent),
        },
    );
    play.frames(8);

    let mut pending = 0.0;
    let mut frames_without_tick = 0;
    for frame in 0..24 {
        let tick = play.tick();
        play.platform().inject_input(InputFrame {
            look_delta: Vec2::new(MOUSE_STEP, 0.0),
            injected: true,
            ..InputFrame::default()
        });
        let scene = play.draw_frame();
        if play.tick() == tick {
            pending += MOUSE_STEP;
            frames_without_tick += 1;
        } else {
            pending = 0.0;
        }
        let rig: &FirstPersonCamera = play.world.expect(camera);
        let run: &FirstPersonCameraRuntime = play.world.expect(camera);
        let yaw_deg = run.yaw_deg.0 - pending * rig.look_sensitivity_deg_per_unit;
        let turned = quat_from_pitch_yaw_roll_deg(Vec3::new(run.pitch_deg.0, yaw_deg, 0.0));
        let away = scene.camera.forward - turned * Vec3::NEG_Z;
        assert!(away.length() < 1e-4, "frame {frame}: view {away:?}");
        let placement = object_of(&scene, held).unwrap().placement;
        let offset = placement
            .position
            .offset_from(scene.camera.world_origin)
            .as_vec3();
        let away = offset - turned * HELD_OFFSET;
        assert!(away.length() < 1e-4, "frame {frame}: held {away:?}");
        let away = placement.rotation * Vec3::NEG_Z - scene.camera.forward;
        assert!(away.length() < 1e-4, "frame {frame}: held turned {away:?}");
    }
    assert!(frames_without_tick > 8);
}

/// Keeps the made assets loaded.
pub struct Walker {
    pub entity: EntityId,
    _assets: (Lease<Skeleton>, Lease<AnimationClip>),
}

/// Its clip moves the hips 1 m forward in a second.
pub fn add_walker(play: &mut Play) -> Walker {
    const SKELETON: &str = "engine://made/walker/skeleton";
    const AVATAR: &str = "engine://made/walker/avatar";
    const WALK: &str = "engine://made/anim_walk";
    let skeleton = Skeleton {
        joints: vec![Joint {
            name: "Hips".into(),
            bind_translation: Vec3::Y,
            ..Joint::default()
        }],
        ..Skeleton::default()
    };
    let mut avatar = Avatar {
        skeleton_path: SKELETON.into(),
        reference_hips_height_m: 1.0,
        ..Avatar::default()
    };
    avatar.bones[BoneId::Hips as usize] = BoneMapping {
        joint_index: Some(0),
        joint_name: "Hips".into(),
        ..BoneMapping::default()
    };
    let walk = AnimationClip {
        duration_sec: 1.0,
        keyframe_times: vec![0.0, 1.0],
        keyframe_values: vec![0.0, 1.0, 0.0, 0.0, 1.0, -1.0],
        channels: vec![AnimationChannelRecord {
            target_property: TargetProperty::Translation,
            interpolation: Interpolation::Linear,
            sample_count: 2,
            ..AnimationChannelRecord::default()
        }],
        ..AnimationClip::default()
    };
    let assets = (
        play.assets().add_made(SKELETON, skeleton),
        play.assets().add_made(WALK, walk),
    );
    play.assets().add_made_avatar(AVATAR, avatar);

    let entity = play.spawn_at("Walker", WorldPosition::default());
    play.world.insert(entity, box_mesh());
    let skinned = SkinnedMesh {
        skeleton_asset_path: Some(SkeletonPath::from_text(SKELETON)),
        avatar_asset_path: Some(AvatarPath::from_text(AVATAR)),
    };
    play.world.insert(entity, skinned);
    play.world.insert(entity, Animator::default());
    let clip = AnimationClipPlayer {
        clip_asset_path: Some(AnimationClipPath::from_text(WALK)),
        looping: false,
        extract_root_motion: true,
    };
    play.world.insert(entity, clip);
    Walker {
        entity,
        _assets: assets,
    }
}

#[test]
fn frames_without_a_tick_and_a_pause_keep_the_root_motion_for_the_next_tick() {
    let mut play = play_at_144_hz();
    let walker = add_walker(&mut play);
    let walked_m = |play: &Play| -play.world.expect::<Transform>(walker.entity).position.z;

    play.frames(72);
    assert!(play.tick() < 40);
    let half = walked_m(&play);
    assert!((half - 0.5).abs() < 0.06, "{half}");

    play.set_paused(true);
    play.frames(12);
    assert_eq!(walked_m(&play), half);
    play.set_paused(false);
    play.frames(100);
    let whole = walked_m(&play);
    assert!((whole - 1.0).abs() < 0.02, "{whole}");
}

#[test]
fn a_character_appears_with_its_first_pose_and_not_before() {
    let mut play = play_at_144_hz();
    play.draw_until_tick();
    let walker = add_walker(&mut play);
    let tick = play.tick();
    let scene = play.draw_frame();
    assert_eq!(play.tick(), tick);
    assert!(object_of(&scene, walker.entity).is_none());
    play.draw_until_tick();
    assert!(object_of(&play.draw_frame(), walker.entity).is_some());
}

#[test]
fn nothing_moves_from_where_it_was_drawn_before_a_rewind() {
    let mut play = Play::with(|config| {
        config.headless_clock = HeadlessClock::FrameSec(FRAME_SEC);
        config.input_recording = InputRecording::InputAndKeyframes;
    });
    let ball = play.world.spawn("Ball");
    play.world.insert(ball, Transform::default());
    play.world.insert(ball, box_mesh());
    let has_previous = |scene: &RenderScene| {
        let mut objects = scene.objects.iter();
        let ball = objects.find(|object| object.entity_id == ball.to_bits());
        ball.unwrap().previous_placement.is_some()
    };
    while play.rewind_position().length_sec < 3.0 {
        play.draw_frame();
    }
    assert!(has_previous(&play.draw_frame()));
    let rewound = play.rewind(2.5);
    assert!(rewound.from_keyframe_sec.is_some());
    assert!(!has_previous(&play.draw_frame()));
    assert!(has_previous(&play.draw_frame()));
}
