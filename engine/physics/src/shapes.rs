//! The shape that Rapier gets for a `Collider`.

use std::collections::{BTreeSet, HashMap};
use std::hash::Hash;
use std::sync::{Arc, Mutex, OnceLock, PoisonError, Weak};

use log::warn;
use plana_asset::asset_manager::AssetManager;
use plana_asset::lease::{Lease, LoadState};
use plana_asset::mesh::Mesh;
use plana_asset::mesh_geometry::MeshGeometry;
use plana_asset::terrain::{is_terrain, terrain_meshes};
use plana_core::math::{Quat, Vec3};
use plana_core::reflect::NamedEnum;
use rapier3d_f64::prelude::{Pose, Real, SharedShape, TriMeshFlags, TypedShape, Vector};

use crate::components::{BodyMotionKind, Collider, ColliderShapeKind};
use crate::convert::{rotation, vector};
use crate::surface::{SurfaceMaterialsParams, SurfaceType};

/// Half the size of the largest collider.
const MAX_HALF_SIZE_M: f32 = 1.0e6;

#[derive(Clone, Copy, PartialEq, Eq, Hash)]
pub(crate) enum MeshShapeKind {
    Triangles,
    ConvexHull,
}

/// The triangles or the hull of a mesh as Rapier wants them. Things with the same mesh and size share them, and a thread
/// in the background can make them before a body needs them.
pub struct MeshShape {
    kind: MeshShapeKind,
    path: String,
    scale: Vec3,
    made: OnceLock<MadeMeshShape>,
}

struct MadeMeshShape {
    /// An error says what went wrong.
    shape: Result<SharedShape, String>,
    /// What is wrong with a shape that works.
    problem: Option<String>,
    meshes: Vec<Lease<Mesh>>,
}

impl MeshShape {
    /// Waits for a thread that is at it already.
    pub fn make(&self, assets: Option<&AssetManager>) {
        self.made(assets);
    }

    fn made(&self, assets: Option<&AssetManager>) -> &MadeMeshShape {
        self.made.get_or_init(|| {
            let geometry = MeshGeometry::load(assets, &self.path);
            let mut problem = None;
            let shape = match self.kind {
                MeshShapeKind::Triangles => triangle_mesh(&geometry, self.scale, &mut problem),
                MeshShapeKind::ConvexHull => hull_of_mesh(&geometry, self.scale),
            };
            MadeMeshShape {
                shape,
                problem,
                meshes: geometry.leases,
            }
        })
    }

    fn meshes(&self) -> &[Lease<Mesh>] {
        self.made.get().map_or(&[], |made| &made.meshes)
    }
}

type ShapeKey<K> = (K, String, [u32; 3]);

/// A shape of a mesh that things of the same scale share, and that is slow to make.
pub(crate) trait PreparedShape {
    /// What else tells two shapes of a mesh apart.
    type Kind: Copy + Eq + Hash;
    /// Not made yet.
    fn new(kind: Self::Kind, path: &str, scale: Vec3) -> Self;
    /// Its asset changed on disk since it was made.
    fn is_outdated(&self) -> bool;
}

impl PreparedShape for MeshShape {
    type Kind = MeshShapeKind;
    fn new(kind: MeshShapeKind, path: &str, scale: Vec3) -> Self {
        Self {
            kind,
            path: path.to_owned(),
            scale,
            made: OnceLock::new(),
        }
    }
    fn is_outdated(&self) -> bool {
        is_any_unloaded(self.meshes())
    }
}

/// The shapes of one type that something uses.
pub(crate) struct ShapeLibrary<T: PreparedShape>(Arc<Mutex<KnownShapes<T>>>);

type KnownShapes<T> = HashMap<ShapeKey<<T as PreparedShape>::Kind>, Weak<T>>;

impl<T: PreparedShape> Clone for ShapeLibrary<T> {
    fn clone(&self) -> Self {
        Self(self.0.clone())
    }
}

impl<T: PreparedShape> Default for ShapeLibrary<T> {
    fn default() -> Self {
        Self(Arc::default())
    }
}

impl<T: PreparedShape> ShapeLibrary<T> {
    pub fn find(&self, kind: T::Kind, path: &str, scale: Vec3) -> Arc<T> {
        let key = (kind, path.to_owned(), scale.to_array().map(f32::to_bits));
        let mut known = self.0.lock().unwrap_or_else(PoisonError::into_inner);
        let shape = known.get(&key).and_then(Weak::upgrade);
        if let Some(shape) = shape.filter(|shape| !shape.is_outdated()) {
            return shape;
        }
        if known.len() == known.capacity() {
            known.retain(|_, shape| shape.strong_count() > 0);
        }
        let shape = Arc::new(T::new(kind, path, scale));
        known.insert(key, Arc::downgrade(&shape));
        shape
    }
}

fn is_any_unloaded(meshes: &[Lease<Mesh>]) -> bool {
    meshes
        .iter()
        .any(|mesh| mesh.state() == LoadState::Unloaded)
}

/// One of the shapes of a `Collider`.
#[derive(Clone)]
pub(crate) struct ShapePart {
    pub shape: SharedShape,
    /// Of a part that is made of something else than the rest, such as a road.
    pub surface: Option<SurfaceType>,
}

#[derive(Clone)]
pub(crate) struct ColliderShape {
    /// One; for a terrain one for each of its meshes.
    pub parts: Vec<ShapePart>,
    /// In the space of the entity.
    pub pose: Pose,
    mesh_shapes: Vec<Arc<MeshShape>>,
}

impl ColliderShape {
    /// Its asset changed on disk since.
    pub fn is_outdated(&self) -> bool {
        self.mesh_shapes.iter().any(|shape| shape.is_outdated())
    }

    /// The meshes whose triangles these are.
    pub fn meshes(&self) -> impl Iterator<Item = &Arc<Mesh>> {
        let shapes = self.mesh_shapes.iter();
        let triangles = shapes.filter(|shape| shape.kind == MeshShapeKind::Triangles);
        triangles
            .flat_map(|shape| shape.meshes())
            .filter_map(Lease::get)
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
    /// The meshes that a warning named already.
    pub warned: &'a mut BTreeSet<String>,
    pub library: &'a ShapeLibrary<MeshShape>,
    pub surfaces: &'a SurfaceMaterialsParams,
}

/// The scale of an entity without what no shape can have.
pub(crate) fn scale_of_shape(scale: Vec3) -> Vec3 {
    mirror_of(scale) * scale.abs().max(Vec3::splat(0.001))
}

/// The meshes of the shapes of a triangle mesh: one, or for a terrain each of its own. With what they are made of when
/// that is not the same for all.
pub(crate) fn triangle_mesh_paths(
    assets: Option<&AssetManager>,
    path: &str,
) -> Vec<(String, Option<SurfaceType>)> {
    let Some(assets) = assets.filter(|_| is_terrain(path)) else {
        return vec![(path.to_owned(), None)];
    };
    let meshes = terrain_meshes(assets, path).into_iter();
    let model = assets.cooked_model(path);
    let surface_of = |mesh: &String| {
        let nodes = model.iter().flat_map(|model| &model.nodes);
        let mut nodes = nodes.filter(|node| node.mesh_path.as_ref() == Some(mesh));
        SurfaceType::from_name(nodes.next()?.surface.as_deref()?)
    };
    meshes
        .map(|mesh| {
            let surface = surface_of(&mesh);
            (mesh, surface)
        })
        .collect()
}

impl ShapeBuilder<'_> {
    pub fn build(
        &mut self,
        collider: &Collider,
        scale: Vec3,
        motion: BodyMotionKind,
    ) -> ColliderShape {
        let mirror = mirror_of(scale);
        let scale = scale_of_shape(scale);
        let size = scale.abs();
        let meters = |value: f32, smallest: f32| Real::from(value.clamp(smallest, MAX_HALF_SIZE_M));
        let radius = |scale: f32| meters(collider.radius_m * scale, 0.01);
        let half_height = |smallest| meters(collider.cylinder_half_height_m * size.y, smallest);
        let widest_xz = size.x.max(size.z);
        let mut mesh_shapes = Vec::new();
        let path = collider.mesh_asset_path.as_deref().unwrap_or_default();
        let stands = motion == BodyMotionKind::Static;
        if collider.shape == ColliderShapeKind::StaticTriangleMesh && !stands {
            self.warn_once(
                path,
                "is a StaticTriangleMesh on a moving body; using its convex hull",
            );
        }
        let mut parts = Vec::new();
        let shape = match collider.shape {
            ColliderShapeKind::Sphere => Some(SharedShape::ball(radius(widest_xz.max(size.y)))),
            ColliderShapeKind::Capsule => Some(SharedShape::capsule_y(
                half_height(0.005),
                radius(widest_xz),
            )),
            ColliderShapeKind::StaticTriangleMesh if stands => {
                for (path, surface) in triangle_mesh_paths(self.assets, path) {
                    let mesh = self.library.find(MeshShapeKind::Triangles, &path, scale);
                    if let Some(shape) = self.shape_of_mesh(&mesh) {
                        parts.push(ShapePart { shape, surface });
                    }
                    mesh_shapes.push(mesh);
                }
                None
            }
            ColliderShapeKind::ConvexHull | ColliderShapeKind::StaticTriangleMesh => {
                let mesh = self.library.find(MeshShapeKind::ConvexHull, path, scale);
                let shape = self.shape_of_mesh(&mesh);
                mesh_shapes.push(mesh);
                shape
            }
            ColliderShapeKind::Box => None,
        };
        if parts.is_empty() {
            let shape = shape.unwrap_or_else(|| {
                let half = collider.half_extents_m * size;
                let [x, y, z] = [half.x, half.y, half.z].map(|side| meters(side.abs(), 0.01));
                SharedShape::cuboid(x, y, z)
            });
            let surface = None;
            parts.push(ShapePart { shape, surface });
        }
        let offset = at_most_max_size(collider.local_offset_m * scale);
        let turn = mirrored_rotation(collider.local_rotation, mirror);
        ColliderShape {
            parts,
            pose: Pose::from_parts(vector(offset), rotation(turn)),
            mesh_shapes,
        }
    }

    fn warn_once(&mut self, path: &str, problem: &str) {
        if self.warned.insert(path.to_owned()) {
            warn!("Collider mesh '{path}' {problem}");
        }
    }

    /// `None` when the mesh cannot be used.
    fn shape_of_mesh(&mut self, mesh: &MeshShape) -> Option<SharedShape> {
        let made = mesh.made(self.assets);
        if let Some(problem) = &made.problem {
            self.warn_once(&mesh.path, problem);
        }
        match &made.shape {
            Ok(shape) => Some(shape.clone()),
            Err(problem) => {
                self.warn_once(&mesh.path, &format!("{problem}; using a box collider"));
                None
            }
        }
    }
}

fn hull_of_mesh(geometry: &MeshGeometry, scale: Vec3) -> Result<SharedShape, String> {
    let points = scaled_points(geometry, scale);
    if points.is_empty() {
        return Err("could not be loaded".to_owned());
    }
    convex_hull(&points).ok_or_else(|| "failed as a convex hull".to_owned())
}

fn scaled_points(geometry: &MeshGeometry, scale: Vec3) -> Vec<Vector> {
    let positions = geometry.positions.iter();
    let scaled = positions.map(|position| vector(at_most_max_size(*position * scale)));
    scaled.collect()
}

fn triangle_mesh(
    geometry: &MeshGeometry,
    scale: Vec3,
    problem: &mut Option<String>,
) -> Result<SharedShape, String> {
    if geometry.indices.len() < 3 {
        return hull_of_mesh(geometry, scale);
    }
    let points = scaled_points(geometry, scale);
    if points.is_empty() {
        return Err("could not be loaded".to_owned());
    }
    let is_mirrored = scale.x * scale.y * scale.z < 0.0;
    let count = geometry.indices.len() / 3;
    let triangles: Vec<[u32; 3]> = (geometry.indices.as_chunks::<3>().0.iter())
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
        *problem = Some(format!(
            "has {skipped} triangles with out-of-range indices (skipped)"
        ));
    }
    let (points, triangles) = without_unused_points(&points, triangles);
    SharedShape::trimesh_with_flags(points, triangles, TriMeshFlags::FIX_INTERNAL_EDGES)
        .map_err(|error| format!("failed as a triangle mesh ({error})"))
}

/// The simplified levels of a mesh have corners of their own.
fn without_unused_points(
    points: &[Vector],
    mut triangles: Vec<[u32; 3]>,
) -> (Vec<Vector>, Vec<[u32; 3]>) {
    let mut number_of = vec![u32::MAX; points.len()];
    let mut used = Vec::with_capacity(points.len());
    for corner in triangles.iter_mut().flatten() {
        let number = &mut number_of[*corner as usize];
        if *number == u32::MAX {
            *number = used.len() as u32;
            used.push(points[*corner as usize]);
        }
        *corner = *number;
    }
    (used, triangles)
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
        _ => return None,
    })
}

/// The corners count from `origin`.
pub(crate) fn append_triangles(
    shape: &SharedShape,
    place: &Pose,
    origin: Vector,
    triangles: &mut Vec<[Vec3; 3]>,
) {
    let Some((corners, indices)) = triangles_of(&**shape) else {
        return;
    };
    let corners: Vec<Vec3> = (corners.iter())
        .map(|corner| (place.transform_point(*corner) - origin).as_vec3())
        .collect();
    let triangle = |indices: &[u32; 3]| indices.map(|index| corners[index as usize]);
    triangles.extend(indices.iter().map(triangle));
}
