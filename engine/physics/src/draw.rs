//! Debug lines of what physics has: colliders, contacts and velocities.

use std::f32::consts::TAU;

use plana_core::math::{Quat, Vec3, Vec4, WorldPosition};
use plana_world::debug_draw::{DebugDraw, DebugDrawParams, LineStyle};
use plana_world::world::params::{Res, Srv, SrvMut};
use rapier3d_f64::prelude::{Collider, TypedShape, Vector};

use crate::components::{BodyMotionKind, CollisionMessage};
use crate::convert::{position_of, quat_of, vec3_of};
use crate::physics_world::PhysicsWorld;

const REACH_M: f64 = 150.0;
const SENSOR_COLOR: Vec4 = Vec4::new(0.95, 0.78, 0.20, 1.0);
const LIMB_COLOR: Vec4 = Vec4::new(1.0, 0.38, 0.22, 1.0);

pub(crate) fn debug_draw(
    params: Res<DebugDrawParams>,
    physics: Srv<PhysicsWorld>,
    mut lines: SrvMut<DebugDraw>,
) {
    let mut pen = Pen { lines: &mut lines };
    if params.physics_colliders {
        pen.colliders(&physics);
    }
    if params.physics_velocities {
        pen.velocities(&physics);
    }
    if params.physics_contacts {
        for contact in &physics.simulation.contacts {
            pen.contact(contact);
        }
    }
}

fn color_of(motion: BodyMotionKind) -> Vec4 {
    match motion {
        BodyMotionKind::Dynamic => Vec4::new(0.20, 0.80, 1.0, 1.0),
        BodyMotionKind::Kinematic => Vec4::new(0.88, 0.40, 1.0, 1.0),
        BodyMotionKind::Static => Vec4::new(0.25, 0.90, 0.45, 1.0),
    }
}

struct Pen<'a> {
    lines: &'a mut DebugDraw,
}

impl Pen<'_> {
    fn is_near(&self, position: WorldPosition) -> bool {
        position.distance_to(self.lines.view_origin) <= REACH_M
    }

    fn colliders(&mut self, physics: &PhysicsWorld) {
        let simulation = &physics.simulation;
        let colliders = &simulation.rapier.colliders;
        for body in simulation.bodies.values() {
            let color = if body.wanted.is_sensor {
                SENSOR_COLOR
            } else {
                color_of(body.motion())
            };
            self.collider(&colliders[body.collider], color);
        }
        for character in simulation.characters.values().filter(|it| it.is_present) {
            let color = if character.is_standing() {
                Vec4::new(0.30, 1.0, 0.55, 1.0)
            } else {
                Vec4::new(1.0, 0.65, 0.20, 1.0)
            };
            self.collider(&colliders[character.collider], color);
        }
        for ragdoll in simulation.ragdolls.values() {
            let bodies = ragdoll.limbs.map(|limb| &simulation.rapier.bodies[limb]);
            for limb in bodies.iter().flat_map(|limb| limb.colliders()) {
                self.collider(&colliders[*limb], LIMB_COLOR);
            }
        }
    }

    /// As Rapier holds it; a triangle mesh and a terrain, which have too many lines, by their bounds.
    fn collider(&mut self, collider: &Collider, color: Vec4) {
        let place = collider.position();
        let center = position_of(place.translation);
        let rotation = quat_of(&place.rotation);
        if !self.is_near(center) {
            return;
        }
        let style = LineStyle::color(color);
        let lines = &mut *self.lines;
        match collider.shape().as_typed_shape() {
            TypedShape::Ball(ball) => lines.wire_sphere(center, ball.radius as f32, style),
            TypedShape::Capsule(capsule) => {
                let middle = place.transform_point(capsule.segment.a.midpoint(capsule.segment.b));
                let along = vec3_of(capsule.segment.scaled_direction()).normalize();
                lines.wire_capsule(
                    position_of(middle),
                    capsule.radius as f32,
                    capsule.half_height() as f32,
                    rotation * plana_core::math::shortest_arc_rotation(Vec3::UP, along),
                    style,
                );
            }
            TypedShape::Cylinder(cylinder) => {
                let size = (cylinder.radius as f32, cylinder.half_height as f32);
                self.cylinder(center, rotation, size, style);
            }
            TypedShape::Cuboid(cuboid) => {
                lines.wire_box(center, vec3_of(cuboid.half_extents), rotation, style);
            }
            TypedShape::ConvexPolyhedron(hull) => {
                let corner = |index: u32| {
                    let corner: Vector = hull.points()[index as usize];
                    position_of(place.transform_point(corner))
                };
                for edge in hull.edges() {
                    let [from, to] = edge.vertices.map(corner);
                    lines.line(from, to, style);
                }
            }
            _ => {
                let bounds = collider.shape().compute_local_aabb();
                let center = position_of(place.transform_point(bounds.center()));
                lines.wire_box(center, vec3_of(bounds.half_extents()), rotation, style);
            }
        }
    }

    fn cylinder(
        &mut self,
        center: WorldPosition,
        rotation: Quat,
        (radius_m, half_height_m): (f32, f32),
        style: LineStyle,
    ) {
        const RING_SEGMENTS: u16 = 32;
        const SIDES: u16 = 8;
        let up = rotation * Vec3::UP * half_height_m;
        let side = |step: u16, count: u16| {
            let (sin, cos) = (TAU * f32::from(step) / f32::from(count)).sin_cos();
            rotation * (Vec3::RIGHT * cos + Vec3::FORWARD * sin) * radius_m
        };
        let mut line = |from: Vec3, to: Vec3| {
            (self.lines).line(center.translated(from), center.translated(to), style);
        };
        for end in [up, -up] {
            for step in 0..RING_SEGMENTS {
                let [from, to] = [step, step + 1].map(|step| end + side(step, RING_SEGMENTS));
                line(from, to);
            }
        }
        for step in 0..SIDES {
            line(side(step, SIDES) - up, side(step, SIDES) + up);
        }
    }

    fn velocities(&mut self, physics: &PhysicsWorld) {
        let simulation = &physics.simulation;
        for body in simulation.bodies.values() {
            if body.motion() != BodyMotionKind::Static {
                let moved = &simulation.rapier.bodies[body.handle];
                self.velocity(body.position, vec3_of(moved.linvel()));
            }
        }
        for character in simulation.characters.values().filter(|it| it.is_present) {
            let middle = &simulation.rapier.colliders[character.collider];
            let middle = position_of(middle.translation());
            self.velocity(middle, character.velocity_mps);
        }
    }

    fn velocity(&mut self, from: WorldPosition, velocity_mps: Vec3) {
        const SHOWN_SEC: f32 = 0.25;
        if velocity_mps.length() > 0.1 && self.is_near(from) {
            let style = LineStyle::color(Vec4::new(1.0, 0.35, 0.20, 1.0));
            let to = from.translated(velocity_mps * SHOWN_SEC);
            self.lines.line(from, to, style);
        }
    }

    fn contact(&mut self, contact: &CollisionMessage) {
        let at = contact.contact_point;
        if !self.is_near(at) {
            return;
        }
        let red = LineStyle::color(Vec4::new(1.0, 0.15, 0.15, 1.0)).over_everything();
        let yellow = LineStyle::color(Vec4::new(1.0, 0.90, 0.15, 1.0)).over_everything();
        self.lines.wire_sphere(at, 0.06, red);
        self.lines
            .line(at, at.translated(contact.a_to_b_normal * 0.35), yellow);
    }
}
