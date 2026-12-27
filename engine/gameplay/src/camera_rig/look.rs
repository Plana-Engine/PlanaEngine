//! Where a camera rig looks, and how far from its character walls let the camera go.

use plana_core::angle::{Degrees, Radians};
use plana_core::math::{
    Quat, Vec2, Vec3, WorldPosition, quat_from_pitch_yaw_roll_deg, yaw_pitch_forward, yaw_right,
};
use plana_physics::queries::{MotionMask, Physics, PhysicsQueryFilter, ProbeShape, ShapeSweep};
use plana_world::entity::EntityId;

use super::{FirstPersonCamera, ThirdPersonCamera};

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub(super) struct Look {
    pub yaw: Degrees,
    pub pitch: Degrees,
}

impl Look {
    pub fn rotation(self) -> Quat {
        quat_from_pitch_yaw_roll_deg(Vec3::new(self.pitch.0, self.yaw.0, 0.0))
    }
    pub fn forward(self) -> Vec3 {
        yaw_pitch_forward(Radians::from(self.yaw).0, Radians::from(self.pitch).0)
    }
    fn horizontal_right(self) -> Vec3 {
        yaw_right(Radians::from(self.yaw).0)
    }

    pub fn turned_by(self, look_delta: Vec2, turning: LookTurning) -> Self {
        if look_delta.dot(look_delta) <= 1e-6 {
            return self;
        }
        let turn_deg = look_delta * turning.sensitivity_deg_per_unit;
        Self {
            yaw: (self.yaw - Degrees(turn_deg.x)).wrap_signed(),
            pitch: turning.limit_pitch(self.pitch - Degrees(turn_deg.y)),
        }
    }
}

/// How look input turns a rig.
#[derive(Clone, Copy)]
pub(super) struct LookTurning {
    sensitivity_deg_per_unit: f32,
    pitch_min: Degrees,
    pitch_max: Degrees,
}

impl LookTurning {
    pub fn limit_pitch(self, pitch: Degrees) -> Degrees {
        Degrees(pitch.0.clamp(self.pitch_min.0, self.pitch_max.0))
    }
}

macro_rules! look_turning {
    ($($rig:ident)*) => {
        $(impl From<&$rig> for LookTurning {
            fn from(rig: &$rig) -> Self {
                Self {
                    sensitivity_deg_per_unit: rig.look_sensitivity_deg_per_unit,
                    pitch_min: rig.pitch_min_deg,
                    pitch_max: rig.pitch_max_deg,
                }
            }
        })*
    };
}
look_turning!(ThirdPersonCamera FirstPersonCamera);

impl ThirdPersonCamera {
    pub(super) fn shoulder_at(&self, look: Look) -> Vec3 {
        look.horizontal_right() * self.shoulder_offset_m.x + Vec3::UP * self.shoulder_offset_m.y
    }
}

/// The room that walls leave the camera of one rig.
pub(super) struct FreeRoom<'a> {
    pub physics: &'a Physics<'a>,
    pub rig: &'a ThirdPersonCamera,
    pub ignore: [EntityId; 2],
}

impl FreeRoom<'_> {
    /// How much of the way the camera can go before a wall stops it: 1 is all of it.
    pub fn fraction_of(&self, from: WorldPosition, way_m: Vec3) -> f32 {
        const WALL_MARGIN_M: f32 = 0.04;
        let wall = self.physics.sweep_closest(&ShapeSweep {
            shape: ProbeShape::Sphere {
                radius_m: self.rig.probe_sphere_radius_m,
            },
            rotation: Quat::default(),
            start: from,
            end: from.translated(way_m),
            filter: PhysicsQueryFilter {
                layers: self.physics.world().wall_layers(),
                motions: MotionMask::STATIC_AND_KINEMATIC,
                ignore: &self.ignore,
                ..PhysicsQueryFilter::default()
            },
        });
        wall.map_or(1.0, |wall| {
            (wall.fraction as f32 - WALL_MARGIN_M / way_m.length()).max(0.0)
        })
    }

    pub fn arm_length_m(&self, pivot: WorldPosition, look: Look) -> f32 {
        let arm_m = self.rig.arm_length_m;
        arm_m * self.fraction_of(pivot, -look.forward() * arm_m)
    }

    /// How far out to the shoulder the camera can be before a wall beside the character stops it. The shoulder also
    /// gives way by the share of the arm it would cost, so a slight turn beside a wall does not pull the camera in.
    pub fn shoulder_fraction(&self, center: WorldPosition, look: Look) -> f32 {
        let shoulder = self.rig.shoulder_at(look);
        let free = self.fraction_of(center, shoulder);
        let center_arm_m = self.arm_length_m(center, look);
        let shoulder_arm_m = self.arm_length_m(center.translated(shoulder * free), look);
        free * (1.0 - (center_arm_m - shoulder_arm_m).max(0.0) / self.rig.arm_length_m)
    }
}
