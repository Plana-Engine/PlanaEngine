//! The meshes and materials that the engine makes itself: no file has their paths.

use std::f32::consts::{FRAC_PI_2, PI, TAU};

use plana_core::math::{Vec2, Vec3};

use crate::format::{OctahedralNormal, OctahedralTangent, StaticVertex};

pub const BOX_MESH_PATH: &str = "engine://primitives/box";
pub const SPHERE_MESH_PATH: &str = "engine://primitives/sphere";
pub const PLANE_MESH_PATH: &str = "engine://primitives/plane";
pub const CAPSULE_MESH_PATH: &str = "engine://primitives/capsule";
pub const CYLINDER_MESH_PATH: &str = "engine://primitives/cylinder";
pub const CONE_MESH_PATH: &str = "engine://primitives/cone";
pub const RAMP_MESH_PATH: &str = "engine://primitives/ramp";

pub const BUILTIN_MESH_PATHS: [&str; 7] = [
    BOX_MESH_PATH,
    SPHERE_MESH_PATH,
    PLANE_MESH_PATH,
    CAPSULE_MESH_PATH,
    CYLINDER_MESH_PATH,
    CONE_MESH_PATH,
    RAMP_MESH_PATH,
];

pub const CHECKER_MATERIAL_PATH: &str = "engine://materials/checker";
pub const GRID_MATERIAL_PATH: &str = "engine://materials/grid";

pub const BUILTIN_MATERIAL_PATHS: [&str; 2] = [CHECKER_MATERIAL_PATH, GRID_MATERIAL_PATH];

const HALF_SIZE_M: f32 = 0.5;
const AROUND_SEGMENTS: u32 = 32;

#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct PrimitiveVertex {
    pub position: Vec3,
    pub normal: Vec3,
    pub uv: Vec2,
}

impl PrimitiveVertex {
    /// As the GPU gets it.
    pub fn packed(&self) -> StaticVertex {
        let normal = self.normal.normalize();
        let axis = if normal.y.abs() < 0.99 {
            Vec3::Y
        } else {
            Vec3::X
        };
        StaticVertex {
            position: self.position.to_array(),
            normal: OctahedralNormal::new(normal),
            tangent: OctahedralTangent::new(axis.cross(normal).normalize().extend(1.0).to_array()),
            uv0: self.uv.to_array(),
        }
    }
}

#[derive(Clone, Debug, Default)]
pub struct PrimitiveMesh {
    pub vertices: Vec<PrimitiveVertex>,
    pub indices: Vec<u32>,
}

pub fn is_builtin_mesh_path(path: &str) -> bool {
    BUILTIN_MESH_PATHS.contains(&path)
}

pub fn is_builtin_asset_path(path: &str) -> bool {
    is_builtin_mesh_path(path) || BUILTIN_MATERIAL_PATHS.contains(&path)
}

/// None when no builtin mesh has the path.
pub fn build_builtin_mesh(path: &str) -> Option<PrimitiveMesh> {
    let mut mesh = match path {
        BOX_MESH_PATH => build_box(),
        SPHERE_MESH_PATH => build_sphere(),
        PLANE_MESH_PATH => build_plane(),
        CAPSULE_MESH_PATH => build_capsule(),
        CYLINDER_MESH_PATH => build_cylinder(),
        CONE_MESH_PATH => build_cone(),
        RAMP_MESH_PATH => build_ramp(),
        _ => return None,
    };
    // The shapes below face +Z; forward is -Z.
    let turned = |v: Vec3| Vec3::new(0.0 - v.x, v.y, 0.0 - v.z);
    for vertex in &mut mesh.vertices {
        vertex.position = turned(vertex.position);
        vertex.normal = turned(vertex.normal);
    }
    Some(mesh)
}

const QUAD_UVS: [Vec2; 4] = [
    Vec2::new(0.0, 0.0),
    Vec2::new(1.0, 0.0),
    Vec2::new(1.0, 1.0),
    Vec2::new(0.0, 1.0),
];
const UP: Vec3 = Vec3::new(0.0, 1.0, 0.0);
const DOWN: Vec3 = Vec3::new(0.0, -1.0, 0.0);
const PLUS_X: Vec3 = Vec3::new(1.0, 0.0, 0.0);
const MINUS_X: Vec3 = Vec3::new(-1.0, 0.0, 0.0);
const PLUS_Z: Vec3 = Vec3::new(0.0, 0.0, 1.0);
const MINUS_Z: Vec3 = Vec3::new(0.0, 0.0, -1.0);

/// A point of the outline that a lathe turns around the Y axis.
#[derive(Clone, Copy)]
struct ProfilePoint {
    radius_m: f32,
    height_m: f32,
    normal_radial: f32,
    normal_up: f32,
    v: f32,
}

#[derive(Clone, Copy)]
enum LatheUv {
    Wrapped { repeats: f32 },
    FlatCap,
}

impl PrimitiveMesh {
    fn add_polygon(&mut self, normal: Vec3, corners: &[Vec3], uvs: &[Vec2]) {
        let base = self.vertices.len() as u32;
        self.vertices.extend(
            corners
                .iter()
                .zip(uvs)
                .map(|(&position, &uv)| PrimitiveVertex {
                    position,
                    normal,
                    uv,
                }),
        );
        let first_normal = (corners[1] - corners[0]).cross(corners[2] - corners[0]);
        let reversed = first_normal.dot(normal) < 0.0;
        for corner in 1..corners.len() as u32 - 1 {
            self.indices.extend(if reversed {
                [base, base + corner + 1, base + corner]
            } else {
                [base, base + corner, base + corner + 1]
            });
        }
    }

    fn add_lathe(&mut self, profile: &[ProfilePoint], uv: LatheUv) {
        let base = self.vertices.len() as u32;
        for point in profile {
            for segment in 0..=AROUND_SEGMENTS {
                let u = segment as f32 / AROUND_SEGMENTS as f32;
                let (sin, cos) = (u * TAU).sin_cos();
                let position =
                    Vec3::new(point.radius_m * sin, point.height_m, point.radius_m * cos);
                let normal = Vec3::new(
                    point.normal_radial * sin,
                    point.normal_up,
                    point.normal_radial * cos,
                );
                self.vertices.push(PrimitiveVertex {
                    position,
                    normal: normal.normalize(),
                    uv: match uv {
                        LatheUv::Wrapped { repeats } => Vec2::new(u * repeats, point.v),
                        LatheUv::FlatCap => Vec2::new(
                            HALF_SIZE_M + position.x,
                            HALF_SIZE_M - position.z * point.normal_up,
                        ),
                    },
                });
            }
        }
        for (ring, pair) in (0_u32..).zip(profile.windows(2)) {
            let upper = base + ring * (AROUND_SEGMENTS + 1);
            let lower = upper + AROUND_SEGMENTS + 1;
            for segment in 0..AROUND_SEGMENTS {
                if pair[1].radius_m > 0.0 {
                    self.indices
                        .extend([upper + segment, lower + segment, lower + segment + 1]);
                }
                if pair[0].radius_m > 0.0 {
                    self.indices.extend([
                        upper + segment,
                        lower + segment + 1,
                        upper + segment + 1,
                    ]);
                }
            }
        }
    }
}

fn build_box() -> PrimitiveMesh {
    const H: f32 = HALF_SIZE_M;
    let faces = [
        (PLUS_Z, [[-H, -H, H], [H, -H, H], [H, H, H], [-H, H, H]]),
        (
            MINUS_Z,
            [[H, -H, -H], [-H, -H, -H], [-H, H, -H], [H, H, -H]],
        ),
        (PLUS_X, [[H, -H, H], [H, -H, -H], [H, H, -H], [H, H, H]]),
        (
            MINUS_X,
            [[-H, -H, -H], [-H, -H, H], [-H, H, H], [-H, H, -H]],
        ),
        (UP, [[-H, H, H], [H, H, H], [H, H, -H], [-H, H, -H]]),
        (DOWN, [[-H, -H, -H], [H, -H, -H], [H, -H, H], [-H, -H, H]]),
    ];
    let mut mesh = PrimitiveMesh::default();
    for (normal, corners) in faces {
        mesh.add_polygon(normal, &corners.map(Vec3::from), &QUAD_UVS);
    }
    mesh
}

fn build_sphere() -> PrimitiveMesh {
    const STACKS: u32 = 16;
    let mut mesh = PrimitiveMesh::default();
    for stack in 0..=STACKS {
        let v = stack as f32 / STACKS as f32;
        let (sin_theta, cos_theta) = (v * PI).sin_cos();
        for slice in 0..=AROUND_SEGMENTS {
            let u = slice as f32 / AROUND_SEGMENTS as f32;
            let (sin_phi, cos_phi) = (u * TAU).sin_cos();
            let normal = Vec3::new(sin_theta * sin_phi, cos_theta, sin_theta * cos_phi);
            mesh.vertices.push(PrimitiveVertex {
                position: normal * HALF_SIZE_M,
                normal,
                uv: Vec2::new(u, v),
            });
        }
    }
    for stack in 0..STACKS {
        for slice in 0..AROUND_SEGMENTS {
            let upper = stack * (AROUND_SEGMENTS + 1) + slice;
            let lower = upper + AROUND_SEGMENTS + 1;
            mesh.indices
                .extend([upper, lower, lower + 1, upper, lower + 1, upper + 1]);
        }
    }
    mesh
}

fn build_plane() -> PrimitiveMesh {
    const H: f32 = HALF_SIZE_M;
    let corners = [[-H, 0.0, H], [H, 0.0, H], [H, 0.0, -H], [-H, 0.0, -H]];
    let mut mesh = PrimitiveMesh::default();
    mesh.add_polygon(UP, &corners.map(Vec3::from), &QUAD_UVS);
    mesh
}

fn build_capsule() -> PrimitiveMesh {
    const HEMISPHERE_STACKS: u32 = 8;
    const HALF_STRAIGHT_M: f32 = HALF_SIZE_M;
    const QUARTER_ARC_M: f32 = FRAC_PI_2 * HALF_SIZE_M;
    const LENGTH_M: f32 = 2.0 * QUARTER_ARC_M + 2.0 * HALF_STRAIGHT_M;
    let mut profile = Vec::new();
    let hemispheres = [
        (0.0, HALF_STRAIGHT_M, 0.0),
        (
            FRAC_PI_2,
            -HALF_STRAIGHT_M,
            QUARTER_ARC_M + 2.0 * HALF_STRAIGHT_M,
        ),
    ];
    for (first_theta, middle_m, length_before_m) in hemispheres {
        for stack in 0..=HEMISPHERE_STACKS {
            let fraction = stack as f32 / HEMISPHERE_STACKS as f32;
            let (sin, cos) = (first_theta + fraction * FRAC_PI_2).sin_cos();
            profile.push(ProfilePoint {
                radius_m: HALF_SIZE_M * sin,
                height_m: middle_m + HALF_SIZE_M * cos,
                normal_radial: sin,
                normal_up: cos,
                v: (length_before_m + fraction * QUARTER_ARC_M) / LENGTH_M,
            });
        }
    }
    let last = profile.len() - 1;
    profile[0].radius_m = 0.0;
    profile[last].radius_m = 0.0;
    let mut mesh = PrimitiveMesh::default();
    mesh.add_lathe(&profile, LatheUv::Wrapped { repeats: 1.0 });
    mesh
}

fn cap_point(radius_m: f32, up: f32) -> ProfilePoint {
    ProfilePoint {
        radius_m,
        height_m: up * HALF_SIZE_M,
        normal_radial: 0.0,
        normal_up: up,
        v: 0.0,
    }
}

const BOTTOM_CAP_RADII_M: [f32; 2] = [HALF_SIZE_M, 0.0];

fn build_cylinder() -> PrimitiveMesh {
    let side = [(HALF_SIZE_M, 0.0), (-HALF_SIZE_M, 1.0)].map(|(height_m, v)| ProfilePoint {
        radius_m: HALF_SIZE_M,
        height_m,
        normal_radial: 1.0,
        normal_up: 0.0,
        v,
    });
    let mut mesh = PrimitiveMesh::default();
    mesh.add_lathe(
        &[0.0, HALF_SIZE_M].map(|radius_m| cap_point(radius_m, 1.0)),
        LatheUv::FlatCap,
    );
    mesh.add_lathe(&side, LatheUv::Wrapped { repeats: 3.0 });
    mesh.add_lathe(
        &BOTTOM_CAP_RADII_M.map(|radius_m| cap_point(radius_m, -1.0)),
        LatheUv::FlatCap,
    );
    mesh
}

fn build_cone() -> PrimitiveMesh {
    let slant = Vec2::new(2.0 * HALF_SIZE_M, HALF_SIZE_M).normalize();
    let ends = [(0.0, HALF_SIZE_M, 0.0), (HALF_SIZE_M, -HALF_SIZE_M, 1.0)];
    let side = ends.map(|(radius_m, height_m, v)| ProfilePoint {
        radius_m,
        height_m,
        normal_radial: slant.x,
        normal_up: slant.y,
        v,
    });
    let mut mesh = PrimitiveMesh::default();
    mesh.add_lathe(&side, LatheUv::Wrapped { repeats: 3.0 });
    mesh.add_lathe(
        &BOTTOM_CAP_RADII_M.map(|radius_m| cap_point(radius_m, -1.0)),
        LatheUv::FlatCap,
    );
    mesh
}

fn build_ramp() -> PrimitiveMesh {
    const H: f32 = HALF_SIZE_M;
    let low = [[-H, -H, -H], [H, -H, -H]].map(Vec3::from);
    let back = [[-H, -H, H], [H, -H, H]].map(Vec3::from);
    let top = [[-H, H, H], [H, H, H]].map(Vec3::from);
    let side_uvs = &QUAD_UVS[..3];
    let slope = Vec3::new(0.0, 1.0, -1.0).normalize();
    let mut mesh = PrimitiveMesh::default();
    mesh.add_polygon(slope, &[low[0], low[1], top[1], top[0]], &QUAD_UVS);
    mesh.add_polygon(PLUS_Z, &[back[1], back[0], top[0], top[1]], &QUAD_UVS);
    mesh.add_polygon(DOWN, &[low[0], low[1], back[1], back[0]], &QUAD_UVS);
    mesh.add_polygon(PLUS_X, &[low[1], back[1], top[1]], side_uvs);
    mesh.add_polygon(MINUS_X, &[low[0], back[0], top[0]], side_uvs);
    mesh
}
