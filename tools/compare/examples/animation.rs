//! The same characters as in `cpp/animation.cpp`, with the Rust engine: how far each of them is after every tick from
//! what the C++ program wrote.

use plana_anim::components::{
    AnimationActionRequest, AnimationClipPlayer, AnimationExternalDriveRequest,
    AnimationGraphPlayer, AnimationNotifyMessage, AnimationUpperBodyActionRequest, Animator,
    Expression, FootPlacementRuntime, HandIk, LocomotionInputRuntime, LookAtIk, Posture,
    SkinnedMesh, SpringBone,
};
use plana_anim::engine::AnimationEngine;
use plana_anim::foot_placement::{
    FootPlacementSettings, GroundHit, ShownCharacter, update_foot_placement,
};
use plana_anim::runtime::{AnimatorRuntime, SkinnedMeshRuntime, SpringBoneRuntime};
use plana_asset::asset_manager::AssetManager;
use plana_compare::{Comparison, Random};
use plana_core::angle::Radians;
use plana_core::asset_path::{AnimationClipPath, AnimationGraphPath, AvatarPath, SkeletonPath};
use plana_core::ground_motion::GroundMoveLimits;
use plana_core::math::{
    Quat, Vec2, Vec3, WorldPosition, wrap_signed_rad, yaw_forward_xz, yaw_rad_of_xz,
};
use plana_core::string_id::StringId;
use plana_platform::file_system::{FileSystem, FileSystemConfig};
use plana_world::components::{ANIMATION_WRITE, GAMEPLAY_WRITE, Transform};
use plana_world::entity::EntityId;
use plana_world::scheduler::Scheduler;
use plana_world::system::SystemStage;
use plana_world::time::{FixedTime, TimePause};
use plana_world::world::World;
use plana_world::world_systems::add_world_systems;
use std::path::Path;
use std::process::ExitCode;
use std::rc::Rc;
use std::sync::Arc;

const TICK_SEC: f32 = 1.0 / 60.0;
const PLAYERS: [&str; 5] = [
    "blend_space",
    "hybrid",
    "motion_matching_basic",
    "motion_matching",
    "clip",
];
const MPFB: &str = "engine://models/mpfb2_human/mpfb2_human.glb";
const VROID: &str = "engine://models/vroid_sample_a/vroid_sample_a.vrm";

fn slope_m(x: f64, z: f64) -> f64 {
    0.08 * (0.9 * x).sin() + 0.05 * (1.3 * z).cos()
}

fn in_local(world: Vec2, yaw_rad: f32) -> Vec2 {
    let (sin, cos) = (yaw_rad.sin(), yaw_rad.cos());
    Vec2::new(cos * world.x - sin * world.y, sin * world.x + cos * world.y)
}

/// Walks, runs, turns, jumps, falls and is teleported.
struct Mover {
    random: Random,
    position: WorldPosition,
    floor_m: f64,
    teleport_serial: u32,
    yaw_rad: f32,
    velocity_mps: Vec2,
    direction: Vec2,
    asked_mps: f32,
    aim_yaw_rad: Option<f32>,
    crouches: bool,
    until_change_sec: f32,
    in_air: bool,
    rise_mps: f32,
    gets_up_sec: f32,
    on_back: bool,
}

impl Mover {
    fn new(seed: u64) -> Self {
        Self {
            random: Random(seed),
            position: WorldPosition::default(),
            floor_m: 0.0,
            teleport_serial: 0,
            yaw_rad: 0.0,
            velocity_mps: Vec2::ZERO,
            direction: Vec2::new(0.0, -1.0),
            asked_mps: 0.0,
            aim_yaw_rad: None,
            crouches: false,
            until_change_sec: 0.5,
            in_air: false,
            rise_mps: 0.0,
            gets_up_sec: 0.0,
            on_back: false,
        }
    }

    fn change_mind(&mut self) {
        const SPEEDS_MPS: [f32; 6] = [0.0, 0.9, 1.6, 2.7, 4.0, 0.0];
        let random = &mut self.random;
        self.asked_mps = SPEEDS_MPS[(random.next_number() % SPEEDS_MPS.len() as u64) as usize];
        let any_yaw_rad = random.within(-3.1, 3.1);
        let turns_back = random.one_in(3);
        self.direction = yaw_forward_xz(if turns_back {
            self.yaw_rad + 3.1
        } else {
            any_yaw_rad
        });
        let facing_rad = random.within(-3.1, 3.1);
        self.aim_yaw_rad = random.one_in(3).then_some(facing_rad);
        self.crouches = random.one_in(6);
        self.until_change_sec = random.within(0.3, 2.5);
    }

    fn step(&mut self) {
        self.until_change_sec -= TICK_SEC;
        if self.until_change_sec <= 0.0 {
            self.change_mind();
        }
        let change = self.direction * self.asked_mps - self.velocity_mps;
        let max_change = 12.0 * TICK_SEC;
        self.velocity_mps += if change.length() > max_change {
            change * (max_change / change.length())
        } else {
            change
        };
        let goal_yaw_rad = self.aim_yaw_rad.unwrap_or(if self.asked_mps > 0.0 {
            yaw_rad_of_xz(self.direction)
        } else {
            self.yaw_rad
        });
        let max_turn_rad = 7.0 * TICK_SEC;
        let turn_rad =
            wrap_signed_rad(goal_yaw_rad - self.yaw_rad).clamp(-max_turn_rad, max_turn_rad);
        self.yaw_rad = wrap_signed_rad(self.yaw_rad + turn_rad);
        self.position.x += f64::from(self.velocity_mps.x * TICK_SEC);
        self.position.z += f64::from(self.velocity_mps.y * TICK_SEC);
        let [jumps, falls, lies, teleports] =
            [240, 500, 900, 700].map(|count| self.random.one_in(count));
        if self.in_air {
            self.rise_mps -= 9.81 * TICK_SEC;
            self.position.y += f64::from(self.rise_mps * TICK_SEC);
        } else if jumps || falls {
            self.in_air = true;
            self.rise_mps = if jumps { 4.5 } else { 0.0 };
            self.floor_m -= if jumps { 0.0 } else { 0.4 };
        }
        let ground_m = self.floor_m + slope_m(self.position.x, self.position.z);
        if !self.in_air || self.position.y <= ground_m {
            self.position.y = ground_m;
            self.in_air = self.in_air && self.rise_mps > 0.0;
        }
        self.gets_up_sec = (self.gets_up_sec - TICK_SEC).max(0.0);
        if lies && !self.in_air {
            self.gets_up_sec = 1.2;
            self.on_back = self.random.one_in(2);
        }
        if teleports {
            self.position.x += 10.0;
            self.teleport_serial += 1;
        }
    }

    fn input(&self, knows_limits: bool) -> LocomotionInputRuntime {
        let mut input = LocomotionInputRuntime {
            posture: if self.in_air {
                Posture::Jumping
            } else if self.gets_up_sec <= 0.0 {
                Posture::Grounded
            } else if self.on_back {
                Posture::GetUpBack
            } else {
                Posture::GetUpFront
            },
            on_ground: !self.in_air,
            locomotion_speed_mps: self.velocity_mps.length(),
            local_move_velocity_xz_mps: in_local(self.velocity_mps, self.yaw_rad),
            asked_speed_mps: self.asked_mps,
            local_facing_yaw_rad: self
                .aim_yaw_rad
                .map(|aim_yaw_rad| Radians(wrap_signed_rad(aim_yaw_rad - self.yaw_rad))),
            crouching: self.crouches,
            falling: self.in_air && self.rise_mps < 0.0,
            vertical_speed_mps: if self.in_air { self.rise_mps } else { 0.0 },
            ..LocomotionInputRuntime::default()
        };
        if self.asked_mps > 0.0 {
            input.local_move_input = in_local(self.direction, self.yaw_rad);
        }
        if knows_limits {
            input.local_move_limits = GroundMoveLimits {
                acceleration_mps2: 12.0,
                deceleration_mps2: 15.0,
                turn_rate_rad_per_sec: 7.0,
                turn_friction_per_sec: 8.0,
                ..GroundMoveLimits::default()
            };
        }
        input
    }
}

struct Character {
    name: String,
    entity: EntityId,
    mover: Mover,
    plays_graph: bool,
    driven_ticks: u8,
    override_ticks: u8,
}

struct Stage {
    world: World,
    systems: Scheduler,
    characters: Vec<Character>,
}

impl Stage {
    fn new() -> Self {
        let content = Path::new(env!("CARGO_MANIFEST_DIR")).join("../../engine/content");
        let config = FileSystemConfig {
            content_root: Some(content),
            ..FileSystemConfig::default()
        };
        let assets = Arc::new(AssetManager::new(Arc::new(FileSystem::open(&config))));
        assets
            .load_manifest("cooked/asset_manifest.json")
            .expect("the cooked content");
        let mut world = World::new(1);
        plana_anim::register_types(&mut world);
        let files = Rc::new(FileSystem::open(&config));
        world.set_service(AnimationEngine::new(assets, files));
        let mut systems = Scheduler::default();
        add_world_systems(&mut systems);
        plana_anim::add_systems(&mut systems);
        let mut stage = Self {
            world,
            systems,
            characters: Vec::new(),
        };
        for _ in 0..2 {
            for model in [MPFB, VROID] {
                for player in PLAYERS {
                    stage.spawn(model, player);
                }
            }
        }
        stage
    }

    fn spawn(&mut self, model: &str, player: &str) {
        let index = self.characters.len();
        let world = &mut self.world;
        let entity = world.spawn(&format!("Character{index}"));
        world.insert(entity, Transform::default());
        world.insert(
            entity,
            SkinnedMesh {
                skeleton_asset_path: Some(SkeletonPath::from_text(format!("{model}/skeleton"))),
                avatar_asset_path: Some(AvatarPath::from_text(format!("{model}/avatar"))),
            },
        );
        world.insert(
            entity,
            Animator {
                playback_speed_scale: if index % 4 == 3 { 1.2 } else { 1.0 },
                ..Animator::default()
            },
        );
        let plays_graph = player != "clip";
        if plays_graph {
            let graph = format!("engine://animation_graphs/humanoid_{player}.animgraph.json");
            world.insert(
                entity,
                AnimationGraphPlayer {
                    graph: Some(AnimationGraphPath::from_text(graph)),
                    ..AnimationGraphPlayer::default()
                },
            );
        } else {
            world.insert(
                entity,
                AnimationClipPlayer {
                    clip_asset_path: Some(mpfb_clip("RollRootMotion")),
                    extract_root_motion: true,
                    ..AnimationClipPlayer::default()
                },
            );
        }
        world.insert(entity, LookAtIk::default());
        world.insert(entity, HandIk::default());
        world.insert(entity, Expression::default());
        world.insert(entity, SpringBone::default());
        let name = if model == MPFB { "mpfb" } else { "vroid" };
        self.characters.push(Character {
            name: format!("{player}.{name}"),
            entity,
            mover: Mover::new(9000 + index as u64),
            plays_graph,
            driven_ticks: 0,
            override_ticks: 0,
        });
    }

    fn run_tick(&mut self, delta_sec: f32) {
        self.world.clear_messages();
        self.world.set_resource(FixedTime {
            delta_sec,
            deterministic: true,
            pause: if delta_sec > 0.0 {
                TimePause::None
            } else {
                TimePause::ByTools
            },
            ..FixedTime::default()
        });
        self.systems
            .run_stage(SystemStage::Animation, &mut self.world)
            .expect("the systems run");
    }
}

fn mpfb_clip(name: &str) -> AnimationClipPath {
    AnimationClipPath::from_text(format!("{MPFB}/anim_{name}"))
}

impl Character {
    fn step(&mut self, index: usize, world: &mut World) {
        self.mover.step();
        let transform = Transform {
            position: self.mover.position,
            rotation: Quat::from_axis_angle(Vec3::Y, self.mover.yaw_rad),
            teleport_serial: self.mover.teleport_serial,
            ..Transform::default()
        };
        world.insert(self.entity, transform.clone());
        let input = self.mover.input(!index.is_multiple_of(3));
        if self.plays_graph {
            self.place_feet(&transform, &input, world);
        }
        world.insert_with(&GAMEPLAY_WRITE, self.entity, input);
        self.look_and_reach(world);
        self.send_requests(world);
    }

    fn place_feet(&self, transform: &Transform, input: &LocomotionInputRuntime, world: &mut World) {
        let mut foot_run = world
            .get::<FootPlacementRuntime>(self.entity)
            .cloned()
            .unwrap_or_default();
        let shown = world.get::<SkinnedMeshRuntime>(self.entity);
        let character = ShownCharacter {
            transform,
            avatar: shown.and_then(|shown| shown.avatar.as_deref()),
            model_matrices: shown.map_or(&[], |shown| &shown.model_matrices),
            input: Some(input),
            only_seen_small: false,
        };
        let probe = |origin: WorldPosition, distance_m: f64| {
            let ground_m = self.mover.floor_m + slope_m(origin.x, origin.z);
            let normal = Vec3::new(
                (-0.072 * (0.9 * origin.x).cos()) as f32,
                1.0,
                (0.065 * (1.3 * origin.z).sin()) as f32,
            );
            (origin.y - ground_m <= distance_m).then_some(GroundHit {
                position: WorldPosition {
                    y: ground_m,
                    ..origin
                },
                normal: normal.normalize(),
            })
        };
        update_foot_placement(
            &FootPlacementSettings::DEFAULT,
            &character,
            TICK_SEC,
            probe,
            &mut foot_run,
        );
        world.insert_with(&GAMEPLAY_WRITE, self.entity, foot_run);
    }

    fn look_and_reach(&mut self, world: &mut World) {
        let random = &mut self.mover.random;
        if random.one_in(90) {
            let away = random.vector(3.0);
            let from = self.mover.position;
            world.insert(
                self.entity,
                LookAtIk {
                    target_world_position: WorldPosition {
                        x: from.x + f64::from(away.x),
                        y: from.y + 1.5 + f64::from(away.y),
                        z: from.z + f64::from(away.z),
                    },
                    weight: random_weight(random, 3),
                    ..LookAtIk::default()
                },
            );
        }
        if random.one_in(120) {
            world.insert(
                self.entity,
                HandIk {
                    left_target_model_m: Vec3::new(-0.18, 1.02, -0.42) + random.vector(0.2),
                    right_target_model_m: Vec3::new(0.18, 1.02, -0.42) + random.vector(0.2),
                    weight: random_weight(random, 2),
                    ..HandIk::default()
                },
            );
        }
        if random.one_in(100) {
            world.insert(
                self.entity,
                Expression {
                    happy_weight: random.within(0.0, 1.0),
                    oh_weight: random.within(0.0, 1.0),
                    ..Expression::default()
                },
            );
        }
    }

    fn send_requests(&mut self, world: &mut World) {
        let random = &mut self.mover.random;
        let target = world.entities().make_ref(self.entity);
        if random.one_in(300) {
            let state = pick(random, ["Rolling", "GetUpBack", "GetUpFront", ""]);
            world.send_request(AnimationActionRequest {
                target,
                state_name: StringId::named(state),
            });
        }
        if random.one_in(200) {
            let clip = mpfb_clip("WaveUpperBody");
            let action = pick(random, ["HitRecoil", "Wave", clip.as_str(), ""]);
            world.send_request(AnimationUpperBodyActionRequest {
                target,
                action_name: StringId::named(action),
                weight: random.within(0.3, 1.0),
            });
        }
        if random.one_in(250) {
            let animator = world.get_mut::<Animator>(self.entity).expect("an animator");
            animator.upper_body_action = random.one_in(2).then(|| StringId::new("Wave"));
            animator.upper_body_weight = random.within(0.0, 1.0);
        }
        if random.one_in(800) {
            self.driven_ticks = 30;
        }
        if self.driven_ticks > 0 {
            world.send_request(AnimationExternalDriveRequest {
                target,
                clip_path: mpfb_clip("WalkFwd"),
                time_sec: f32::from(self.driven_ticks) * TICK_SEC,
                cut: self.driven_ticks == 30,
            });
            self.driven_ticks -= 1;
        }
        if !self.plays_graph {
            return;
        }
        if random.one_in(900) {
            self.override_ticks = 40;
        }
        let player = world
            .get_mut::<AnimationGraphPlayer>(self.entity)
            .expect("a graph player");
        player.override_clip_path = if self.override_ticks > 0 {
            Some(mpfb_clip("RunFwd"))
        } else {
            Some(AnimationClipPath::default())
        };
        self.override_ticks = self.override_ticks.saturating_sub(1);
    }

    fn compare(&self, world: &mut World, out: &mut Comparison) {
        let label = |what: &str| format!("{}.{what}", self.name);
        let flag = |value: bool| f32::from(u8::from(value));
        let place = |place: Option<usize>| place.map_or(-1.0, |place| place as f32);
        let run = world.expect::<AnimatorRuntime>(self.entity);
        let motion = &run.motion_matching;
        let turn = run.turn_around.turn();
        out.numbers(
            &label("state"),
            &[
                f32::from(run.active_state as u8),
                run.state_local_time_sec,
                place(run.state_moving_clip),
                run.landing.map_or(-1.0, |landing| landing.time_sec),
                run.current_time_sec,
                run.normalized_phase,
                run.upper_body_time_sec,
                run.blink_timer_sec,
                flag(run.inertialization.active),
                flag(turn.is_some()),
                turn.map_or(0.0, |turn| turn.elapsed_sec),
                turn.map_or(0.0, |turn| turn.clip as f32),
                turn.map_or(0.0, |turn| turn.clip_start_sec),
            ],
        );
        out.numbers(
            &label("motion_clip"),
            &[
                flag(motion.playing.is_some()),
                flag(motion.plays_blend_space),
                place(motion.playing.map(|at| at.clip)),
                motion.playing.map_or(0.0, |at| at.time_sec),
                motion.jump_count as f32,
                motion.source_switch_count as f32,
                place(motion.current_frame),
                place(motion.lower_foot),
            ],
        );
        out.numbers(&label("motion_cost"), &[motion.last_cost]);
        let root = &run.pending_root_motion;
        let step = root.entity_step.unwrap_or_default();
        out.numbers(
            &label("root_motion"),
            &[
                flag(root.entity_step.is_some()),
                step.translation_m.x,
                step.translation_m.y,
                step.translation_m.z,
                step.yaw_rad,
                flag(root.clip_turn_yaw_delta_rad.is_some()),
                root.clip_turn_yaw_delta_rad.unwrap_or(0.0),
            ],
        );
        if let Some(foot) = world.get::<FootPlacementRuntime>(self.entity) {
            out.numbers(
                &label("feet"),
                &[
                    flag(foot.active),
                    foot.weight,
                    foot.pelvis_height_offset_m,
                    foot.left_foot_ground_model_m.y,
                    foot.right_foot_ground_model_m.y,
                    foot.left_foot_model_normal.x,
                    foot.left_foot_model_normal.z,
                    foot.right_foot_model_normal.x,
                    foot.right_foot_model_normal.z,
                ],
            );
        }
        self.compare_springs(world, out);
        let shown = world.expect::<SkinnedMeshRuntime>(self.entity);
        let morphs = shown.morph_weights.iter().flat_map(|morph| {
            let index = morph.index.map_or(-1.0, |index| index as f32);
            [index, morph.weight]
        });
        out.numbers(&label("morphs"), &morphs.collect::<Vec<_>>());
        let notifies = world.messages::<AnimationNotifyMessage>().iter();
        let own = notifies
            .filter(|notify| world.entities().resolve(&notify.source) == Some(self.entity))
            .flat_map(|notify| {
                [
                    notify.event_name.text().len() as f32,
                    notify.normalized_phase,
                    notify.locomotion_speed_mps,
                ]
            });
        out.numbers(&label("notifies"), &own.collect::<Vec<_>>());
        out.matrices(&label("model"), &shown.model_matrices);
    }

    /// A strand that touches the body makes the smallest difference grow from tick to tick, so every tick starts from
    /// the strands of the C++ program.
    fn compare_springs(&self, world: &mut World, out: &mut Comparison) {
        let spring = world.get_mut_with::<SpringBoneRuntime>(&ANIMATION_WRITE, self.entity);
        let Some(spring) = spring else { return };
        let joints = &mut spring.simulation.joints;
        let current = joints.iter().map(|joint| joint.current_tail);
        let previous = joints.iter().map(|joint| joint.previous_tail);
        let own: Vec<Vec3> = current.chain(previous).collect();
        let expected = out.points(&format!("{}.springs", self.name), &own);
        let (current, previous) = expected.split_at(joints.len());
        for (index, joint) in joints.iter_mut().enumerate() {
            (joint.current_tail, joint.previous_tail) = (current[index], previous[index]);
        }
    }
}

fn random_weight(random: &mut Random, none_one_in: u64) -> f32 {
    if random.one_in(none_one_in) {
        0.0
    } else {
        random.within(0.0, 1.0)
    }
}

fn pick<'a, const N: usize>(random: &mut Random, among: [&'a str; N]) -> &'a str {
    among[(random.next_number() % N as u64) as usize]
}

fn main() -> ExitCode {
    let mut out = Comparison::of_arguments();
    let mut stage = Stage::new();
    let mut random = Random(77);
    let mut tick = 0;
    while out.has_more() {
        // A tool holds the world now and then.
        let is_held = tick > 0 && random.one_in(150);
        if !is_held {
            for (index, character) in stage.characters.iter_mut().enumerate() {
                character.step(index, &mut stage.world);
            }
        }
        stage.run_tick(if is_held { 0.0 } else { TICK_SEC });
        for (index, character) in stage.characters.iter().enumerate() {
            out.case = format!("tick {tick} character {index}");
            character.compare(&mut stage.world, &mut out);
        }
        tick += 1;
    }
    out.report()
}
