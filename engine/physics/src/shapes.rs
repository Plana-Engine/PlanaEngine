//! The shape that Rapier gets for a `Collider`.

use std::collections::BTreeSet;

use log::warn;
use plana_asset::asset_manager::AssetManager;
use plana_asset::lease::{Lease, LoadState};
use plana_asset::mesh::Mesh;
use plana_asset::mesh_geometry::MeshGeometry;
use plana_asset::terrain::Terrain;
use plana_core::math::{Quat, Vec3};
use rapier3d_f64::parry::utils::Array2;
use rapier3d_f64::prelude::{
    HeightFieldCellStatus, HeightFieldFlags, Pose, Real, SharedShape, TriMeshFlags, TypedShape,
    Vector,
};

use crate::components::{BodyMotionKind, Collider, ColliderShapeKind};
use crate::convert::{rotation, vector};

/// Half the size of the largest collider.
const MAX_HALF_SIZE_M: f32 = 1.0e6;

#[derive(Clone)]
pub(crate) struct ColliderShape {
    pub shape: SharedShape,
    /// In the space of the entity.
    pub pose: Pose,
    meshes: Vec<Lease<Mesh>>,
    terrain: Option<Lease<Terrain>>,
}

impl ColliderShape {
    pub fn of_hull(shape: SharedShape, at: Vector) -> Self {
        Self {
            shape,
            pose: Pose::from_translation(at),
            meshes: Vec::new(),
            terrain: None,
        }
    }

    /// Its asset changed on disk since.
    pub fn is_outdated(&self) -> bool {
        let is_unloaded = |state| state == LoadState::Unloaded;
        self.meshes.iter().any(|mesh| is_unloaded(mesh.state()))
            || (self.terrain.iter()).any(|terrain| is_unloaded(terrain.state()))
    }
    pub fn terrain(&self) -> Option<&Terrain> {
        self.terrain.as_ref()?.get().map(|terrain| &**terrain)
    }
}

/// 1 or -1 per axis: which way a scale turns the shape round.
pub(crate) fn mirror_of(scale: Vec3) -> Vec3 {
    Vec3::new(
        1.0_f32.copysign(scale.x),
        1.0_f32.copysign(scale.y),
        1.0_f32.copysign(scale.z),
    )
}

fn mirrored_rotation(turn: Quat, mirror: Vec3) -> Quat {
    let axis = Vec3::new(turn.x, turn.y, turn.z) * mirror * (mirror.x * mirror.y * mirror.z);
    Quat::from_xyzw(axis.x, axis.y, axis.z, turn.w)
}

fn at_most_max_size(point: Vec3) -> Vec3 {
    let limit = Vec3::splat(MAX_HALF_SIZE_M);
    point.max(-limit).min(limit)
}

pub(crate) struct ShapeBuilder<'a> {
    pub assets: Option<&'a AssetManager>,
    /// The meshes and terrains that a warning named already.
    pub warned: &'a mut BTreeSet<String>,
}

impl ShapeBuilder<'_> {
    pub fn build(
        &mut self,
        collider: &Collider,
        scale: Vec3,
        motion: BodyMotionKind,
    ) -> ColliderShape {
        let size = Vec3::new(scale.x.abs(), scale.y.abs(), scale.z.abs()).max(Vec3::splat(0.001));
        let mirror = mirror_of(scale);
        let meters = |value: f32, smallest: f32| Real::from(value.clamp(smallest, MAX_HALF_SIZE_M));
        let radius = |scale: f32| meters(collider.radius_m * scale, 0.01);
        let half_height = |smallest| meters(collider.cylinder_half_height_m * size.y, smallest);
        let widest_xz = size.x.max(size.z);
        let mut meshes = Vec::new();
        let mut terrain = None;
        let shape = match collider.shape {
            ColliderShapeKind::Sphere => Some(SharedShape::ball(radius(widest_xz.max(size.y)))),
            ColliderShapeKind::Capsule => Some(SharedShape::capsule_y(
                half_height(0.005),
                radius(widest_xz),
            )),
            ColliderShapeKind::ConvexHull | ColliderShapeKind::StaticTriangleMesh => {
                let geometry = MeshGeometry::load(
                    self.assets,
                    collider.mesh_asset_path.as_deref().unwrap_or_default(),
                );
                let shape = self.mesh_shape(collider, &geometry, mirror * size, motion);
                meshes = geometry.leases;
                shape
            }
            ColliderShapeKind::Terrain => {
                let path = collider.terrain_asset_path.as_deref().unwrap_or_default();
                terrain = (self.assets.filter(|_| !path.is_empty()))
                    .map(|assets| assets.load_now::<Terrain>(path));
                let loaded = terrain.as_ref().and_then(|lease| lease.get());
                self.terrain_shape(path, loaded.map(|terrain| &**terrain), size, motion)
            }
            ColliderShapeKind::Box => None,
        };
        let shape = shape.unwrap_or_else(|| {
            let half = collider.half_extents_m * size;
            let [x, y, z] = [half.x, half.y, half.z].map(|side| meters(side.abs(), 0.01));
            SharedShape::cuboid(x, y, z)
        });
        let offset = at_most_max_size(collider.local_offset_m * mirror * size);
        let turn = mirrored_rotation(collider.local_rotation, mirror);
        ColliderShape {
            shape,
            pose: Pose::from_parts(vector(offset), rotation(turn)),
            meshes,
            terrain,
        }
    }

    fn warn_once(&mut self, path: &str, problem: &str) {
        if self.warned.insert(path.to_owned()) {
            warn!("Collider mesh '{path}' {problem}");
        }
    }

    /// `None` when the mesh cannot be used.
    fn mesh_shape(
        &mut self,
        collider: &Collider,
        geometry: &MeshGeometry,
        scale: Vec3,
        motion: BodyMotionKind,
    ) -> Option<SharedShape> {
        let path = collider.mesh_asset_path.as_deref().unwrap_or_default();
        if geometry.positions.is_empty() {
            self.warn_once(path, "could not be loaded; using a box collider");
            return None;
        }
        let wants_triangles = collider.shape == ColliderShapeKind::StaticTriangleMesh;
        let stands = motion == BodyMotionKind::Static;
        if wants_triangles && !stands {
            self.warn_once(
                path,
                "is a StaticTriangleMesh on a moving body; using its convex hull",
            );
        }
        let points: Vec<Vector> = (geometry.positions.iter())
            .map(|position| vector(at_most_max_size(*position * scale)))
            .collect();
        let shape = if wants_triangles && stands && geometry.indices.len() >= 3 {
            let is_mirrored = scale.x * scale.y * scale.z < 0.0;
            self.triangle_mesh(path, points, &geometry.indices, is_mirrored)
        } else {
            convex_hull(&points).ok_or_else(|| "a convex hull".to_owned())
        };
        match shape {
            Ok(shape) => Some(shape),
            Err(kind) => {
                self.warn_once(path, &format!("failed as {kind}; using a box collider"));
                None
            }
        }
    }

    fn triangle_mesh(
        &mut self,
        path: &str,
        points: Vec<Vector>,
        indices: &[u32],
        is_mirrored: bool,
    ) -> Result<SharedShape, String> {
        let count = indices.len() / 3;
        let triangles: Vec<[u32; 3]> = (indices.as_chunks::<3>().0.iter())
            .filter(|corners| {
                corners
                    .iter()
                    .all(|corner| (*corner as usize) < points.len())
            })
            // A mirrored triangle lists its corners the other way round, so that its front stays the front.
            .map(|&[a, b, c]| if is_mirrored { [a, c, b] } else { [a, b, c] })
            .collect();
        if triangles.len() < count {
            let skipped = count - triangles.len();
            let problem = format!("has {skipped} triangles with out-of-range indices (skipped)");
            self.warn_once(path, &problem);
        }
        SharedShape::trimesh_with_flags(points, triangles, TriMeshFlags::FIX_INTERNAL_EDGES)
            .map_err(|error| format!("a triangle mesh ({error})"))
    }

    /// `None` when the terrain cannot be used.
    fn terrain_shape(
        &mut self,
        path: &str,
        terrain: Option<&Terrain>,
        scale: Vec3,
        motion: BodyMotionKind,
    ) -> Option<SharedShape> {
        let Some(terrain) = terrain else {
            self.warn_once(path, "could not be loaded; using a box collider");
            return None;
        };
        if motion != BodyMotionKind::Static {
            self.warn_once(path, "is a terrain on a moving body; using a box collider");
            return None;
        }
        Some(height_field(terrain, scale))
    }
}

/// Contacts cost time for every corner, and the hull of a scanned barrel has 3,000. So the hull of a detailed mesh keeps
/// the corners without which it would be smaller by more than a hundredth of its longest side, and at most so many.
const MOST_HULL_CORNERS: usize = 128;

fn convex_hull(points: &[Vector]) -> Option<SharedShape> {
    let whole = SharedShape::convex_hull(points)?;
    let corners = whole.as_convex_polyhedron()?.points();
    if corners.len() <= MOST_HULL_CORNERS {
        return Some(whole);
    }
    let size = whole.compute_local_aabb().extents();
    let smallest_gap = size.max_element() * 0.01;
    let height = |corner: usize, up: Vector| corners[corner].dot(up);
    let farthest =
        |up: Vector| (0..corners.len()).max_by(|&a, &b| height(a, up).total_cmp(&height(b, up)));
    // From the corners toward the sides, edges and corners of its box on, each round adds those farthest outside.
    let sides = [-1.0, 0.0, 1.0];
    let mut kept: BTreeSet<usize> = (sides.iter())
        .flat_map(|x| sides.iter().map(move |y| (x, y)))
        .flat_map(|(x, y)| sides.iter().map(move |z| Vector::new(*x, *y, *z)))
        .filter_map(|side| farthest(side / size))
        .collect();
    loop {
        let points: Vec<Vector> = kept.iter().map(|&corner| corners[corner]).collect();
        let shape = SharedShape::convex_hull(&points)?;
        let hull = shape.as_convex_polyhedron()?;
        let mut outside: Vec<(Real, usize)> = (hull.faces().iter())
            .filter_map(|face| {
                let on_face = hull.vertices_adj_to_face()[face.first_vertex_or_edge as usize];
                let corner = farthest(face.normal)?;
                let on_face = hull.points()[on_face as usize].dot(face.normal);
                Some((height(corner, face.normal) - on_face, corner))
            })
            .filter(|(gap, corner)| *gap > smallest_gap && !kept.contains(corner))
            .collect();
        let room = MOST_HULL_CORNERS - kept.len();
        if outside.is_empty() || room == 0 {
            return Some(shape);
        }
        outside.sort_by(|a, b| b.0.total_cmp(&a.0));
        let added = outside.iter().map(|&(_, corner)| corner);
        kept.extend(added.take(room.min(MOST_HULL_CORNERS / 8)));
    }
}

/// One shape for the whole terrain: a character would stumble over the seams between several.
fn height_field(terrain: &Terrain, scale: Vec3) -> SharedShape {
    let (columns, rows) = (terrain.header.sample_count_x, terrain.header.sample_count_z);
    let heights = (0..columns)
        .flat_map(|x| (0..rows).map(move |z| Real::from(terrain.height_m(x, z))))
        .collect();
    let heights = Array2::new(rows as usize, columns as usize, heights);
    let cell_m = Real::from(terrain.header.cell_size_m);
    let size = Vector::new(
        Real::from(columns - 1) * cell_m * Real::from(scale.x),
        scale.y.into(),
        Real::from(rows - 1) * cell_m * Real::from(scale.z),
    );
    let flags = HeightFieldFlags::FIX_INTERNAL_EDGES;
    let mut shape = SharedShape::heightfield_with_flags(heights, size, flags);
    if let Some(field) = shape.make_mut().as_heightfield_mut() {
        // Cut the cells as they are drawn, from their lowest X and Z to their highest.
        for (row, column) in (0..rows - 1).flat_map(|row| (0..columns - 1).map(move |x| (row, x))) {
            let cut = HeightFieldCellStatus::ZIGZAG_SUBDIVISION;
            field.set_cell_status(row as usize, column as usize, cut);
        }
    }
    shape
}

/// The corners and the triangles of a closed or open surface.
pub(crate) fn triangles_of(
    shape: &dyn rapier3d_f64::prelude::Shape,
) -> Option<(Vec<Vector>, Vec<[u32; 3]>)> {
    const ROUND_SIDES: u32 = 16;
    Some(match shape.as_typed_shape() {
        TypedShape::Ball(shape) => shape.to_trimesh(ROUND_SIDES, ROUND_SIDES / 2),
        TypedShape::Capsule(shape) => shape.to_trimesh(ROUND_SIDES, ROUND_SIDES / 4),
        TypedShape::Cuboid(shape) => shape.to_trimesh(),
        TypedShape::ConvexPolyhedron(shape) => shape.to_trimesh(),
        TypedShape::TriMesh(shape) => (shape.vertices().to_vec(), shape.indices().to_vec()),
        TypedShape::HeightField(shape) => shape.to_trimesh(),
        _ => return None,
    })
}

/// The corners count from `origin`.
pub(crate) fn append_triangles(
    collider: &rapier3d_f64::prelude::Collider,
    origin: Vector,
    triangles: &mut Vec<[Vec3; 3]>,
) {
    let Some((corners, indices)) = triangles_of(collider.shape()) else {
        return;
    };
    let corners: Vec<Vec3> = (corners.iter())
        .map(|corner| (collider.position().transform_point(*corner) - origin).as_vec3())
        .collect();
    let triangle = |indices: &[u32; 3]| indices.map(|index| corners[index as usize]);
    triangles.extend(indices.iter().map(triangle));
}
