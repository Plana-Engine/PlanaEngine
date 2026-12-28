//! Ledges, drops and steep ground that the movement tests use and the sample level does not have.

use plana_asset::builtin_primitives::RAMP_MESH_PATH;
use plana_core::asset_path::MeshPath;
use plana_core::math::{Vec3, WorldPosition};
use plana_physics::components::{Collider, ColliderShapeKind};
use plana_physics::surface::SurfaceType;
use plana_world::components::Transform;

use crate::session::{Session, facing};

fn build(session: &mut Session, name: &str, at: [f64; 3], size_m: [f32; 3], ramp_yaw: Option<f32>) {
    let world = session.world_and_edits().0;
    let piece = world.spawn(name);
    world.insert(
        piece,
        Transform {
            position: WorldPosition::new(at[0], at[1], at[2]),
            rotation: facing(ramp_yaw.unwrap_or(0.0)),
            scale: Vec3::new(size_m[0], size_m[1], size_m[2]),
            ..Transform::default()
        },
    );
    let mut collider = Collider {
        surface: SurfaceType::Concrete,
        ..Collider::default()
    };
    if ramp_yaw.is_some() {
        collider.shape = ColliderShapeKind::ConvexHull;
        collider.mesh_asset_path = Some(MeshPath::from_text(RAMP_MESH_PATH));
    }
    world.insert(piece, collider);
}

pub fn build_course(session: &mut Session) {
    let mut block = |name: &str, at, size_m| build(session, name, at, size_m, None);
    block("TallPlatform", [0.0, 1.2, -12.0], [3.0, 2.4, 4.0]);
    block("Ledge30Cm", [-23.0, 0.15, -7.0], [1.6, 0.3, 2.0]);
    block("Ledge45Cm", [-25.0, 0.225, -7.0], [1.6, 0.45, 2.0]);
    block("Ledge60Cm", [-27.0, 0.3, -7.0], [1.6, 0.6, 2.0]);
    block("Drop3MPlatform", [-37.0, 1.5, -9.0], [2.4, 3.0, 2.0]);
    block("SteepSlopeBlock", [-25.0, 1.0, -14.6782], [4.0, 2.0, 2.0]);
    let mut ramp =
        |name: &str, at, size_m, yaw_deg| build(session, name, at, size_m, Some(yaw_deg));
    ramp("StairRamp", [-7.0, 0.6, -10.3485], [3.0, 1.2, 3.297], 180.0);
    ramp(
        "Steep50DegSlope",
        [-25.0, 1.0, -12.8391],
        [4.0, 2.0, 1.6782],
        0.0,
    );
}
