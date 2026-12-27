//! A character that runs forth and back along the z axis, as its player asks.

use std::f32::consts::PI;

use plana_anim::components::{LocomotionInputRuntime, Posture};
use plana_anim::runtime::AnimatorRuntime;
use plana_asset::humanoid::BoneId;
use plana_core::math::{Quat, Vec2, Vec3, WorldPosition};
use plana_world::entity::EntityId;

use crate::TICK_SEC;
use crate::stage::{BLEND_SPACE_GRAPH, HUMAN, Stage};

pub struct Mannequin {
    pub stage: Stage,
    pub entity: EntityId,
    pub yaw_rad: f32,
    pub position: WorldPosition,
    speed_mps: f32,
}

impl Mannequin {
    pub fn new() -> Self {
        Self::with_graph(BLEND_SPACE_GRAPH)
    }
    pub fn with_graph(graph: &str) -> Self {
        let mut stage = Stage::new();
        let entity = stage.spawn_with_graph("Mannequin", HUMAN, graph);
        Self {
            stage,
            entity,
            yaw_rad: 0.0,
            position: WorldPosition::default(),
            speed_mps: 0.0,
        }
    }

    pub fn steer(&mut self, change: impl FnOnce(&mut LocomotionInputRuntime)) {
        self.stage.steer(self.entity, change);
    }
    pub fn take_posture(&mut self, posture: Posture) {
        self.steer(|input| input.posture = posture);
    }

    /// Moves on to where the character is after one tick of going forward, and tells the animation.
    pub fn walk_on(&mut self, speed_mps: f32) {
        let forward = Quat::from_axis_angle(Vec3::UP, self.yaw_rad) * Vec3::FORWARD;
        self.position = self.position.translated(forward * (speed_mps * TICK_SEC));
        self.stage.place(self.entity, self.position, self.yaw_rad);
        self.steer(|input| {
            input.local_move_velocity_xz_mps = Vec2::new(0.0, -speed_mps);
            input.locomotion_speed_mps = speed_mps;
        });
    }
    pub fn rise_to(&mut self, height_m: f64) {
        self.position.y = height_m;
    }

    /// A speed below zero runs back.
    pub fn step(&mut self, asked_mps: f32) -> &AnimatorRuntime {
        const SPEED_STEP_MPS: f32 = 12.0 * TICK_SEC;
        const TURN_STEP_RAD: f32 = 3.0 * PI * TICK_SEC;
        let faster_mps = asked_mps - self.speed_mps;
        self.speed_mps += faster_mps.clamp(-SPEED_STEP_MPS, SPEED_STEP_MPS);
        if asked_mps != 0.0 {
            let asked_yaw_rad = if asked_mps > 0.0 { 0.0 } else { PI };
            let turn_rad = asked_yaw_rad - self.yaw_rad;
            self.yaw_rad += turn_rad.clamp(-TURN_STEP_RAD, TURN_STEP_RAD);
        }
        let step = Vec3::FORWARD * (self.speed_mps * TICK_SEC);
        self.position = self.position.translated(step);
        self.stage.place(self.entity, self.position, self.yaw_rad);

        let (sin, cos) = self.yaw_rad.sin_cos();
        let to_local = |forward: f32| Vec2::new(sin * forward, -cos * forward);
        let speed_mps = self.speed_mps;
        self.steer(|input| {
            input.local_move_velocity_xz_mps = to_local(speed_mps);
            input.locomotion_speed_mps = speed_mps.abs();
            input.local_move_input = if asked_mps == 0.0 {
                Vec2::ZERO
            } else {
                to_local(asked_mps.signum())
            };
        });
        self.stage.ticks(1);
        self.stage.run(self.entity)
    }
    pub fn steps(&mut self, count: usize, asked_mps: f32) {
        for _ in 0..count {
            self.step(asked_mps);
        }
    }

    pub fn run(&self) -> &AnimatorRuntime {
        self.stage.run(self.entity)
    }
    pub fn bone(&self, bone: BoneId) -> Vec3 {
        self.stage.bone_position(self.entity, bone)
    }
    pub fn bone_in_world(&self, bone: BoneId) -> Vec3 {
        let turned = Quat::from_axis_angle(Vec3::UP, self.yaw_rad) * self.bone(bone);
        self.position
            .translated(turned)
            .offset_from(WorldPosition::default())
            .as_vec3()
    }
    pub fn pelvis_yaw_rad(&self) -> f32 {
        let to_left = self.bone(BoneId::LeftUpperLeg) - self.bone(BoneId::RightUpperLeg);
        self.yaw_rad + to_left.z.atan2(-to_left.x)
    }
}
